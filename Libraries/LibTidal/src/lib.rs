//! TIDAL integration for Gribble.
//!
//! Three concerns, each its own module:
//! - [`auth`]: device-code and auth-code + PKCE (S256) login, persisted tokens,
//!   single-flight refresh.
//! - [`streams`]: `playbackinfopostpaywall` resolution into a direct BTS URL or
//!   a DASH manifest, with loudness metadata.
//! - [`reporting`]: playback session events, batched SQS-style, paced and
//!   queued with bounded retry.
//!
//! Rules that hold crate-wide:
//! - No embedded third-party client credentials. The OAuth client id (and
//!   optional secret) are supplied by the host via `set_credentials`.
//! - Token and secret values are never logged or placed in error text; see
//!   [`error::redact`].
//! - Every network call goes through the rate gate ([`rate_gate::RateGate`]).

pub mod auth;
pub mod error;
pub mod http;
pub mod rate_gate;
pub mod reporting;
pub mod streams;

pub use auth::{
    AuthClient, AuthTokens, DeviceAuthResponse, FileTokenStore, LoginConfig, MemoryTokenStore, PkceChallenge,
    PkceLogin, StoredSession, TokenProvider, TokenStore,
};
pub use error::{TidalError, TidalErrorKind};
pub use rate_gate::RateGate;

/// Seconds since the Unix epoch, from the system clock.
pub(crate) fn now_secs() -> u64 {
    std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|d| d.as_secs())
        .unwrap_or(0)
}

/// Milliseconds since the Unix epoch, from the system clock.
pub(crate) fn now_ms() -> i64 {
    std::time::SystemTime::now()
        .duration_since(std::time::UNIX_EPOCH)
        .map(|d| d.as_millis() as i64)
        .unwrap_or(0)
}
