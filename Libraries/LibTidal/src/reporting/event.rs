//! `playback_session` event construction, shaped like the official mobile
//! client's event payload (SONE's `tidal_report/event.rs`, live-verified).
//!
//! The key set of body and headers is fixed by TIDAL's SDK; the device-identity
//! values are parameterized via [`ClientIdentity`] so the host decides what it
//! announces as. Nothing in a sent event may name this crate or the host app.

use base64::Engine;
use rand::RngCore;
use serde_json::{Value, json};

/// TIDAL's event collector (SONE's constant; private, undocumented endpoint).
pub const EC_URL: &str = "https://ec.tidal.com/api/event-batch";
/// Max events per SQS SendMessageBatch.
pub const MAX_BATCH: usize = 10;

/// Identity values carried in the event headers/body. The default mirrors the
/// proven mobile-client shape (SONE's live-verified values); a desktop host
/// can supply its own without changing the key set.
#[derive(Debug, Clone, PartialEq, Eq)]
pub struct ClientIdentity {
    pub app_version: String,
    pub os_name: String,
    pub os_version: String,
    pub device_model: String,
    pub device_vendor: String,
    /// Body `client.deviceType` ("mobile" in the proven shape).
    pub device_type: String,
    /// Body `client.platform` ("android" in the proven shape).
    pub platform: String,
}

impl ClientIdentity {
    /// The mobile-client event shape SONE sends and TIDAL attributes.
    pub fn sdk_shape_default() -> Self {
        Self {
            app_version: "2.205.0".to_string(),
            os_name: "Android".to_string(),
            os_version: "35".to_string(),
            device_model: "Pixel 7".to_string(),
            device_vendor: "Google".to_string(),
            device_type: "mobile".to_string(),
            platform: "android".to_string(),
        }
    }
}

impl Default for ClientIdentity {
    fn default() -> Self {
        Self::sdk_shape_default()
    }
}

/// Context the play was started from — the primary Recently-Played
/// attribution. Values mirror the web player's `entityType.toUpperCase()`.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum SourceType {
    Album,
    Playlist,
    Artist,
    Mix,
    /// A track played outside any container (search, home, view-all).
    Item,
    /// The user's favorites (My Tracks / My Videos).
    MyItems,
}

impl SourceType {
    /// Map host source strings to the TIDAL enum. Unknown → None.
    pub fn from_host(s: &str) -> Option<Self> {
        match s.to_ascii_lowercase().as_str() {
            "album" => Some(SourceType::Album),
            "playlist" => Some(SourceType::Playlist),
            "artist" => Some(SourceType::Artist),
            "mix" => Some(SourceType::Mix),
            // Track radio carries a mix id.
            "radio" => Some(SourceType::Mix),
            // Artist "all tracks" carries an artist id.
            "artist-tracks" => Some(SourceType::Artist),
            // Recommendations under a playlist carry that playlist's id.
            "playlist-recs" => Some(SourceType::Playlist),
            "search" | "home-section" | "view-all" => Some(SourceType::Item),
            "favorites" => Some(SourceType::MyItems),
            _ => None,
        }
    }

    pub fn as_tidal(self) -> &'static str {
        match self {
            SourceType::Album => "ALBUM",
            SourceType::Playlist => "PLAYLIST",
            SourceType::Artist => "ARTIST",
            SourceType::Mix => "MIX",
            SourceType::Item => "ITEM",
            SourceType::MyItems => "MY_ITEMS",
        }
    }
}

/// Resolve the host's (source type, source id) for a track into what TIDAL
/// attributes. Containers keep their id. ITEM must carry the track's own id.
/// Favorites use the web player's fixed ids. A missing or unknown source is
/// ITEM + track id (the official player never sends a sourceless play).
pub fn resolve_source(host: Option<(&str, &str)>, track_id: u64) -> (SourceType, String) {
    let st = host
        .and_then(|(t, _)| SourceType::from_host(t))
        .unwrap_or(SourceType::Item);
    let host_id = host.map(|(_, id)| id).unwrap_or_default();
    let id = match st {
        SourceType::Item => track_id.to_string(),
        SourceType::MyItems if host_id == "favorites-videos" => "MY_VIDEOS".into(),
        SourceType::MyItems => "MY_TRACKS".into(),
        _ => host_id.to_string(),
    };
    (st, id)
}

/// JWT claims needed to attribute an event to the account.
#[derive(Debug, Default, Clone, PartialEq)]
pub struct Claims {
    pub uid: Option<u64>,
    pub cid: Option<u64>,
    pub sid: Option<String>,
    pub country: Option<String>,
}

/// Decode the middle JWT segment (base64url). No signature verification.
pub fn parse_claims(access_token: &str) -> Claims {
    let Some(seg) = access_token.split('.').nth(1) else {
        return Claims::default();
    };
    let decoded = base64::engine::general_purpose::URL_SAFE_NO_PAD
        .decode(seg)
        .or_else(|_| base64::engine::general_purpose::URL_SAFE.decode(seg));
    let Ok(bytes) = decoded else {
        return Claims::default();
    };
    let Ok(v) = serde_json::from_slice::<Value>(&bytes) else {
        return Claims::default();
    };
    let as_u64 = |k: &str| match v.get(k) {
        Some(Value::Number(n)) => n.as_u64(),
        Some(Value::String(s)) => s.parse().ok(),
        _ => None,
    };
    let as_str = |k: &str| v.get(k).and_then(|x| x.as_str()).map(String::from);
    Claims {
        uid: as_u64("uid"),
        cid: as_u64("cid"),
        sid: as_str("sid"),
        country: as_str("country").or_else(|| as_str("ctry")),
    }
}

/// The facts needed to build one `playback_session` event.
#[derive(Debug, Clone)]
pub struct SessionEvent {
    pub session_id: String,
    pub requested_product_id: u64,
    pub actual_product_id: String,
    pub quality: String,
    pub audio_mode: String,
    pub presentation: String,
    pub source: Option<(SourceType, String)>,
    pub start_ts_ms: i64,
    pub end_ts_ms: i64,
    pub end_asset_pos: f64,
}

/// Random UUID v4 (no uuid crate needed).
pub(crate) fn uuid_v4() -> String {
    let mut bytes = [0u8; 16];
    rand::rng().fill_bytes(&mut bytes);
    bytes[6] = (bytes[6] & 0x0f) | 0x40;
    bytes[8] = (bytes[8] & 0x3f) | 0x80;
    let hex = |b: &[u8]| b.iter().map(|x| format!("{x:02x}")).collect::<String>();
    format!(
        "{}-{}-{}-{}-{}",
        hex(&bytes[0..4]),
        hex(&bytes[4..6]),
        hex(&bytes[6..8]),
        hex(&bytes[8..10]),
        hex(&bytes[10..16])
    )
}

/// Build the MessageBody JSON (mobile shape) for one event.
pub fn build_body(ev: &SessionEvent, claims: &Claims, identity: &ClientIdentity) -> String {
    let mut payload = json!({
        "playbackSessionId": ev.session_id,
        "isPostPaywall": true,
        "productType": "TRACK",
        "requestedProductId": ev.requested_product_id.to_string(),
        "actualProductId": ev.actual_product_id,
        "actualAssetPresentation": ev.presentation,
        "actualAudioMode": ev.audio_mode,
        "actualQuality": ev.quality,
        "startTimestamp": ev.start_ts_ms,
        "endTimestamp": ev.end_ts_ms,
        "startAssetPosition": 0.0,
        "endAssetPosition": ev.end_asset_pos,
        // Interruptions only (pause/resume/seek). A straight play sends [];
        // session bounds live in start/endTimestamp and start/endAssetPosition.
        "actions": [],
    });

    // A sourceless play sends no source keys at all.
    if let Some((source_type, source_id)) = &ev.source {
        payload["sourceType"] = json!(source_type.as_tidal());
        payload["sourceId"] = json!(source_id);
    }

    let body = json!({
        "group": "play_log",
        "version": 2,
        "ts": ev.end_ts_ms,
        "uuid": uuid_v4(),
        // client.token is the `cid` claim as a string (per TIDAL's SDK).
        "user": {
            "id": claims.uid,
            "clientId": claims.cid,
            "sessionId": claims.sid,
        },
        "client": {
            "token": claims.cid.map(|c| c.to_string()).unwrap_or_default(),
            "deviceType": identity.device_type,
            "version": identity.app_version,
            "platform": identity.platform,
        },
        "payload": payload,
    });
    body.to_string()
}

/// The per-event `Headers` MessageAttribute (JSON string). Key set mirrors
/// TIDAL's `HeadersUtils.kt` — exactly nine keys, no `app-name`.
pub fn build_headers(oauth_client_id: &str, access_token: &str, now_ms: i64, identity: &ClientIdentity) -> String {
    json!({
        "client-id": oauth_client_id,
        "app-version": identity.app_version,
        "os-name": identity.os_name,
        "os-version": identity.os_version,
        "device-model": identity.device_model,
        "device-vendor": identity.device_vendor,
        "consent-category": "NECESSARY",
        "requested-sent-timestamp": now_ms.to_string(),
        "authorization": access_token,
    })
    .to_string()
}

/// Encode events as an SQS `SendMessageBatch` form body. `events` is a slice of
/// (body_json, headers_json); at most [`MAX_BATCH`] per call.
pub fn sqs_form(events: &[(String, String)]) -> Vec<(String, String)> {
    let mut form = Vec::with_capacity(events.len() * 8);
    for (i, (body, headers)) in events.iter().enumerate() {
        let n = i + 1;
        let p = |suffix: &str| format!("SendMessageBatchRequestEntry.{n}.{suffix}");
        form.push((p("Id"), uuid_v4()));
        form.push((p("MessageBody"), body.clone()));
        form.push((p("MessageAttribute.1.Name"), "Name".into()));
        form.push((p("MessageAttribute.1.Value.StringValue"), "playback_session".into()));
        form.push((p("MessageAttribute.1.Value.DataType"), "String".into()));
        form.push((p("MessageAttribute.2.Name"), "Headers".into()));
        form.push((p("MessageAttribute.2.Value.StringValue"), headers.clone()));
        form.push((p("MessageAttribute.2.Value.DataType"), "String".into()));
    }
    form
}

/// Outcome of a batch POST, from the HTTP status and SQS XML body.
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum SendOutcome {
    /// All events accepted.
    Accepted,
    /// Auth rejected — caller should refresh + retry, else queue.
    AuthFailed,
    /// Transient (5xx/network) — requeue for a later drain.
    Retryable,
    /// Malformed events (SenderFault) — drop permanently, never requeue.
    SenderFault,
}

pub fn classify(status: u16, body: &str) -> SendOutcome {
    if status == 401 || status == 403 {
        return SendOutcome::AuthFailed;
    }
    if (500..600).contains(&status) {
        return SendOutcome::Retryable;
    }
    if !(200..300).contains(&status) {
        // Other 4xx — treat as permanent to avoid retry storms.
        return SendOutcome::SenderFault;
    }
    if body.contains("<BatchResultErrorEntry") {
        SendOutcome::SenderFault
    } else {
        SendOutcome::Accepted
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn uuid_is_v4_shaped() {
        let u = uuid_v4();
        let parts: Vec<&str> = u.split('-').collect();
        assert_eq!(parts.len(), 5);
        assert_eq!(parts[2].chars().next(), Some('4'));
    }

    #[test]
    fn resolve_source_rules() {
        assert_eq!(
            resolve_source(Some(("album", "1765476")), 42),
            (SourceType::Album, "1765476".into())
        );
        assert_eq!(
            resolve_source(Some(("search", "tv off")), 401317294),
            (SourceType::Item, "401317294".into())
        );
        assert_eq!(
            resolve_source(Some(("favorites", "favorites")), 7),
            (SourceType::MyItems, "MY_TRACKS".into())
        );
        assert_eq!(
            resolve_source(Some(("favorites", "favorites-videos")), 7),
            (SourceType::MyItems, "MY_VIDEOS".into())
        );
        assert_eq!(resolve_source(None, 293340860), (SourceType::Item, "293340860".into()));
        assert_eq!(
            resolve_source(Some(("radio", "mix-1")), 3),
            (SourceType::Mix, "mix-1".into())
        );
    }

    #[test]
    fn classify_outcomes() {
        let ok = "<SendMessageBatchResponse><SendMessageBatchResultEntry><Id>x</Id></SendMessageBatchResultEntry></SendMessageBatchResponse>";
        assert_eq!(classify(200, ok), SendOutcome::Accepted);
        assert_eq!(
            classify(
                200,
                "<BatchResultErrorEntry><SenderFault>true</SenderFault></BatchResultErrorEntry>"
            ),
            SendOutcome::SenderFault
        );
        assert_eq!(classify(401, ""), SendOutcome::AuthFailed);
        assert_eq!(classify(500, ""), SendOutcome::Retryable);
        assert_eq!(classify(400, ""), SendOutcome::SenderFault);
    }

    #[test]
    fn parse_claims_reads_uid_cid_sid_country() {
        let payload = base64::engine::general_purpose::URL_SAFE_NO_PAD
            .encode(r#"{"uid":173234555,"cid":8017,"sid":"abc","country":"DE"}"#);
        let token = format!("h.{payload}.s");
        assert_eq!(
            parse_claims(&token),
            Claims {
                uid: Some(173234555),
                cid: Some(8017),
                sid: Some("abc".into()),
                country: Some("DE".into()),
            }
        );
        // Garbage tokens degrade to empty claims.
        assert_eq!(parse_claims("garbage"), Claims::default());
    }
}
