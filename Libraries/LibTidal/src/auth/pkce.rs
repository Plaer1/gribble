//! PKCE (RFC 7636, S256) helpers.
//!
//! The authorize URL is the standard one from the tidal-sdk Auth contract:
//! `response_type`, `redirect_uri`, `client_id`, `scope`, `code_challenge_method`,
//! `code_challenge`. The redirect URI is whatever the host registered — this
//! crate never impersonates another client's login flow.

use base64::Engine;
use rand::RngCore;
use sha2::{Digest, Sha256};

use crate::error::TidalError;

/// Default TIDAL login service base (authorize endpoint host).
pub const DEFAULT_LOGIN_BASE_URL: &str = "https://login.tidal.com";

/// A generated PKCE challenge plus the values needed to complete the exchange.
#[derive(Debug, Clone)]
pub struct PkceChallenge {
    pub code_verifier: String,
    pub code_challenge: String,
    /// Random per-login key sent with the token exchange (TIDAL wire param
    /// `client_unique_key`).
    pub client_unique_key: String,
}

/// Derive the S256 challenge for a verifier: base64url-nopad(SHA256(verifier)).
pub fn challenge_for(code_verifier: &str) -> String {
    let mut hasher = Sha256::new();
    hasher.update(code_verifier.as_bytes());
    base64::engine::general_purpose::URL_SAFE_NO_PAD.encode(hasher.finalize())
}

/// Generate a fresh verifier/challenge pair and a client unique key.
pub fn generate() -> PkceChallenge {
    let mut rng = rand::rng();
    let mut verifier_bytes = [0u8; 32];
    rng.fill_bytes(&mut verifier_bytes);
    let code_verifier = base64::engine::general_purpose::URL_SAFE_NO_PAD.encode(verifier_bytes);

    let mut key_bytes = [0u8; 8];
    rng.fill_bytes(&mut key_bytes);
    let client_unique_key = key_bytes.iter().map(|b| format!("{b:02x}")).collect::<String>();

    let code_challenge = challenge_for(&code_verifier);
    PkceChallenge {
        code_verifier,
        code_challenge,
        client_unique_key,
    }
}

/// Percent-encode a query parameter value (unreserved characters kept).
pub fn percent_encode(value: &str) -> String {
    let mut out = String::with_capacity(value.len());
    for b in value.bytes() {
        match b {
            b'A'..=b'Z' | b'a'..=b'z' | b'0'..=b'9' | b'-' | b'.' | b'_' | b'~' => out.push(b as char),
            _ => out.push_str(&format!("%{b:02X}")),
        }
    }
    out
}

/// Optional login-service parameters (tidal-sdk `LoginConfig`).
#[derive(Debug, Clone, Default)]
pub struct LoginConfig {
    pub language: Option<String>,
    pub email: Option<String>,
    pub custom_parameters: Vec<(String, String)>,
}

/// Build the authorize URL per the tidal-sdk Auth contract.
pub fn build_authorize_url(
    login_base_url: &str,
    client_id: &str,
    redirect_uri: &str,
    scopes: &str,
    challenge: &PkceChallenge,
    login_config: &LoginConfig,
) -> Result<String, TidalError> {
    if client_id.is_empty() {
        return Err(TidalError::config("client ID is not set — call set_credentials first"));
    }
    if redirect_uri.is_empty() {
        return Err(TidalError::argument("redirect URI must not be empty"));
    }
    let mut url = format!(
        "{}/authorize?response_type=code&redirect_uri={}&client_id={}&scope={}&code_challenge_method=S256&code_challenge={}",
        login_base_url.trim_end_matches('/'),
        percent_encode(redirect_uri),
        percent_encode(client_id),
        percent_encode(scopes),
        percent_encode(&challenge.code_challenge),
    );
    if let Some(lang) = &login_config.language {
        url.push_str(&format!("&lang={}", percent_encode(lang)));
    }
    if let Some(email) = &login_config.email {
        url.push_str(&format!("&email={}", percent_encode(email)));
    }
    for (key, value) in &login_config.custom_parameters {
        url.push_str(&format!("&{}={}", percent_encode(key), percent_encode(value)));
    }
    Ok(url)
}

#[cfg(test)]
mod tests {
    use super::*;

    // RFC 7636 appendix B test vector.
    #[test]
    fn s256_matches_rfc_vector() {
        let verifier = "dBjftJeZ4CVP-mB92K27uhbUJU1p1r_wW1gFWFOEjXk";
        assert_eq!(challenge_for(verifier), "E9Melhoa2OwvFrEMTJguCHaoeK1t8URWbuGJSstw-cM");
    }

    #[test]
    fn generated_pair_is_consistent() {
        let c = generate();
        assert_eq!(challenge_for(&c.code_verifier), c.code_challenge);
        assert_eq!(c.code_verifier.len(), 43); // 32 bytes base64url-nopad
        assert_eq!(c.client_unique_key.len(), 16);
    }

    #[test]
    fn authorize_url_is_the_standard_shape() {
        let c = generate();
        let url = build_authorize_url(
            "https://login.tidal.com",
            "my-client-id",
            "http://127.0.0.1:8765/callback",
            "r_usr w_usr w_sub",
            &c,
            &LoginConfig::default(),
        )
        .unwrap();
        assert!(url.starts_with("https://login.tidal.com/authorize?response_type=code"));
        assert!(url.contains("client_id=my-client-id"));
        assert!(url.contains("code_challenge_method=S256"));
        assert!(url.contains(&format!("code_challenge={}", percent_encode(&c.code_challenge))));
        assert!(url.contains("redirect_uri=http%3A%2F%2F127.0.0.1%3A8765%2Fcallback"));
        // Gribble never impersonates the official Android client.
        assert!(!url.contains("appMode"), "{url}");
        assert!(!url.contains("tidal.com/android"), "{url}");
        assert!(!url.contains("restrict_signup"), "{url}");
    }

    #[test]
    fn empty_credentials_are_a_clean_error() {
        let c = generate();
        let err = build_authorize_url(
            "https://login.tidal.com",
            "",
            "http://127.0.0.1:8765/cb",
            "r_usr",
            &c,
            &LoginConfig::default(),
        )
        .unwrap_err();
        assert_eq!(err.kind(), crate::TidalErrorKind::IllegalConfiguration);
    }
}
