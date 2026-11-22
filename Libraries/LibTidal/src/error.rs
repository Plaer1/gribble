//! Error type shaped after the tidal-sdk `Common` module: a base error with an
//! `errorCode` (regexp `[0-9a-z]{1,5}`) and kind classes corresponding to
//! `IllegalConfigurationError`, `IllegalArgumentError`, `AuthorizationError`,
//! `TokenResponseError`, `NetworkError`, `RetryableError`, `UnexpectedError`.
//!
//! Messages must never contain token or secret values. Anything copied from a
//! response body goes through [`redact`] first.

use std::fmt;

#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum TidalErrorKind {
    /// Missing or invalid setup (e.g. empty BYO credentials). cf. IllegalConfigurationError.
    IllegalConfiguration,
    /// Caller passed something illegal. cf. IllegalArgumentError.
    IllegalArgument,
    /// Not logged in, or the user did not authenticate. cf. AuthorizationError.
    Authorization,
    /// The token endpoint rejected the request. cf. TokenResponseError.
    TokenResponse,
    /// Transport failure. cf. NetworkError.
    Network,
    /// May succeed on retry (5xx, timeout). cf. RetryableError.
    Retryable,
    /// Catch-all. cf. UnexpectedError.
    Unexpected,
    /// Non-2xx on a regular API call (non-429); status is in the message.
    Api,
    /// The rate gate is closed or the server sent 429.
    RateLimited,
    /// Response body did not match the expected shape.
    Parse,
}

impl TidalErrorKind {
    pub fn name(self) -> &'static str {
        match self {
            TidalErrorKind::IllegalConfiguration => "IllegalConfiguration",
            TidalErrorKind::IllegalArgument => "IllegalArgument",
            TidalErrorKind::Authorization => "Authorization",
            TidalErrorKind::TokenResponse => "TokenResponse",
            TidalErrorKind::Network => "Network",
            TidalErrorKind::Retryable => "Retryable",
            TidalErrorKind::Unexpected => "Unexpected",
            TidalErrorKind::Api => "Api",
            TidalErrorKind::RateLimited => "RateLimited",
            TidalErrorKind::Parse => "Parse",
        }
    }
}

#[derive(Debug, Clone)]
pub struct TidalError {
    kind: TidalErrorKind,
    code: String,
    message: String,
    /// The `error` field from an OAuth backend response, when one was present
    /// (e.g. `authorization_pending`). Kept separate from `code` because backend
    /// values do not match the `[0-9a-z]{1,5}` SDK errorCode regexp.
    backend_code: Option<String>,
}

impl TidalError {
    pub fn new(kind: TidalErrorKind, code: &str, message: impl Into<String>) -> Self {
        debug_assert!(
            !code.is_empty() && code.len() <= 5 && code.bytes().all(|b| b.is_ascii_lowercase() || b.is_ascii_digit()),
            "errorCode {code:?} must match [0-9a-z]{{1,5}}",
        );
        Self {
            kind,
            code: code.to_string(),
            message: message.into(),
            backend_code: None,
        }
    }

    pub fn with_backend_code(mut self, backend_code: impl Into<String>) -> Self {
        self.backend_code = Some(backend_code.into());
        self
    }

    pub fn kind(&self) -> TidalErrorKind {
        self.kind
    }

    pub fn code(&self) -> &str {
        &self.code
    }

    pub fn message(&self) -> &str {
        &self.message
    }

    pub fn backend_code(&self) -> Option<&str> {
        self.backend_code.as_deref()
    }

    // --- constructors with stable codes -----------------------------------

    pub fn config(message: impl Into<String>) -> Self {
        Self::new(TidalErrorKind::IllegalConfiguration, "cfg", message)
    }

    pub fn argument(message: impl Into<String>) -> Self {
        Self::new(TidalErrorKind::IllegalArgument, "arg", message)
    }

    pub fn not_authenticated() -> Self {
        Self::new(
            TidalErrorKind::Authorization,
            "nauth",
            "not authenticated: no access token",
        )
    }

    pub fn authorization(message: impl Into<String>) -> Self {
        Self::new(TidalErrorKind::Authorization, "auth", message)
    }

    pub fn token_response(status: u16) -> Self {
        Self::new(
            TidalErrorKind::TokenResponse,
            "tok",
            format!("token endpoint returned HTTP {status}"),
        )
    }

    pub fn network(message: impl Into<String>) -> Self {
        Self::new(TidalErrorKind::Network, "net", message)
    }

    pub fn retryable(message: impl Into<String>) -> Self {
        Self::new(TidalErrorKind::Retryable, "retry", message)
    }

    pub fn api(status: u16) -> Self {
        Self::new(TidalErrorKind::Api, "api", format!("API returned HTTP {status}"))
    }

    pub fn rate_limited(retry_after_secs: u64) -> Self {
        Self::new(
            TidalErrorKind::RateLimited,
            "rate",
            format!("rate limited; retry in {retry_after_secs}s"),
        )
    }

    pub fn parse(message: impl Into<String>) -> Self {
        Self::new(TidalErrorKind::Parse, "parse", message)
    }

    pub fn unexpected(message: impl Into<String>) -> Self {
        Self::new(TidalErrorKind::Unexpected, "unexp", message)
    }
}

impl fmt::Display for TidalError {
    fn fmt(&self, f: &mut fmt::Formatter<'_>) -> fmt::Result {
        write!(f, "{} [{}] {}", self.kind.name(), self.code, self.message)?;
        if let Some(backend) = &self.backend_code {
            write!(f, " (backend error: {backend})")?;
        }
        Ok(())
    }
}

impl std::error::Error for TidalError {}

/// Replace token/secret values in free text with `<redacted>`.
///
/// Covers JSON (`"access_token":"..."`), form bodies (`access_token=...`),
/// `Authorization: Bearer ...`, and bare `key value` prose ("bad token abc").
/// Applied to anything derived from a response body, URL, or transport error
/// before it enters a [`TidalError`] message or a log line.
pub fn redact(input: &str) -> String {
    const KEYS: [&str; 8] = [
        "access_token",
        "refresh_token",
        "client_secret",
        "id_token",
        "device_code",
        "code_verifier",
        "authorization",
        "token",
    ];
    let mut out = mask_after_keyword(input, "bearer");
    for key in KEYS {
        out = mask_after_keyword(&out, key);
    }
    out
}

/// Mask the value run following each case-insensitive occurrence of `key`.
///
/// Recognizes `key=value`, `"key": "value"`, `key: value` and bare `key value`
/// prose. The value ends at a quote or whitespace/punctuation boundary.
fn mask_after_keyword(text: &str, key: &str) -> String {
    let lower = text.to_ascii_lowercase();
    let key_lower = key.to_ascii_lowercase();
    let mut out = String::with_capacity(text.len());
    let bytes = text.as_bytes();
    let mut i = 0usize;
    while i < text.len() {
        let Some(found) = lower[i..].find(&key_lower) else {
            break;
        };
        let at = i + found;
        let before_ok = at == 0 || {
            let b = bytes[at - 1];
            !b.is_ascii_alphanumeric() && b != b'_'
        };
        let after = at + key.len();
        let after_ok = after >= bytes.len() || {
            let b = bytes[after];
            !b.is_ascii_alphanumeric() && b != b'_'
        };
        if !before_ok || !after_ok {
            out.push_str(&text[i..after.min(text.len())]);
            i = after.min(text.len());
            continue;
        }
        out.push_str(&text[i..after]);
        let mut k = after;
        let skip_ws = |k: &mut usize| {
            while *k < bytes.len() && (bytes[*k] == b' ' || bytes[*k] == b'\t') {
                *k += 1;
            }
        };
        skip_ws(&mut k);
        // Closing quote of a JSON key.
        if k < bytes.len() && bytes[k] == b'"' {
            k += 1;
            skip_ws(&mut k);
        }
        // `=` / `:` separator.
        if k < bytes.len() && (bytes[k] == b'=' || bytes[k] == b':') {
            k += 1;
            skip_ws(&mut k);
        }
        if k == after {
            // Nothing that looks like a separator followed the keyword.
            i = after;
            continue;
        }
        let quote = if k < bytes.len() && (bytes[k] == b'"' || bytes[k] == b'\'') {
            let q = bytes[k];
            k += 1;
            Some(q)
        } else {
            None
        };
        let val_start = k;
        let val_end = match quote {
            Some(q) => text[val_start..]
                .find(|c: char| c as u8 == q)
                .map(|p| val_start + p)
                .unwrap_or(text.len()),
            None => text[val_start..]
                .find(|c: char| c.is_whitespace() || matches!(c, '"' | '\'' | '&' | ',' | ';' | '}' | ']'))
                .map(|p| val_start + p)
                .unwrap_or(text.len()),
        };
        out.push_str(&text[after..val_start]);
        if val_end > val_start {
            out.push_str("<redacted>");
        }
        i = val_end.max(val_start);
    }
    out.push_str(&text[i..]);
    out
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn codes_match_sdk_regexp() {
        for e in [
            TidalError::config("x"),
            TidalError::argument("x"),
            TidalError::not_authenticated(),
            TidalError::authorization("x"),
            TidalError::token_response(400),
            TidalError::network("x"),
            TidalError::retryable("x"),
            TidalError::api(500),
            TidalError::rate_limited(5),
            TidalError::parse("x"),
            TidalError::unexpected("x"),
        ] {
            assert!(!e.code().is_empty() && e.code().len() <= 5, "{}", e.code());
            assert!(
                e.code().bytes().all(|b| b.is_ascii_lowercase() || b.is_ascii_digit()),
                "{}",
                e.code()
            );
        }
    }

    #[test]
    fn redacts_tokens_in_json_and_form() {
        let json = r#"{"access_token":"at-123","refresh_token":"rt-456","expires_in":1}"#;
        let red = redact(json);
        assert!(!red.contains("at-123"), "{red}");
        assert!(!red.contains("rt-456"), "{red}");
        let form = "client_id=abc&client_secret=shh-1&grant_type=refresh_token";
        let red = redact(form);
        assert!(!red.contains("shh-1"), "{red}");
        assert!(red.contains("abc"), "{red}");
    }

    #[test]
    fn redacts_bearer_headers() {
        let red = redact("Authorization: Bearer my-secret-token");
        assert!(!red.contains("my-secret-token"), "{red}");
    }

    #[test]
    fn display_carries_no_secrets() {
        let e = TidalError::parse(format!("bad body: {}", redact(r#"{"access_token":"s3cret"}"#)));
        assert!(!e.to_string().contains("s3cret"), "{e}");
    }
}
