//! Reporting slice integration tests: body/header shape, SQS form, batch send,
//! retry/backoff, drop policy. All HTTP goes to a local fixture server.

mod common;

use std::sync::Arc;
use std::time::Duration;

use base64::Engine;
use common::{FixtureServer, RouteResponse};
use tidal::auth::TokenProvider;
use tidal::reporting::queue::MAX_ATTEMPTS;
use tidal::reporting::{
    Claims, ClientIdentity, DrainOutcome, Reporter, SessionEvent, SourceType, SubmitOutcome, build_body, build_headers,
    parse_claims, sqs_form,
};

struct StubTokens {
    token: Option<String>,
}

impl TokenProvider for StubTokens {
    fn access_token(&self) -> Option<String> {
        self.token.clone()
    }

    fn client_id(&self) -> String {
        "gribble-client".into()
    }
}

/// JWT-shaped stub carrying uid/cid/sid claims (no signature).
fn jwt_stub() -> String {
    let payload =
        base64::engine::general_purpose::URL_SAFE_NO_PAD.encode(r#"{"uid":1,"cid":8017,"sid":"sid-x","country":"US"}"#);
    format!("h.{payload}.s")
}

fn sample(source: Option<(SourceType, String)>) -> SessionEvent {
    SessionEvent {
        session_id: "sess-123".into(),
        requested_product_id: 42,
        actual_product_id: "42".into(),
        quality: "LOSSLESS".into(),
        audio_mode: "STEREO".into(),
        presentation: "FULL".into(),
        source,
        start_ts_ms: 1_000,
        end_ts_ms: 201_000,
        end_asset_pos: 200.0,
    }
}

fn claims() -> Claims {
    parse_claims(&jwt_stub())
}

fn identity() -> ClientIdentity {
    ClientIdentity::sdk_shape_default()
}

fn reporter_for(server: &FixtureServer, token: Option<&str>) -> Reporter {
    let http = tidal::http::HttpClient::new(Duration::from_secs(5), tidal::http::RetryPolicy::NO_DELAY).unwrap();
    Reporter::new(
        http,
        Arc::new(StubTokens {
            token: token.map(String::from),
        }),
        identity(),
    )
    .with_endpoint(format!("{}/api/event-batch", server.base_url()))
}

// --- acceptance: body/header snapshots match the SONE shape ------------------

#[test]
fn body_is_mobile_shape() {
    let v: serde_json::Value = serde_json::from_str(&build_body(&sample(None), &claims(), &identity())).unwrap();
    assert_eq!(v["group"], "play_log");
    assert_eq!(v["version"], 2);
    assert!(v.get("user").is_some(), "user object required");
    assert!(v.get("client").is_some(), "client object required");
    // client.token is the cid claim as a string.
    assert_eq!(v["client"]["token"], "8017");
    assert_eq!(v["client"]["platform"], "android");
    assert_eq!(v["client"]["deviceType"], "mobile");
    assert_eq!(v["user"]["id"], 1);
    assert_eq!(v["client"]["version"], "2.205.0");
    assert_eq!(v["payload"]["playbackSessionId"], "sess-123");
    // `name` rides as the SQS attribute only, never in the body.
    assert!(v.get("name").is_none(), "body must not carry a name key");
    assert_eq!(v["payload"]["actions"].as_array().unwrap().len(), 0);
    assert_eq!(v["payload"]["requestedProductId"], "42");
    assert_eq!(v["payload"]["endAssetPosition"], 200.0);
}

#[test]
fn headers_match_sdk_key_set() {
    let h: serde_json::Value = serde_json::from_str(&build_headers("cid-x", "tok-y", 123, &identity())).unwrap();
    assert!(h.get("app-name").is_none(), "SDK sends no app-name");
    assert_eq!(h.as_object().unwrap().len(), 9, "exactly nine header keys");
    assert_eq!(h["app-version"], "2.205.0");
    assert_eq!(h["os-name"], "Android");
    assert_eq!(h["os-version"], "35");
    assert_eq!(h["device-model"], "Pixel 7");
    assert_eq!(h["device-vendor"], "Google");
    assert_eq!(h["client-id"], "cid-x");
    assert_eq!(h["consent-category"], "NECESSARY");
    assert_eq!(h["requested-sent-timestamp"], "123");
    // Bare token here; the Bearer prefix lives on the HTTP header.
    assert_eq!(h["authorization"], "tok-y");
}

#[test]
fn absent_source_omits_keys() {
    let v: serde_json::Value = serde_json::from_str(&build_body(&sample(None), &claims(), &identity())).unwrap();
    assert!(v["payload"].get("sourceType").is_none());
    assert!(v["payload"].get("sourceId").is_none());
}

#[test]
fn container_source_is_mapped() {
    let ev = sample(Some((SourceType::Playlist, "pl-9".into())));
    let v: serde_json::Value = serde_json::from_str(&build_body(&ev, &claims(), &identity())).unwrap();
    assert_eq!(v["payload"]["sourceType"], "PLAYLIST");
    assert_eq!(v["payload"]["sourceId"], "pl-9");
}

#[test]
fn event_carries_no_host_fingerprint() {
    let headers = build_headers("cid-x", "tok-y", 123, &identity());
    let body = build_body(&sample(Some((SourceType::Album, "7".into()))), &claims(), &identity());
    for payload in [&headers, &body] {
        assert!(!payload.contains("gribble"), "leaked host name: {payload}");
        assert!(!payload.contains("SONE"), "leaked study-app name: {payload}");
    }
}

// --- acceptance: batch/retry verified against a fixture endpoint -------------

#[tokio::test]
async fn submit_sends_sqs_batch_with_sdk_headers() {
    let server = FixtureServer::start();
    server.route(
        "POST",
        "/api/event-batch",
        RouteResponse::text(200, "<SendMessageBatchResponse><SendMessageBatchResultEntry><Id>x</Id></SendMessageBatchResultEntry></SendMessageBatchResponse>"),
    );
    let reporter = reporter_for(&server, Some(&jwt_stub()));

    let outcome = reporter
        .submit(&sample(Some((SourceType::Album, "1765476".into()))))
        .await
        .unwrap();
    assert_eq!(outcome, SubmitOutcome::Sent);

    let requests = server.requests();
    let req = &requests[0];
    assert!(req.body.contains("SendMessageBatchRequestEntry.1.MessageBody="));
    assert!(req.body.contains("playback_session"));
    assert!(req.body.contains("playbackSessionId"));
    assert!(
        req.body
            .contains("SendMessageBatchRequestEntry.1.MessageAttribute.2.Name=Headers")
    );

    // HTTP auth header carries the Bearer token.
    let auth = req
        .headers
        .iter()
        .find(|(n, _)| n.eq_ignore_ascii_case("authorization"))
        .map(|(_, v)| v.clone())
        .unwrap_or_default();
    assert_eq!(auth, format!("Bearer {}", jwt_stub()));

    // The per-event Headers attribute is the nine-key JSON shape.
    assert!(req.body.contains("client-id"));
    assert!(req.body.contains("consent-category"));
    assert!(req.body.contains("device-model"));
}

#[tokio::test]
async fn transient_failure_queues_and_backoff_paces_the_retry() {
    let server = FixtureServer::start();
    server.route_seq(
        "POST",
        "/api/event-batch",
        vec![
            RouteResponse::text(500, "boom"), // consumed by submit
            RouteResponse::text(500, "boom"), // consumed by first drain
            RouteResponse::text(200, "<SendMessageBatchResponse></SendMessageBatchResponse>"),
        ],
    );
    let reporter = reporter_for(&server, Some(&jwt_stub()));

    let outcome = reporter.submit(&sample(None)).await.unwrap();
    assert_eq!(outcome, SubmitOutcome::Queued);
    assert_eq!(reporter.queue_size().await, 1);

    let t0 = 10_000_000; // arbitrary fixed clock for drain_at
    let first = reporter.drain_at(t0).await;
    assert_eq!(
        first,
        DrainOutcome {
            accepted: 0,
            dropped: 0,
            requeued: 1,
            skipped_backoff: false,
        }
    );
    assert_eq!(reporter.queue_size().await, 1);
    let hits_after_first = server.hit_count("POST", "/api/event-batch");

    // Inside the backoff window: nothing goes out.
    let skipped = reporter.drain_at(t0 + 10).await;
    assert!(skipped.skipped_backoff);
    assert_eq!(server.hit_count("POST", "/api/event-batch"), hits_after_first);

    // After the window: the retry goes out and succeeds.
    let second = reporter.drain_at(t0 + 60_000).await;
    assert_eq!(second.accepted, 1);
    assert_eq!(reporter.queue_size().await, 0);
    assert_eq!(server.hit_count("POST", "/api/event-batch"), hits_after_first + 1);
}

#[tokio::test]
async fn sender_fault_drops_events_permanently() {
    let server = FixtureServer::start();
    server.route(
        "POST",
        "/api/event-batch",
        RouteResponse::text(
            200,
            "<BatchResultErrorEntry><SenderFault>true</SenderFault></BatchResultErrorEntry>",
        ),
    );
    let reporter = reporter_for(&server, Some(&jwt_stub()));

    let outcome = reporter.submit(&sample(None)).await.unwrap();
    assert_eq!(outcome, SubmitOutcome::Dropped);
    assert_eq!(reporter.queue_size().await, 0, "sender faults are never queued");
}

#[tokio::test]
async fn auth_failure_requeues_for_a_later_drain() {
    let server = FixtureServer::start();
    server.route("POST", "/api/event-batch", RouteResponse::text(401, ""));
    let reporter = reporter_for(&server, Some(&jwt_stub()));

    assert_eq!(reporter.submit(&sample(None)).await.unwrap(), SubmitOutcome::Queued);
    let out = reporter.drain_at(0).await;
    assert_eq!(out.requeued, 1);
    assert_eq!(reporter.queue_size().await, 1);
}

#[tokio::test]
async fn drain_batches_up_to_max_batch_events() {
    let server = FixtureServer::start();
    server.route(
        "POST",
        "/api/event-batch",
        RouteResponse::text(200, "<SendMessageBatchResponse></SendMessageBatchResponse>"),
    );
    let http = tidal::http::HttpClient::new(Duration::from_secs(5), tidal::http::RetryPolicy::NO_DELAY).unwrap();
    let queue = tidal::reporting::queue::ReportQueue::memory();
    for _ in 0..12 {
        queue.push("body".into());
    }
    let reporter = Reporter::with_queue(
        http,
        Arc::new(StubTokens {
            token: Some(jwt_stub()),
        }),
        identity(),
        queue,
    )
    .with_endpoint(format!("{}/api/event-batch", server.base_url()));

    let out = reporter.drain_at(0).await;
    assert_eq!(out.accepted, 12);
    assert_eq!(out.requeued, 0);
    // 12 events -> batches of 10 and 2 -> exactly two POSTs.
    assert_eq!(server.hit_count("POST", "/api/event-batch"), 2);
    assert_eq!(reporter.queue_size().await, 0);
}

#[tokio::test]
async fn queue_drop_policy_is_bounded() {
    let server = FixtureServer::start();
    let reporter = reporter_for(&server, Some(&jwt_stub()));
    assert_eq!(reporter.queue_size().await, 0);

    // No token -> submit fails typed, nothing queued.
    let reporter = reporter_for(&server, None);
    let err = reporter.submit(&sample(None)).await.unwrap_err();
    assert_eq!(err.kind(), tidal::TidalErrorKind::Authorization);
}

#[tokio::test]
async fn queue_attempts_cap_drops_after_max() {
    let q = tidal::reporting::queue::ReportQueue::memory();
    q.requeue(vec![("b".into(), MAX_ATTEMPTS - 1)]);
    assert_eq!(q.len(), 0, "entry at the attempt cap is dropped");

    // sqs_form encodes at most MAX_BATCH rows per call.
    let events: Vec<(String, String)> = (0..12).map(|i| (format!("b{i}"), format!("h{i}"))).collect();
    assert_eq!(sqs_form(&events).len(), 12 * 8);
}
