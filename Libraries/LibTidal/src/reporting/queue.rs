//! Bounded, disk-persisted outbox for play-report events that failed to send
//! (offline / transient errors). Stores only the frozen MessageBody — the
//! Headers attribute carries the access token and is rebuilt at send time, so
//! the queue holds no secret material.
//!
//! Persistence is plain JSON with atomic replace. SONE encrypts its queue with
//! the app keystore; this crate leaves encryption at rest to the host (see
//! [`crate::reporting`] module docs).

use std::path::PathBuf;
use std::sync::Mutex;

use serde::{Deserialize, Serialize};

use crate::now_secs;

pub const MAX_ENTRIES: usize = 500;
pub const MAX_ATTEMPTS: u32 = 10;
pub const MAX_AGE_SECS: i64 = 14 * 86400;

#[derive(Serialize, Deserialize, Clone, Debug)]
struct QueueEntry {
    body: String,
    attempts: u32,
    queued_at: i64,
}

#[derive(Default)]
struct QueueInner {
    entries: Vec<QueueEntry>,
    path: Option<PathBuf>,
}

/// Send-once outbox with attempt tracking. `requeue` increments attempts;
/// entries past [`MAX_ATTEMPTS`] or [`MAX_AGE_SECS`] are dropped, and the
/// oldest entries fall off past [`MAX_ENTRIES`].
pub struct ReportQueue {
    inner: Mutex<QueueInner>,
}

impl ReportQueue {
    pub fn memory() -> Self {
        Self {
            inner: Mutex::new(QueueInner::default()),
        }
    }

    /// File-backed queue. Existing entries are loaded; corrupt files start
    /// empty rather than failing construction.
    pub fn file(path: impl Into<PathBuf>) -> Self {
        let path = path.into();
        let entries = match std::fs::read(&path) {
            Ok(data) => serde_json::from_slice::<Vec<QueueEntry>>(&data).unwrap_or_default(),
            Err(_) => Vec::new(),
        };
        Self {
            inner: Mutex::new(QueueInner {
                entries,
                path: Some(path),
            }),
        }
    }

    pub fn len(&self) -> usize {
        self.inner.lock().unwrap().entries.len()
    }

    pub fn is_empty(&self) -> bool {
        self.len() == 0
    }

    /// Append a freshly failed event body (attempts restart at 0).
    pub fn push(&self, body: String) {
        let mut inner = self.inner.lock().unwrap();
        inner.entries.push(QueueEntry {
            body,
            attempts: 0,
            queued_at: now_secs() as i64,
        });
        if inner.entries.len() > MAX_ENTRIES {
            let excess = inner.entries.len() - MAX_ENTRIES;
            inner.entries.drain(..excess);
        }
        Self::persist(&inner);
    }

    /// Remove and return up to `max` non-expired entries (body, attempts),
    /// dropping any that exceeded the age/attempt caps.
    pub fn take_batch(&self, max: usize) -> Vec<(String, u32)> {
        let mut inner = self.inner.lock().unwrap();
        let now = now_secs() as i64;
        inner
            .entries
            .retain(|e| e.attempts < MAX_ATTEMPTS && now - e.queued_at <= MAX_AGE_SECS);
        let take = max.min(inner.entries.len());
        let taken: Vec<_> = inner.entries.drain(..take).map(|e| (e.body, e.attempts)).collect();
        if !taken.is_empty() {
            Self::persist(&inner);
        }
        taken
    }

    /// Re-add failed entries with incremented attempt counts. Entries that
    /// just reached [`MAX_ATTEMPTS`] are dropped.
    pub fn requeue(&self, items: Vec<(String, u32)>) {
        if items.is_empty() {
            return;
        }
        let mut inner = self.inner.lock().unwrap();
        let now = now_secs() as i64;
        for (body, attempts) in items {
            if attempts + 1 >= MAX_ATTEMPTS {
                continue;
            }
            inner.entries.push(QueueEntry {
                body,
                attempts: attempts + 1,
                queued_at: now,
            });
        }
        if inner.entries.len() > MAX_ENTRIES {
            let excess = inner.entries.len() - MAX_ENTRIES;
            inner.entries.drain(..excess);
        }
        Self::persist(&inner);
    }

    pub fn clear(&self) {
        let mut inner = self.inner.lock().unwrap();
        inner.entries.clear();
        Self::persist(&inner);
    }

    fn persist(inner: &QueueInner) {
        let Some(path) = &inner.path else {
            return;
        };
        let write = || -> std::io::Result<()> {
            let json = serde_json::to_vec(&inner.entries).expect("queue entries serialize");
            let tmp = path.with_extension("json.tmp");
            std::fs::write(&tmp, &json)?;
            std::fs::rename(&tmp, path)
        };
        if let Err(e) = write() {
            eprintln!("[tidal] failed to persist report queue: {e}");
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn take_and_requeue_track_attempts() {
        let q = ReportQueue::memory();
        q.push("b1".into());
        let taken = q.take_batch(10);
        assert_eq!(taken, vec![("b1".to_string(), 0)]);
        q.requeue(taken);
        assert_eq!(q.take_batch(10), vec![("b1".to_string(), 1)]);
    }

    #[test]
    fn attempts_cap_drops_entries() {
        let q = ReportQueue::memory();
        q.requeue(vec![("b".into(), MAX_ATTEMPTS - 1)]);
        // attempts+1 reaches the cap: entry must not come back.
        assert_eq!(q.len(), 0);
    }

    #[test]
    fn entry_count_is_bounded() {
        let q = ReportQueue::memory();
        for i in 0..(MAX_ENTRIES + 20) {
            q.push(format!("b{i}"));
        }
        assert_eq!(q.len(), MAX_ENTRIES);
        // Oldest fell off: first taken body is not b0.
        let (first, _) = &q.take_batch(1)[0];
        assert_ne!(first, "b0");
    }

    #[test]
    fn file_queue_persists() {
        let dir = std::env::temp_dir().join(format!("libtidal-q-{}", std::process::id()));
        std::fs::create_dir_all(&dir).unwrap();
        let path = dir.join("queue.json");
        {
            let q = ReportQueue::file(&path);
            q.push("persisted".into());
        }
        let q = ReportQueue::file(&path);
        assert_eq!(q.len(), 1);
        assert_eq!(q.take_batch(1)[0].0, "persisted");
    }
}
