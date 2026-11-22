//! The one place requests this crate makes are actually sent.
//!
//! Every network call goes through [`HttpClient::send`], which consults the
//! rate gate before sending and trips it from any 429. Never sleeps on the
//! gate — callers that want to wait must do so themselves.

use std::sync::Arc;
use std::time::Duration;

use crate::error::{TidalError, redact};
use crate::rate_gate::{RateGate, retry_after_or_default};

/// Retry policy for 5xx responses, per the tidal-sdk Auth contract (retry 5
/// times with exponential backoff 0.5s, 1s, 2s, ...).
#[derive(Debug, Clone, Copy)]
pub struct RetryPolicy {
    pub max_attempts: u32,
    pub base_delay_ms: u64,
}

impl RetryPolicy {
    /// Production policy: 5 attempts (1 try + 4 retries), 0.5s base delay.
    pub const STANDARD: Self = Self {
        max_attempts: 5,
        base_delay_ms: 500,
    };

    /// Test policy: same attempt count, no sleeping.
    pub const NO_DELAY: Self = Self {
        max_attempts: 5,
        base_delay_ms: 0,
    };
}

impl Default for RetryPolicy {
    fn default() -> Self {
        Self::STANDARD
    }
}

pub struct HttpClient {
    client: reqwest::Client,
    gate: Arc<RateGate>,
    timeout: Duration,
    retry: RetryPolicy,
}

impl HttpClient {
    pub fn new(timeout: Duration, retry: RetryPolicy) -> Result<Self, TidalError> {
        let client = reqwest::Client::builder()
            .timeout(timeout)
            .build()
            .map_err(|e| TidalError::network(format!("failed to build HTTP client: {}", redact(&e.to_string()))))?;
        Ok(Self {
            client,
            gate: Arc::new(RateGate::new()),
            timeout,
            retry,
        })
    }

    pub fn gate(&self) -> Arc<RateGate> {
        self.gate.clone()
    }

    /// Single egress point. Consults the cooldown before sending and records a
    /// new one from any 429.
    pub async fn send(&self, req: reqwest::RequestBuilder) -> Result<reqwest::Response, TidalError> {
        if let Some(secs) = self.gate.cooling_down() {
            return Err(TidalError::rate_limited(secs));
        }
        let resp = tokio::time::timeout(self.timeout, req.send())
            .await
            .map_err(|_| TidalError::network("request timed out"))?
            .map_err(|e| TidalError::network(format!("request failed: {}", redact(&e.to_string()))))?;
        if resp.status() == reqwest::StatusCode::TOO_MANY_REQUESTS {
            let secs = retry_after_or_default(resp.headers());
            self.gate.trip(secs);
            // Report the gate's own view, not the raw header: `trip` clamps to
            // MAX_COOLDOWN_SECS and a concurrent longer cooldown may already
            // be in force.
            let secs = self.gate.cooling_down().unwrap_or(secs);
            return Err(TidalError::rate_limited(secs));
        }
        Ok(resp)
    }

    /// POST a form body, retrying 5xx with exponential backoff per the
    /// configured policy. Non-5xx failures are returned to the caller as-is.
    /// 429s are not retried here — the gate handles pacing.
    pub async fn post_form_retried(&self, url: &str, form: &[(&str, &str)]) -> Result<reqwest::Response, TidalError> {
        let mut attempt = 0u32;
        loop {
            attempt += 1;
            let resp = self.send(self.client.post(url).form(form)).await?;
            if resp.status().is_server_error() && attempt < self.retry.max_attempts {
                let delay = self.retry.base_delay_ms.saturating_mul(1u64 << (attempt - 1).min(8));
                if delay > 0 {
                    tokio::time::sleep(Duration::from_millis(delay)).await;
                }
                continue;
            }
            return Ok(resp);
        }
    }

    /// GET with query pairs, no retry (callers decide).
    pub async fn get(
        &self,
        url: &str,
        query: &[(&str, &str)],
        bearer: Option<&str>,
    ) -> Result<reqwest::Response, TidalError> {
        let mut req = self.client.get(url).query(query);
        if let Some(token) = bearer {
            req = req.header(reqwest::header::AUTHORIZATION, format!("Bearer {token}"));
        }
        self.send(req).await
    }

    /// POST a form body with an Authorization header, no retry (callers decide).
    pub async fn post_form(
        &self,
        url: &str,
        form: &[(String, String)],
        bearer: Option<&str>,
    ) -> Result<reqwest::Response, TidalError> {
        let mut req = self.client.post(url).form(form);
        if let Some(token) = bearer {
            req = req.header(reqwest::header::AUTHORIZATION, format!("Bearer {token}"));
        }
        self.send(req).await
    }

    pub fn timeout(&self) -> Duration {
        self.timeout
    }
}
