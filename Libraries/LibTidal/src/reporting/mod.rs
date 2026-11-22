//! Playback reporting: completed plays go to TIDAL's event collector as
//! `playback_session` events, batched SQS-style, paced by the shared rate
//! gate, and queued with bounded retry when the wire fails.
//!
//! This keeps playback looking like a real client to TIDAL's backends — the
//! practice that keeps a third-party client in good standing.
//!
//! Notes:
//! - On an auth failure the batch is requeued; the host should refresh via
//!   `AuthClient` and drain again (the token provider here is a snapshot).
//! - The queue stores frozen MessageBody JSON only — never tokens. Headers are
//!   rebuilt at send time. Encryption at rest is the host's concern.

pub mod event;
pub mod queue;
pub mod tracker;

use std::sync::Arc;
use std::sync::atomic::{AtomicI64, Ordering};

pub use event::{
    Claims, ClientIdentity, EC_URL, MAX_BATCH, SendOutcome, SessionEvent, SourceType, build_body, build_headers,
    parse_claims, sqs_form,
};
pub use queue::ReportQueue;
pub use tracker::{SessionTracker, StreamMeta};

use crate::auth::TokenProvider;
use crate::error::TidalError;
use crate::http::HttpClient;
use crate::now_ms;

/// What one [`Reporter::drain`] pass did.
#[derive(Debug, Default, Clone, Copy, PartialEq, Eq)]
pub struct DrainOutcome {
    pub accepted: usize,
    pub dropped: usize,
    pub requeued: usize,
    /// Drain ran during a backoff window and did nothing.
    pub skipped_backoff: bool,
}

/// What [`Reporter::submit`] did with a single event.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum SubmitOutcome {
    Sent,
    Queued,
    /// Rejected as a sender fault — dropped, never retried.
    Dropped,
}

pub struct Reporter {
    http: HttpClient,
    endpoint: String,
    tokens: Arc<dyn TokenProvider>,
    identity: ClientIdentity,
    queue: ReportQueue,
    backoff_until_ms: AtomicI64,
}

impl Reporter {
    /// Reporter with an in-memory queue.
    pub fn new(http: HttpClient, tokens: Arc<dyn TokenProvider>, identity: ClientIdentity) -> Self {
        Self::with_queue(http, tokens, identity, ReportQueue::memory())
    }

    pub fn with_queue(
        http: HttpClient,
        tokens: Arc<dyn TokenProvider>,
        identity: ClientIdentity,
        queue: ReportQueue,
    ) -> Self {
        Self {
            http,
            endpoint: EC_URL.to_string(),
            tokens,
            identity,
            queue,
            backoff_until_ms: AtomicI64::new(0),
        }
    }

    pub fn with_endpoint(mut self, endpoint: impl Into<String>) -> Self {
        self.endpoint = endpoint.into();
        self
    }

    pub fn set_identity(&mut self, identity: ClientIdentity) {
        self.identity = identity;
    }

    pub async fn queue_size(&self) -> usize {
        self.queue.len()
    }

    pub async fn clear(&self) {
        self.queue.clear();
        self.backoff_until_ms.store(0, Ordering::Relaxed);
    }

    /// Build and attempt to send one event. Transient failures queue it.
    pub async fn submit(&self, ev: &SessionEvent) -> Result<SubmitOutcome, TidalError> {
        let token = self.tokens.access_token().ok_or_else(TidalError::not_authenticated)?;
        let claims = parse_claims(&token);
        let body = build_body(ev, &claims, &self.identity);
        match self.post_bodies(&[body.clone()], &token).await {
            SendOutcome::Accepted => Ok(SubmitOutcome::Sent),
            SendOutcome::SenderFault => Ok(SubmitOutcome::Dropped),
            SendOutcome::Retryable | SendOutcome::AuthFailed => {
                self.queue.push(body);
                Ok(SubmitOutcome::Queued)
            }
        }
    }

    /// Drain the queue at the system clock (production entry point).
    pub async fn drain(&self) -> DrainOutcome {
        self.drain_at(now_ms()).await
    }

    /// Drain the queue as of `now_ms`. While the backoff window from a
    /// transient failure is open, does nothing (`skipped_backoff`).
    pub async fn drain_at(&self, now_ms: i64) -> DrainOutcome {
        let backoff_until = self.backoff_until_ms.load(Ordering::Relaxed);
        if now_ms < backoff_until {
            return DrainOutcome {
                skipped_backoff: true,
                ..DrainOutcome::default()
            };
        }
        let mut outcome = DrainOutcome::default();
        loop {
            let batch = self.queue.take_batch(MAX_BATCH);
            if batch.is_empty() {
                break;
            }
            let bodies: Vec<String> = batch.iter().map(|(b, _)| b.clone()).collect();
            let max_attempts = batch.iter().map(|(_, a)| *a).max().unwrap_or(0);
            let Some(token) = self.tokens.access_token() else {
                // No token: put everything back and stop.
                self.queue.requeue(batch);
                outcome.requeued += bodies.len();
                break;
            };
            match self.post_bodies(&bodies, &token).await {
                SendOutcome::Accepted => outcome.accepted += bodies.len(),
                SendOutcome::SenderFault => outcome.dropped += bodies.len(),
                SendOutcome::Retryable => {
                    self.queue.requeue(batch);
                    outcome.requeued += bodies.len();
                    let backoff = backoff_ms_for(max_attempts.saturating_add(1));
                    self.backoff_until_ms.store(now_ms + backoff, Ordering::Relaxed);
                    break;
                }
                SendOutcome::AuthFailed => {
                    self.queue.requeue(batch);
                    outcome.requeued += bodies.len();
                    break;
                }
            }
        }
        outcome
    }

    /// POST a batch of frozen bodies; headers are rebuilt from current creds.
    async fn post_bodies(&self, bodies: &[String], token: &str) -> SendOutcome {
        let now = now_ms();
        let client_id = self.tokens.client_id();
        let events: Vec<(String, String)> = bodies
            .iter()
            .map(|b| (b.clone(), build_headers(&client_id, token, now, &self.identity)))
            .collect();
        let form = event::sqs_form(&events);
        let resp = match self.http.post_form(&self.endpoint, &form, Some(token)).await {
            Ok(resp) => resp,
            // Any transport-level failure (network, timeout, rate gate) is
            // transient for reporting purposes.
            Err(_) => return SendOutcome::Retryable,
        };
        let status = resp.status().as_u16();
        let body = resp.text().await.unwrap_or_default();
        event::classify(status, &body)
    }
}

/// Exponential backoff for the Nth consecutive failure: 2^N ms-based seconds,
/// clamped to [1s, 1h].
fn backoff_ms_for(attempts: u32) -> i64 {
    let secs = 1i64 << attempts.min(10);
    (secs.clamp(1, 3600)) * 1000
}
