//! Auth slice integration tests: device flow, PKCE, refresh (single-flight),
//! restart-from-storage, empty-credential state. All HTTP goes to a local
//! fixture server — no live network calls.

mod common;

use std::sync::Arc;
use std::time::Duration;

use common::{FixtureServer, RouteResponse};
use tidal::{AuthClient, AuthTokens, LoginConfig, MemoryTokenStore, TokenStore};

const TOKENS_JSON: &str =
    r#"{"access_token":"at-1","refresh_token":"rt-1","expires_in":604800,"token_type":"Bearer","user_id":42}"#;

const DEVICE_JSON: &str = r#"{"device_code":"dc-1","user_code":"ABCD-EFGH","verification_uri":"https://link.tidal.com","verification_uri_complete":"https://link.tidal.com/ABCD-EFGH","expires_in":600,"interval":5}"#;

fn fixture_with_token_success(server: &FixtureServer) {
    server.route("POST", "/device_authorization", RouteResponse::json(200, DEVICE_JSON));
    server.route("POST", "/token", RouteResponse::json(200, TOKENS_JSON));
}

async fn client_for(server: &FixtureServer, store: Arc<MemoryTokenStore>) -> AuthClient {
    let client = AuthClient::builder()
        .auth_base_url(server.base_url())
        .login_base_url(server.base_url())
        .retry_policy(tidal::http::RetryPolicy::NO_DELAY)
        .timeout(Duration::from_secs(5))
        .store(store)
        .build()
        .unwrap();
    client.set_credentials("gribble-client", "gribble-secret").await;
    client
}

fn tokens(at: &str, rt: &str) -> AuthTokens {
    AuthTokens {
        access_token: at.into(),
        refresh_token: rt.into(),
        expires_in: 604800,
        token_type: "Bearer".into(),
        user_id: Some(42),
    }
}

// --- acceptance: device flow round-trips against the fixture -----------------

#[tokio::test]
async fn device_flow_round_trips_and_persists() {
    let server = FixtureServer::start();
    fixture_with_token_success(&server);
    let store = Arc::new(MemoryTokenStore::default());
    let client = client_for(&server, store.clone()).await;

    let started = client.start_device_auth().await.unwrap();
    assert_eq!(started.device_code, "dc-1");
    assert_eq!(started.user_code, "ABCD-EFGH");
    assert_eq!(started.interval, 5);
    assert_eq!(server.hit_count("POST", "/device_authorization"), 1);

    let got = client.poll_device_token("dc-1").await.unwrap().expect("tokens");
    assert_eq!(got.access_token, "at-1");
    assert_eq!(client.access_token().as_deref(), Some("at-1"));

    let stored = store.load().unwrap().expect("persisted");
    assert_eq!(stored.tokens.refresh_token, "rt-1");
    assert_eq!(stored.client_id, "gribble-client");
    assert_eq!(stored.client_secret, "gribble-secret");
}

#[tokio::test]
async fn poll_pending_returns_none_until_authorized() {
    let server = FixtureServer::start();
    server.route("POST", "/device_authorization", RouteResponse::json(200, DEVICE_JSON));
    server.route_seq(
        "POST",
        "/token",
        vec![
            RouteResponse::json(400, r#"{"error":"authorization_pending"}"#),
            RouteResponse::json(400, r#"{"error":"slow_down"}"#),
            RouteResponse::json(200, TOKENS_JSON),
        ],
    );
    let client = client_for(&server, Arc::new(MemoryTokenStore::default())).await;

    assert!(client.poll_device_token("dc-1").await.unwrap().is_none());
    assert!(client.poll_device_token("dc-1").await.unwrap().is_none());
    assert!(client.poll_device_token("dc-1").await.unwrap().is_some());
}

// --- acceptance: refresh renews and persists --------------------------------

#[tokio::test]
async fn refresh_renews_persists_and_keeps_old_refresh_token() {
    let server = FixtureServer::start();
    // Refresh response omits refresh_token: the old one must survive.
    server.route(
        "POST",
        "/token",
        RouteResponse::json(
            200,
            r#"{"access_token":"at-2","expires_in":604800,"token_type":"Bearer"}"#,
        ),
    );
    let store = Arc::new(MemoryTokenStore::default());
    let client = client_for(&server, store.clone()).await;
    client.set_session(tokens("at-1", "rt-1")).await.unwrap();

    let renewed = client.refresh().await.unwrap();
    assert_eq!(renewed.access_token, "at-2");
    assert_eq!(renewed.refresh_token, "rt-1");
    assert_eq!(client.access_token().as_deref(), Some("at-2"));

    let stored = store.load().unwrap().unwrap();
    assert_eq!(stored.tokens.access_token, "at-2");
    assert_eq!(stored.tokens.refresh_token, "rt-1");
    assert_eq!(stored.tokens.user_id, Some(42));
}

#[tokio::test]
async fn ensure_fresh_token_refreshes_when_expiring() {
    let server = FixtureServer::start();
    server.route("POST", "/token", RouteResponse::json(200, TOKENS_JSON));
    let client = client_for(&server, Arc::new(MemoryTokenStore::default())).await;
    // expires_in 0 => already expired => must refresh.
    client
        .set_session(AuthTokens {
            expires_in: 0,
            ..tokens("at-old", "rt-1")
        })
        .await
        .unwrap();

    let fresh = client.ensure_fresh_token().await.unwrap();
    assert_eq!(fresh.access_token, "at-1");
    assert_eq!(server.hit_count("POST", "/token"), 1);
}

// --- acceptance: restart-from-storage resumes --------------------------------

#[tokio::test]
async fn restart_from_storage_resumes_without_network() {
    let server = FixtureServer::start();
    fixture_with_token_success(&server);
    let store = Arc::new(MemoryTokenStore::default());

    {
        let client = client_for(&server, store.clone()).await;
        client.start_device_auth().await.unwrap();
        client.poll_device_token("dc-1").await.unwrap().unwrap();
    }

    let hits_before = server.hit_count("POST", "/token");
    let client2 = AuthClient::builder()
        .auth_base_url(server.base_url())
        .login_base_url(server.base_url())
        .retry_policy(tidal::http::RetryPolicy::NO_DELAY)
        .store(store)
        .build()
        .unwrap();
    assert!(client2.restore().await.unwrap());
    assert_eq!(client2.access_token().as_deref(), Some("at-1"));
    assert!(client2.credentials_configured().await);
    assert_eq!(
        server.hit_count("POST", "/token"),
        hits_before,
        "restore must not hit the network"
    );
}

// --- acceptance: concurrent refresh single-flights ---------------------------

#[tokio::test(flavor = "multi_thread", worker_threads = 4)]
async fn concurrent_refresh_single_flights() {
    let server = FixtureServer::start();
    server.route("POST", "/token", RouteResponse::json(200, TOKENS_JSON).with_delay(150));
    let client = Arc::new(client_for(&server, Arc::new(MemoryTokenStore::default())).await);
    client.set_session(tokens("at-0", "rt-1")).await.unwrap();

    let mut handles = Vec::new();
    for _ in 0..8 {
        let client = client.clone();
        handles.push(tokio::spawn(async move { client.refresh().await }));
    }
    for handle in handles {
        let got = handle.await.unwrap().unwrap();
        assert_eq!(got.access_token, "at-1");
    }
    assert_eq!(
        server.hit_count("POST", "/token"),
        1,
        "exactly one refresh may reach the wire"
    );

    // A later refresh is a new flight (the slot self-clears).
    client.refresh().await.unwrap();
    assert_eq!(server.hit_count("POST", "/token"), 2);
}

// --- acceptance: empty-credential state errors cleanly -----------------------

#[tokio::test]
async fn empty_credentials_error_cleanly() {
    let server = FixtureServer::start();
    let client = AuthClient::builder()
        .auth_base_url(server.base_url())
        .login_base_url(server.base_url())
        .retry_policy(tidal::http::RetryPolicy::NO_DELAY)
        .build()
        .unwrap();

    let err = client.start_device_auth().await.unwrap_err();
    assert_eq!(err.kind(), tidal::TidalErrorKind::IllegalConfiguration);
    assert_eq!(err.code(), "cfg");

    let err = client
        .begin_pkce("http://127.0.0.1/cb", &LoginConfig::default())
        .await
        .unwrap_err();
    assert_eq!(err.kind(), tidal::TidalErrorKind::IllegalConfiguration);

    // No session and no credentials: refresh fails typed, no panic.
    let err = client.refresh().await.unwrap_err();
    assert_eq!(err.kind(), tidal::TidalErrorKind::IllegalConfiguration);

    // No fixture routes were consumed.
    assert_eq!(server.requests().len(), 0);
}

// --- PKCE -------------------------------------------------------------------

#[tokio::test]
async fn pkce_begin_and_finalize_round_trip() {
    let server = FixtureServer::start();
    server.route("POST", "/token", RouteResponse::json(200, TOKENS_JSON));
    let store = Arc::new(MemoryTokenStore::default());
    let client = client_for(&server, store.clone()).await;

    let login = client
        .begin_pkce("http://127.0.0.1:8765/callback", &LoginConfig::default())
        .await
        .unwrap();
    // Standard authorize URL, Gribble's own redirect, no android impersonation.
    assert!(login.authorize_url.contains("response_type=code"));
    assert!(
        login
            .authorize_url
            .contains("redirect_uri=http%3A%2F%2F127.0.0.1%3A8765%2Fcallback")
    );
    assert!(login.authorize_url.contains("code_challenge_method=S256"));
    assert!(!login.authorize_url.contains("appMode"));
    assert!(!login.authorize_url.contains("tidal.com/android"));

    let got = client
        .finalize_pkce("auth-code-1", "http://127.0.0.1:8765/callback", &login)
        .await
        .unwrap();
    assert_eq!(got.access_token, "at-1");

    // The exchange carried the verifier and our redirect.
    let requests = server.requests();
    let token_req = requests.iter().find(|r| r.path == "/token").expect("token request");
    assert!(token_req.body.contains("grant_type=authorization_code"));
    assert!(token_req.body.contains("code=auth-code-1"));
    assert!(
        token_req
            .body
            .contains(&format!("code_verifier={}", login.code_verifier))
    );
    assert!(
        token_req
            .body
            .contains("redirect_uri=http%3A%2F%2F127.0.0.1%3A8765%2Fcallback")
    );

    let stored = store.load().unwrap().unwrap();
    assert_eq!(stored.tokens.access_token, "at-1");
}

// --- rate gate ---------------------------------------------------------------

#[tokio::test]
async fn rate_gate_paces_token_calls() {
    let server = FixtureServer::start();
    server.route(
        "POST",
        "/token",
        RouteResponse::json(429, "{}").with_header("Retry-After", "30"),
    );
    let client = client_for(&server, Arc::new(MemoryTokenStore::default())).await;
    client.set_session(tokens("at-1", "rt-1")).await.unwrap();

    let err = client.refresh().await.unwrap_err();
    assert_eq!(err.kind(), tidal::TidalErrorKind::RateLimited);
    assert_eq!(server.hit_count("POST", "/token"), 1);

    // Gate closed: second call must not reach the wire.
    let err = client.refresh().await.unwrap_err();
    assert_eq!(err.kind(), tidal::TidalErrorKind::RateLimited);
    assert_eq!(server.hit_count("POST", "/token"), 1);
}

// --- failure semantics -------------------------------------------------------

#[tokio::test]
async fn refresh_invalid_grant_clears_session() {
    let server = FixtureServer::start();
    server.route(
        "POST",
        "/token",
        RouteResponse::json(400, r#"{"error":"invalid_grant","error_description":"expired"}"#),
    );
    let store = Arc::new(MemoryTokenStore::default());
    let client = client_for(&server, store.clone()).await;
    client.set_session(tokens("at-1", "rt-1")).await.unwrap();

    let err = client.refresh().await.unwrap_err();
    assert_eq!(err.kind(), tidal::TidalErrorKind::TokenResponse);
    assert_eq!(err.backend_code(), Some("invalid_grant"));
    // Dead refresh token is a logout event: session and store are cleared.
    assert!(client.access_token().is_none());
    assert!(store.load().unwrap().is_none());
}

#[tokio::test]
async fn logout_clears_store_but_keeps_credentials() {
    let server = FixtureServer::start();
    fixture_with_token_success(&server);
    let store = Arc::new(MemoryTokenStore::default());
    let client = client_for(&server, store.clone()).await;
    client.set_session(tokens("at-1", "rt-1")).await.unwrap();

    client.logout().await.unwrap();
    assert!(client.access_token().is_none());
    assert!(store.load().unwrap().is_none());
    assert!(client.credentials_configured().await);
}
