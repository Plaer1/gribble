//! Auth: device-code flow, auth-code + PKCE (S256), persisted tokens, and a
//! single-flight refresh.
//!
//! Design points (from the SONE audit and the tidal-sdk Auth contract):
//! - Credentials are BYO: [`AuthClient::set_credentials`] is the only source of
//!   a client id/secret. Nothing is embedded in this crate. An empty slot is a
//!   supported state and produces a typed [`TidalErrorKind::IllegalConfiguration`]
//!   error, never a panic.
//! - The authorize URL is the standard one, parameterized by the host's own
//!   registered redirect URI. No `appMode=android`, no third-party redirect.
//! - Exactly one refresher task owns token renewal: concurrent [`AuthClient::refresh`]
//!   callers share a single in-flight request (the ban vector is parallel
//!   refresh storms).
//! - Token/secret values are never logged; [`AuthTokens`]' `Debug` is redacted
//!   and response bodies from the token endpoint never enter error text.

pub mod pkce;
pub mod store;

pub use pkce::{LoginConfig, PkceChallenge};
pub use store::{FileTokenStore, MemoryTokenStore, StoredSession, TokenStore};

use std::fmt;
use std::sync::Arc;
use std::time::Duration;

use futures::future::{BoxFuture, FutureExt, Shared};
use serde::{Deserialize, Serialize};
use tokio::sync::Mutex;

use crate::error::{TidalError, TidalErrorKind, redact};
use crate::http::{HttpClient, RetryPolicy};
use crate::now_ms;

/// Token endpoint base (device authorization + token grants).
pub const DEFAULT_AUTH_BASE_URL: &str = "https://auth.tidal.com/v1/oauth2";
/// Scopes requested for playback-capable sessions (SONE's set).
pub const SCOPES: &str = "r_usr w_usr w_sub";
/// Refresh this long before the measured expiry.
const EXPIRY_SKEW_SECS: u64 = 60;

/// OAuth token set as returned by the token endpoint (wire snake_case).
#[derive(Clone, Serialize, Deserialize)]
pub struct AuthTokens {
    pub access_token: String,
    pub refresh_token: String,
    pub expires_in: u64,
    pub token_type: String,
    #[serde(default)]
    pub user_id: Option<u64>,
}

impl fmt::Debug for AuthTokens {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        f.debug_struct("AuthTokens")
            .field("access_token", &"<redacted>")
            .field("refresh_token", &"<redacted>")
            .field("expires_in", &self.expires_in)
            .field("token_type", &self.token_type)
            .field("user_id", &self.user_id)
            .finish()
    }
}

/// Device authorization response (RFC 8628 shape).
#[derive(Debug, Clone, Serialize, Deserialize)]
pub struct DeviceAuthResponse {
    pub device_code: String,
    pub user_code: String,
    pub verification_uri: String,
    #[serde(default)]
    pub verification_uri_complete: Option<String>,
    pub expires_in: u64,
    pub interval: u64,
}

/// Returned by [`AuthClient::begin_pkce`]: open `authorize_url`, keep the
/// verifier for [`AuthClient::finalize_pkce`].
#[derive(Debug, Clone)]
pub struct PkceLogin {
    pub authorize_url: String,
    pub code_verifier: String,
    pub client_unique_key: String,
}

/// Tokens plus when they were obtained, for expiry accounting.
#[derive(Debug, Clone)]
struct SessionData {
    tokens: AuthTokens,
    obtained_at_ms: i64,
}

impl SessionData {
    fn expires_at_ms(&self) -> i64 {
        self.obtained_at_ms + self.tokens.expires_in as i64 * 1000
    }

    fn is_expiring_within(&self, skew_ms: i64) -> bool {
        now_ms() + skew_ms >= self.expires_at_ms()
    }
}

struct AuthState {
    client_id: String,
    client_secret: String,
    session: Option<SessionData>,
}

impl AuthState {
    fn credentials_configured(&self) -> bool {
        !self.client_id.is_empty()
    }

    fn require_credentials(&self) -> Result<(), TidalError> {
        if self.credentials_configured() {
            Ok(())
        } else {
            Err(TidalError::config("client ID is not set — call set_credentials first"))
        }
    }
}

type SharedRefresh = Shared<BoxFuture<'static, Result<AuthTokens, TidalError>>>;

struct Inner {
    http: HttpClient,
    auth_base_url: String,
    login_base_url: String,
    state: std::sync::Mutex<AuthState>,
    store: std::sync::Mutex<Option<Arc<dyn TokenStore>>>,
    inflight: Mutex<Option<SharedRefresh>>,
}

/// Snapshot provider for downstream modules (streams, reporting).
pub trait TokenProvider: Send + Sync {
    fn access_token(&self) -> Option<String>;
    fn client_id(&self) -> String;
}

pub struct AuthClient {
    inner: Arc<Inner>,
}

impl TokenProvider for AuthClient {
    fn access_token(&self) -> Option<String> {
        AuthClient::access_token(self)
    }

    fn client_id(&self) -> String {
        self.try_client_id().unwrap_or_default()
    }
}

pub struct AuthClientBuilder {
    auth_base_url: String,
    login_base_url: String,
    timeout: Duration,
    retry: RetryPolicy,
    store: Option<Arc<dyn TokenStore>>,
    http: Option<HttpClient>,
}

impl Default for AuthClientBuilder {
    fn default() -> Self {
        Self {
            auth_base_url: DEFAULT_AUTH_BASE_URL.to_string(),
            login_base_url: pkce::DEFAULT_LOGIN_BASE_URL.to_string(),
            timeout: Duration::from_secs(30),
            retry: RetryPolicy::STANDARD,
            store: None,
            http: None,
        }
    }
}

impl AuthClientBuilder {
    pub fn auth_base_url(mut self, url: impl Into<String>) -> Self {
        self.auth_base_url = url.into();
        self
    }

    pub fn login_base_url(mut self, url: impl Into<String>) -> Self {
        self.login_base_url = url.into();
        self
    }

    pub fn timeout(mut self, timeout: Duration) -> Self {
        self.timeout = timeout;
        self
    }

    pub fn retry_policy(mut self, retry: RetryPolicy) -> Self {
        self.retry = retry;
        self
    }

    pub fn store(mut self, store: Arc<dyn TokenStore>) -> Self {
        self.store = Some(store);
        self
    }

    /// Share one HTTP client (and therefore one rate gate) across modules.
    pub fn http(mut self, http: HttpClient) -> Self {
        self.http = Some(http);
        self
    }

    pub fn build(self) -> Result<AuthClient, TidalError> {
        let http = match self.http {
            Some(http) => http,
            None => HttpClient::new(self.timeout, self.retry)?,
        };
        Ok(AuthClient {
            inner: Arc::new(Inner {
                http,
                auth_base_url: self.auth_base_url,
                login_base_url: self.login_base_url,
                state: std::sync::Mutex::new(AuthState {
                    client_id: String::new(),
                    client_secret: String::new(),
                    session: None,
                }),
                store: std::sync::Mutex::new(self.store),
                inflight: Mutex::new(None),
            }),
        })
    }
}

impl AuthClient {
    pub fn builder() -> AuthClientBuilder {
        AuthClientBuilder::default()
    }

    /// BYO credential slot. `client_secret` may be empty (public clients).
    pub async fn set_credentials(&self, client_id: &str, client_secret: &str) {
        let mut state = self.inner.state.lock().unwrap();
        state.client_id = client_id.to_string();
        state.client_secret = client_secret.to_string();
    }

    pub fn set_store(&self, store: Arc<dyn TokenStore>) {
        *self.inner.store.lock().unwrap() = Some(store);
    }

    pub fn http(&self) -> &HttpClient {
        &self.inner.http
    }

    fn try_client_id(&self) -> Option<String> {
        let state = self.inner.state.lock().unwrap();
        state.credentials_configured().then(|| state.client_id.clone())
    }

    pub async fn credentials_configured(&self) -> bool {
        self.inner.state.lock().unwrap().credentials_configured()
    }

    // --- persistence -------------------------------------------------------

    async fn persist(&self, session: &SessionData) {
        let store = self.inner.store.lock().unwrap().clone();
        let Some(store) = store else { return };
        let state = self.inner.state.lock().unwrap();
        let stored = StoredSession {
            tokens: session.tokens.clone(),
            obtained_at_ms: session.obtained_at_ms,
            client_id: state.client_id.clone(),
            client_secret: state.client_secret.clone(),
        };
        drop(state);
        if let Err(e) = store.save(&stored) {
            log_warn(&format!("failed to persist session: {e}"));
        }
    }

    /// Restore a previously persisted session (tokens + user-supplied
    /// credentials). Returns `true` when a session was restored. No network.
    pub async fn restore(&self) -> Result<bool, TidalError> {
        let store = self.inner.store.lock().unwrap().clone();
        let Some(store) = store else {
            return Ok(false);
        };
        let Some(stored) = store.load()? else {
            return Ok(false);
        };
        let mut state = self.inner.state.lock().unwrap();
        if !stored.client_id.is_empty() {
            state.client_id = stored.client_id;
            state.client_secret = stored.client_secret;
        }
        state.session = Some(SessionData {
            tokens: stored.tokens,
            obtained_at_ms: stored.obtained_at_ms,
        });
        Ok(true)
    }

    /// Local logout: drop in-memory session and clear the store. Credentials
    /// stay configured for the next login.
    pub async fn logout(&self) -> Result<(), TidalError> {
        {
            let mut state = self.inner.state.lock().unwrap();
            state.session = None;
        }
        let store = self.inner.store.lock().unwrap().clone();
        if let Some(store) = store {
            store.clear()?;
        }
        Ok(())
    }

    // --- session state -----------------------------------------------------

    /// Current access token snapshot, if any (not a refresh trigger).
    pub fn access_token(&self) -> Option<String> {
        // The lock is uncontended and held briefly; blocking here is fine even
        // on an async runtime.
        let state = self.inner.state.try_lock().ok()?;
        state.session.as_ref().map(|s| s.tokens.access_token.clone())
    }

    /// Async variant of [`AuthClient::access_token`] for callers already in an
    /// async context.
    pub async fn access_token_async(&self) -> Option<String> {
        let state = self.inner.state.lock().unwrap();
        state.session.as_ref().map(|s| s.tokens.access_token.clone())
    }

    /// Current tokens, if any.
    pub async fn session_tokens(&self) -> Option<AuthTokens> {
        let state = self.inner.state.lock().unwrap();
        state.session.as_ref().map(|s| s.tokens.clone())
    }

    /// Install tokens obtained elsewhere (import path). Persisted like any
    /// other login.
    pub async fn set_session(&self, tokens: AuthTokens) -> Result<(), TidalError> {
        let session = SessionData {
            tokens,
            obtained_at_ms: now_ms(),
        };
        self.inner.state.lock().unwrap().session = Some(session.clone());
        self.persist(&session).await;
        Ok(())
    }

    fn install_session(state: &mut AuthState, tokens: AuthTokens) -> SessionData {
        let session = SessionData {
            tokens,
            obtained_at_ms: now_ms(),
        };
        state.session = Some(session.clone());
        session
    }

    /// A token suitable for API calls: the current one when it is not close to
    /// expiry, otherwise a single-flight refresh.
    pub async fn ensure_fresh_token(&self) -> Result<AuthTokens, TidalError> {
        {
            let state = self.inner.state.lock().unwrap();
            let Some(session) = &state.session else {
                return Err(TidalError::not_authenticated());
            };
            if !session.is_expiring_within(EXPIRY_SKEW_SECS as i64 * 1000) {
                return Ok(session.tokens.clone());
            }
        }
        self.refresh().await
    }

    // --- device flow -------------------------------------------------------

    /// Step 1 of the device-code flow. The user enters `user_code` at
    /// `verification_uri` (or opens `verification_uri_complete`); poll with
    /// [`AuthClient::poll_device_token`] afterwards.
    pub async fn start_device_auth(&self) -> Result<DeviceAuthResponse, TidalError> {
        let (client_id, client_secret) = {
            let state = self.inner.state.lock().unwrap();
            state.require_credentials()?;
            (state.client_id.clone(), state.client_secret.clone())
        };
        let mut form = vec![("client_id", client_id.as_str()), ("scope", SCOPES)];
        if !client_secret.is_empty() {
            form.push(("client_secret", client_secret.as_str()));
        }
        let url = format!(
            "{}/device_authorization",
            self.inner.auth_base_url.trim_end_matches('/')
        );
        let resp = self.inner.http.post_form_retried(&url, &form).await?;
        let status = resp.status().as_u16();
        let body = resp.text().await.unwrap_or_default();
        if status == 400 && (body.contains("not a Limited Input Device client") || body.contains("sub_status\":1002")) {
            return Err(TidalError::config(
                "this client ID does not support the device-code flow; \
                 register a limited-input/device client or use the PKCE flow",
            ));
        }
        if !(200..300).contains(&status) {
            return Err(token_endpoint_error(status, &body));
        }
        serde_json::from_str::<DeviceAuthResponse>(&body)
            .map_err(|e| TidalError::parse(format!("malformed device authorization response: {e}")))
    }

    /// Step 2 of the device-code flow. `Ok(None)` means the user has not
    /// authorized yet — keep polling at the returned `interval`.
    pub async fn poll_device_token(&self, device_code: &str) -> Result<Option<AuthTokens>, TidalError> {
        let (client_id, client_secret) = {
            let state = self.inner.state.lock().unwrap();
            state.require_credentials()?;
            (state.client_id.clone(), state.client_secret.clone())
        };
        let mut form = vec![
            ("client_id", client_id.as_str()),
            ("device_code", device_code),
            ("grant_type", "urn:ietf:params:oauth:grant-type:device_code"),
            ("scope", SCOPES),
        ];
        if !client_secret.is_empty() {
            form.push(("client_secret", client_secret.as_str()));
        }
        let url = format!("{}/token", self.inner.auth_base_url.trim_end_matches('/'));
        let resp = self.inner.http.post_form_retried(&url, &form).await?;
        let status = resp.status().as_u16();
        let body = resp.text().await.unwrap_or_default();

        if status == 400 && (body.contains("authorization_pending") || body.contains("slow_down")) {
            return Ok(None);
        }
        if !(200..300).contains(&status) {
            return Err(token_endpoint_error(status, &body));
        }
        let tokens = parse_token_response(&body, None, None)?;
        {
            let mut state = self.inner.state.lock().unwrap();
            Self::install_session(&mut state, tokens.clone());
        }
        self.persist(&SessionData {
            tokens: tokens.clone(),
            obtained_at_ms: now_ms(),
        })
        .await;
        Ok(Some(tokens))
    }

    // --- PKCE (auth code + S256) ------------------------------------------

    /// Step 1 of the standard login: build the authorize URL for the host's
    /// own registered redirect URI. Send the user there and hand the result of
    /// [`AuthClient::finalize_pkce`] the untouched code.
    pub async fn begin_pkce(&self, redirect_uri: &str, login_config: &LoginConfig) -> Result<PkceLogin, TidalError> {
        let client_id = {
            let state = self.inner.state.lock().unwrap();
            state.require_credentials()?;
            state.client_id.clone()
        };
        let challenge = pkce::generate();
        let authorize_url = pkce::build_authorize_url(
            &self.inner.login_base_url,
            &client_id,
            redirect_uri,
            SCOPES,
            &challenge,
            login_config,
        )?;
        Ok(PkceLogin {
            authorize_url,
            code_verifier: challenge.code_verifier,
            client_unique_key: challenge.client_unique_key,
        })
    }

    /// Step 2 of the standard login: exchange the authorization code.
    pub async fn finalize_pkce(
        &self,
        code: &str,
        redirect_uri: &str,
        login: &PkceLogin,
    ) -> Result<AuthTokens, TidalError> {
        let (client_id, client_secret) = {
            let state = self.inner.state.lock().unwrap();
            state.require_credentials()?;
            (state.client_id.clone(), state.client_secret.clone())
        };
        let mut form = vec![
            ("code", code),
            ("client_id", client_id.as_str()),
            ("grant_type", "authorization_code"),
            ("redirect_uri", redirect_uri),
            ("scope", SCOPES),
            ("code_verifier", login.code_verifier.as_str()),
            ("client_unique_key", login.client_unique_key.as_str()),
        ];
        if !client_secret.is_empty() {
            form.push(("client_secret", client_secret.as_str()));
        }
        let url = format!("{}/token", self.inner.auth_base_url.trim_end_matches('/'));
        let resp = self.inner.http.post_form_retried(&url, &form).await?;
        let status = resp.status().as_u16();
        let body = resp.text().await.unwrap_or_default();
        if !(200..300).contains(&status) {
            return Err(token_endpoint_error(status, &body));
        }
        let tokens = parse_token_response(&body, None, None)?;
        {
            let mut state = self.inner.state.lock().unwrap();
            Self::install_session(&mut state, tokens.clone());
        }
        self.persist(&SessionData {
            tokens: tokens.clone(),
            obtained_at_ms: now_ms(),
        })
        .await;
        Ok(tokens)
    }

    // --- refresh -----------------------------------------------------------

    /// Renew the access token. Concurrent callers share one in-flight request
    /// (single-flight): a refresh storm is the account-flag vector, so at most
    /// one refresh is ever on the wire from this client.
    pub async fn refresh(&self) -> Result<AuthTokens, TidalError> {
        let mut slot = self.inner.inflight.lock().await;
        if let Some(inflight) = &*slot {
            let inflight = inflight.clone();
            drop(slot);
            return inflight.await;
        }
        let fut: SharedRefresh = Self::refresh_future(self.inner.clone()).boxed().shared();
        *slot = Some(fut.clone());
        drop(slot);
        fut.await
    }

    /// The one refresher task. Clears the in-flight slot on completion (before
    /// producing its output), so late callers can never join a completed
    /// flight and must start a new one.
    fn refresh_future(inner: Arc<Inner>) -> BoxFuture<'static, Result<AuthTokens, TidalError>> {
        async move {
            let result = Self::do_refresh(&inner).await;
            *inner.inflight.lock().await = None;
            result
        }
        .boxed()
    }

    async fn do_refresh(inner: &Inner) -> Result<AuthTokens, TidalError> {
        let (client_id, client_secret, old_tokens) = {
            let state = inner.state.lock().unwrap();
            state.require_credentials()?;
            let session = state.session.as_ref().ok_or_else(TidalError::not_authenticated)?;
            (
                state.client_id.clone(),
                state.client_secret.clone(),
                session.tokens.clone(),
            )
        };
        let mut form = vec![
            ("client_id", client_id.as_str()),
            ("refresh_token", old_tokens.refresh_token.as_str()),
            ("grant_type", "refresh_token"),
            ("scope", SCOPES),
        ];
        if !client_secret.is_empty() {
            form.push(("client_secret", client_secret.as_str()));
        }
        let url = format!("{}/token", inner.auth_base_url.trim_end_matches('/'));
        let resp = inner.http.post_form_retried(&url, &form).await?;
        let status = resp.status().as_u16();
        let body = resp.text().await.unwrap_or_default();

        if (200..300).contains(&status) {
            let tokens = parse_token_response(&body, Some(&old_tokens), old_tokens.user_id)?;
            let session = {
                let mut state = inner.state.lock().unwrap();
                Self::install_session(&mut state, tokens.clone())
            };
            // Persist immediately: without this the stored token stays stale.
            let store = inner.store.lock().unwrap().clone();
            if let Some(store) = store {
                let stored = StoredSession {
                    tokens: session.tokens.clone(),
                    obtained_at_ms: session.obtained_at_ms,
                    client_id: client_id.clone(),
                    client_secret: client_secret.clone(),
                };
                if let Err(e) = store.save(&stored) {
                    log_warn(&format!("failed to persist refreshed session: {e}"));
                }
            }
            return Ok(tokens);
        }

        // 400/401 from the refresh grant is a logout event (tidal-sdk Auth):
        // the refresh token is dead; clear the session so the host re-logs-in.
        if status == 400 || status == 401 {
            {
                let mut state = inner.state.lock().unwrap();
                state.session = None;
            }
            let store = inner.store.lock().unwrap().clone();
            if let Some(store) = store {
                let _ = store.clear();
            }
            return Err(token_endpoint_error(status, &body));
        }
        if status >= 500 {
            return Err(TidalError::retryable(format!(
                "token endpoint unavailable (HTTP {status})"
            )));
        }
        Err(token_endpoint_error(status, &body))
    }
}

/// Parse a token endpoint success body. `refresh_token` may be absent on
/// refresh (keep the old one); `user_id` falls back to the previous value.
fn parse_token_response(
    body: &str,
    previous: Option<&AuthTokens>,
    previous_user_id: Option<u64>,
) -> Result<AuthTokens, TidalError> {
    #[derive(Deserialize)]
    struct TokenResponse {
        access_token: String,
        #[serde(default)]
        refresh_token: Option<String>,
        expires_in: u64,
        token_type: String,
        #[serde(default)]
        user_id: Option<u64>,
    }
    let parsed: TokenResponse =
        serde_json::from_str(body).map_err(|e| TidalError::parse(format!("malformed token response: {e}")))?;
    Ok(AuthTokens {
        access_token: parsed.access_token,
        refresh_token: parsed
            .refresh_token
            .or_else(|| previous.map(|p| p.refresh_token.clone()))
            .unwrap_or_default(),
        expires_in: parsed.expires_in,
        token_type: parsed.token_type,
        user_id: parsed.user_id.or(previous_user_id),
    })
}

/// Error from a failed token/auth-endpoint call. The body never enters the
/// message verbatim: OAuth error bodies are short and usually contain no
/// secrets, but they are redacted anyway. The backend `error` field is carried
/// as `backend_code`.
fn token_endpoint_error(status: u16, body: &str) -> TidalError {
    #[derive(Deserialize)]
    struct OAuthError {
        #[serde(default)]
        error: Option<String>,
        #[serde(default)]
        error_description: Option<String>,
    }
    let parsed = serde_json::from_str::<OAuthError>(body).ok();
    let backend_code = parsed.as_ref().and_then(|p| p.error.clone()).filter(|s| !s.is_empty());
    let detail = parsed
        .as_ref()
        .and_then(|p| p.error_description.clone())
        .filter(|s| !s.is_empty())
        .map(|d| redact(&d))
        .unwrap_or_else(|| format!("HTTP {status}"));
    let kind = if status == 429 {
        TidalErrorKind::RateLimited
    } else if status == 400 || status == 401 {
        TidalErrorKind::TokenResponse
    } else if (500..600).contains(&status) {
        TidalErrorKind::Retryable
    } else {
        TidalErrorKind::TokenResponse
    };
    let code = match kind {
        TidalErrorKind::RateLimited => "rate",
        TidalErrorKind::Retryable => "retry",
        _ => "tok",
    };
    let mut err = TidalError::new(kind, code, redact(&detail));
    if let Some(backend) = backend_code {
        err = err.with_backend_code(backend);
    }
    err
}

/// Minimal logging hook: only redacted, secret-free text reaches it. The host
/// can install a real logger later; stderr keeps the crate standalone.
fn log_warn(message: &str) {
    eprintln!("[tidal] {message}");
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn token_debug_is_redacted() {
        let t = AuthTokens {
            access_token: "at-secret".into(),
            refresh_token: "rt-secret".into(),
            expires_in: 3600,
            token_type: "Bearer".into(),
            user_id: Some(1),
        };
        let out = format!("{t:?}");
        assert!(!out.contains("at-secret"), "{out}");
        assert!(!out.contains("rt-secret"), "{out}");
    }

    #[test]
    fn expiry_math() {
        let s = SessionData {
            tokens: AuthTokens {
                access_token: "a".into(),
                refresh_token: "r".into(),
                expires_in: 60,
                token_type: "Bearer".into(),
                user_id: None,
            },
            obtained_at_ms: now_ms(),
        };
        assert!(!s.is_expiring_within(1_000));
        assert!(s.is_expiring_within(61_000));
    }

    #[test]
    fn token_endpoint_error_never_leaks_body_secrets() {
        let body = r#"{"error":"invalid_grant","error_description":"bad token xyz-secret-value"}"#;
        let e = token_endpoint_error(400, body);
        assert_eq!(e.backend_code(), Some("invalid_grant"));
        assert!(!e.to_string().contains("xyz-secret-value"), "{e}");
        assert_eq!(e.kind(), TidalErrorKind::TokenResponse);
    }

    #[test]
    fn parse_token_response_keeps_old_refresh_token() {
        let old = AuthTokens {
            access_token: "old-at".into(),
            refresh_token: "old-rt".into(),
            expires_in: 1,
            token_type: "Bearer".into(),
            user_id: Some(9),
        };
        let body = r#"{"access_token":"new-at","expires_in":604800,"token_type":"Bearer"}"#;
        let t = parse_token_response(body, Some(&old), old.user_id).unwrap();
        assert_eq!(t.access_token, "new-at");
        assert_eq!(t.refresh_token, "old-rt");
        assert_eq!(t.user_id, Some(9));
    }
}
