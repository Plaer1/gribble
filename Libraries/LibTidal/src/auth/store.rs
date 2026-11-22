//! Session persistence: tokens plus the user-supplied BYO credentials, so a
//! restart resumes with zero re-login.
//!
//! The store holds secret material on the host's behalf. This crate never logs
//! stored values; [`StoredSession`]'s `Debug` is redacted.

use std::path::PathBuf;

use serde::{Deserialize, Serialize};

use crate::auth::AuthTokens;
use crate::error::TidalError;

/// What a [`TokenStore`] persists.
#[derive(Clone, Serialize, Deserialize)]
pub struct StoredSession {
    pub tokens: AuthTokens,
    pub obtained_at_ms: i64,
    pub client_id: String,
    pub client_secret: String,
}

impl std::fmt::Debug for StoredSession {
    fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
        f.debug_struct("StoredSession")
            .field("tokens", &"<redacted>")
            .field("obtained_at_ms", &self.obtained_at_ms)
            .field("client_id", &"<redacted>")
            .field("client_secret", &"<redacted>")
            .finish()
    }
}

/// Persistence boundary for sessions. File and host-specific backends
/// implement this; the crate ships [`MemoryTokenStore`] and [`FileTokenStore`].
pub trait TokenStore: Send + Sync {
    fn load(&self) -> Result<Option<StoredSession>, TidalError>;
    fn save(&self, session: &StoredSession) -> Result<(), TidalError>;
    fn clear(&self) -> Result<(), TidalError>;
}

/// In-memory store, useful for tests and hosts with their own persistence.
#[derive(Default)]
pub struct MemoryTokenStore {
    inner: std::sync::Mutex<Option<StoredSession>>,
}

impl TokenStore for MemoryTokenStore {
    fn load(&self) -> Result<Option<StoredSession>, TidalError> {
        Ok(self.inner.lock().unwrap().clone())
    }

    fn save(&self, session: &StoredSession) -> Result<(), TidalError> {
        *self.inner.lock().unwrap() = Some(session.clone());
        Ok(())
    }

    fn clear(&self) -> Result<(), TidalError> {
        *self.inner.lock().unwrap() = None;
        Ok(())
    }
}

/// JSON file store with atomic replace (tmp + rename). Hosts that need
/// encryption at rest can wrap the file or implement [`TokenStore`] themselves.
pub struct FileTokenStore {
    path: PathBuf,
}

impl FileTokenStore {
    pub fn new(path: impl Into<PathBuf>) -> Self {
        Self { path: path.into() }
    }
}

impl TokenStore for FileTokenStore {
    fn load(&self) -> Result<Option<StoredSession>, TidalError> {
        match std::fs::read(&self.path) {
            Ok(bytes) => serde_json::from_slice(&bytes)
                .map(Some)
                .map_err(|e| TidalError::parse(format!("corrupt session store: {e}"))),
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(None),
            Err(e) => Err(TidalError::unexpected(format!("cannot read session store: {e}"))),
        }
    }

    fn save(&self, session: &StoredSession) -> Result<(), TidalError> {
        let json = serde_json::to_vec_pretty(session)
            .map_err(|e| TidalError::unexpected(format!("cannot serialize session: {e}")))?;
        let tmp = self.path.with_extension("json.tmp");
        std::fs::write(&tmp, &json).map_err(|e| TidalError::unexpected(format!("cannot write session store: {e}")))?;
        std::fs::rename(&tmp, &self.path)
            .map_err(|e| TidalError::unexpected(format!("cannot replace session store: {e}")))?;
        Ok(())
    }

    fn clear(&self) -> Result<(), TidalError> {
        match std::fs::remove_file(&self.path) {
            Ok(()) => Ok(()),
            Err(e) if e.kind() == std::io::ErrorKind::NotFound => Ok(()),
            Err(e) => Err(TidalError::unexpected(format!("cannot clear session store: {e}"))),
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn sample() -> StoredSession {
        StoredSession {
            tokens: AuthTokens {
                access_token: "at-1".into(),
                refresh_token: "rt-1".into(),
                expires_in: 3600,
                token_type: "Bearer".into(),
                user_id: Some(7),
            },
            obtained_at_ms: 1_000,
            client_id: "cid".into(),
            client_secret: "s3cretValue".into(),
        }
    }

    #[test]
    fn memory_store_round_trips() {
        let store = MemoryTokenStore::default();
        assert!(store.load().unwrap().is_none());
        store.save(&sample()).unwrap();
        let loaded = store.load().unwrap().unwrap();
        assert_eq!(loaded.tokens.access_token, "at-1");
        assert_eq!(loaded.client_secret, "s3cretValue");
        store.clear().unwrap();
        assert!(store.load().unwrap().is_none());
    }

    #[test]
    fn file_store_round_trips() {
        let dir = std::env::temp_dir().join(format!("libtidal-store-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let path = dir.join("session.json");
        let store = FileTokenStore::new(&path);
        assert!(store.load().unwrap().is_none());
        store.save(&sample()).unwrap();
        let loaded = store.load().unwrap().unwrap();
        assert_eq!(loaded.tokens.refresh_token, "rt-1");
        assert_eq!(loaded.obtained_at_ms, 1_000);
        store.clear().unwrap();
        assert!(store.load().unwrap().is_none());
    }

    #[test]
    fn debug_output_is_redacted() {
        let s = sample();
        let out = format!("{s:?}");
        assert!(!out.contains("at-1"), "{out}");
        assert!(!out.contains("rt-1"), "{out}");
        assert!(!out.contains("s3cretValue"), "{out}");
    }
}
