//! Play-session accounting: decides whether a finished play becomes a
//! `playback_session` event (SONE's `tidal_report/mod.rs::PlaySession`).
//!
//! TIDAL's own rule: a play over 30 seconds counts as a stream, regardless of
//! track length. Interruptions (pause/resume/seek) fold into elapsed time;
//! the session bounds live in start/end timestamps and asset positions.

use crate::now_ms;

use super::event::{SessionEvent, SourceType, resolve_source};

/// Actual stream attributes captured at resolve time, attached to the event.
#[derive(Debug, Clone)]
pub struct StreamMeta {
    pub actual_product_id: Option<u64>,
    pub quality: String,
    pub audio_mode: String,
    pub presentation: String,
}

impl Default for StreamMeta {
    fn default() -> Self {
        Self {
            actual_product_id: None,
            quality: "LOSSLESS".into(),
            audio_mode: "STEREO".into(),
            presentation: "FULL".into(),
        }
    }
}

/// Live accounting for the currently-playing track. Lifecycle:
/// [`SessionTracker::on_started`] → pause/resume/seek → [`SessionTracker::finish`]
/// (natural end) or [`SessionTracker::close`] (manual stop / displaced).
pub struct SessionTracker {
    session_id: String,
    requested_product_id: u64,
    duration_secs: u32,
    meta: StreamMeta,
    source: Option<(SourceType, String)>,
    started_at_ms: i64,
    accumulated_secs: f64,
    last_resumed_at: Option<std::time::Instant>,
    reported: bool,
}

impl SessionTracker {
    pub fn on_started(track_id: u64, duration_secs: u32, meta: StreamMeta, source: Option<(&str, &str)>) -> Self {
        Self {
            session_id: super::event::uuid_v4(),
            requested_product_id: track_id,
            duration_secs,
            meta,
            source: Some(resolve_source(source, track_id)),
            started_at_ms: now_ms(),
            accumulated_secs: 0.0,
            last_resumed_at: Some(std::time::Instant::now()),
            reported: false,
        }
    }

    pub fn elapsed(&self) -> f64 {
        self.accumulated_secs + self.last_resumed_at.map(|t| t.elapsed().as_secs_f64()).unwrap_or(0.0)
    }

    pub fn pause(&mut self) {
        if let Some(t) = self.last_resumed_at.take() {
            self.accumulated_secs += t.elapsed().as_secs_f64();
        }
    }

    pub fn resume(&mut self) {
        if self.last_resumed_at.is_none() {
            self.last_resumed_at = Some(std::time::Instant::now());
        }
    }

    pub fn on_seek(&mut self) {
        // Fold live time; restart the timer only if currently playing.
        if let Some(t) = self.last_resumed_at.take() {
            self.accumulated_secs += t.elapsed().as_secs_f64();
            self.last_resumed_at = Some(std::time::Instant::now());
        }
    }

    /// TIDAL's rule: a play over 30 seconds counts as a stream.
    pub fn meets_threshold(&self) -> bool {
        self.elapsed() >= 30.0
    }

    pub fn is_reported(&self) -> bool {
        self.reported
    }

    /// Natural end: full duration as end position, event marked reported so a
    /// stale EOS cannot double-send. Returns None under the threshold.
    pub fn finish(&mut self) -> Option<SessionEvent> {
        if self.reported || !self.meets_threshold() {
            return None;
        }
        self.reported = true;
        Some(self.to_event(true))
    }

    /// Manual close (stop / displaced by the next track). Returns None under
    /// the threshold or when already reported.
    pub fn close(&mut self) -> Option<SessionEvent> {
        if self.reported || !self.meets_threshold() {
            return None;
        }
        self.reported = true;
        Some(self.to_event(false))
    }

    fn to_event(&self, natural_end: bool) -> SessionEvent {
        let dur = self.duration_secs as f64;
        let end_pos = if natural_end { dur } else { self.elapsed().min(dur) };
        SessionEvent {
            session_id: self.session_id.clone(),
            requested_product_id: self.requested_product_id,
            actual_product_id: self
                .meta
                .actual_product_id
                .map(|i| i.to_string())
                .unwrap_or_else(|| self.requested_product_id.to_string()),
            quality: self.meta.quality.clone(),
            audio_mode: self.meta.audio_mode.clone(),
            presentation: self.meta.presentation.clone(),
            source: self.source.clone(),
            start_ts_ms: self.started_at_ms,
            end_ts_ms: now_ms(),
            end_asset_pos: end_pos,
        }
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn tracker_with_elapsed(duration_secs: u32, played_secs: f64) -> SessionTracker {
        let mut t = SessionTracker::on_started(1, duration_secs, StreamMeta::default(), None);
        // Fold the wanted elapsed into accumulated time with the timer stopped.
        t.pause();
        t.accumulated_secs = played_secs;
        t
    }

    #[test]
    fn threshold_is_flat_30_seconds() {
        assert!(tracker_with_elapsed(200, 30.0).meets_threshold());
        assert!(tracker_with_elapsed(200, 45.0).meets_threshold());
        assert!(tracker_with_elapsed(1000, 30.0).meets_threshold());
        assert!(!tracker_with_elapsed(200, 29.0).meets_threshold());
        assert!(!tracker_with_elapsed(25, 25.0).meets_threshold());
    }

    #[test]
    fn end_position_clamps_and_natural_end_is_full() {
        let mut t = tracker_with_elapsed(200, 500.0);
        let ev = t.close().unwrap();
        assert_eq!(ev.end_asset_pos, 200.0);

        let mut t = tracker_with_elapsed(200, 100.0);
        let ev = t.finish().unwrap();
        assert_eq!(ev.end_asset_pos, 200.0);
    }

    #[test]
    fn under_threshold_is_never_reported() {
        let mut t = tracker_with_elapsed(200, 10.0);
        assert!(t.finish().is_none());
        let mut t = tracker_with_elapsed(200, 10.0);
        assert!(t.close().is_none());
    }

    #[test]
    fn double_finish_sends_once() {
        let mut t = tracker_with_elapsed(200, 60.0);
        assert!(t.finish().is_some());
        assert!(t.finish().is_none());
        assert!(t.close().is_none());
    }

    #[test]
    fn pause_excludes_paused_time_from_elapsed() {
        let mut t = tracker_with_elapsed(200, 10.0);
        t.resume();
        t.pause();
        assert!((t.elapsed() - 10.0).abs() < 1.0, "elapsed drifted: {}", t.elapsed());
    }
}
