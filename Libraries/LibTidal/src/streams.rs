//! Stream resolution: `GET /tracks/{id}/playbackinfopostpaywall` → a playable
//! stream, either a direct BTS URL or a DASH (MPD) manifest, carrying loudness
//! and format metadata through the DTO (SONE's `tidal_api.rs::get_stream_url`).
//!
//! No EME/Widevine anywhere in this path. `manifestMimeType` selects the
//! parser: `vnd.tidal.bts` → JSON manifest; `dash+xml` → raw MPD text.

use std::sync::Arc;

use base64::Engine;
use serde::Deserialize;

use crate::auth::TokenProvider;
use crate::error::TidalError;
use crate::http::HttpClient;

/// Production API base for v1 endpoints.
pub const DEFAULT_API_BASE_URL: &str = "https://api.tidal.com/v1";

/// Stream quality strings accepted by `playbackinfopostpaywall` (SONE's set).
#[derive(Debug, Clone, Copy, PartialEq, Eq)]
pub enum Quality {
    High,
    Lossless,
    HiRes,
    HiResLossless,
}

impl Quality {
    pub fn as_str(self) -> &'static str {
        match self {
            Quality::High => "HIGH",
            Quality::Lossless => "LOSSLESS",
            Quality::HiRes => "HI_RES",
            Quality::HiResLossless => "HI_RES_LOSSLESS",
        }
    }
}

/// Loudness metadata from the playbackinfo response.
#[derive(Debug, Clone, Default, PartialEq)]
pub struct Loudness {
    pub album_replay_gain: Option<f64>,
    pub album_peak_amplitude: Option<f64>,
    pub track_replay_gain: Option<f64>,
    pub track_peak_amplitude: Option<f64>,
}

/// Format metadata shared by both manifest kinds.
#[derive(Debug, Clone, Default, PartialEq)]
pub struct StreamMeta {
    pub audio_quality: Option<String>,
    pub bit_depth: Option<u32>,
    pub sample_rate: Option<u32>,
    pub loudness: Loudness,
}

/// Direct HTTP stream (`vnd.tidal.bts` JSON manifest).
#[derive(Debug, Clone, PartialEq)]
pub struct BtsStream {
    /// First URL from the manifest.
    pub url: String,
    pub codec: Option<String>,
    pub mime_type: Option<String>,
    pub encryption_type: Option<String>,
    pub meta: StreamMeta,
}

/// DASH stream: raw MPD text handed to the player, codec sniffed from
/// `codecs="..."`.
#[derive(Debug, Clone, PartialEq)]
pub struct DashStream {
    pub manifest: String,
    pub codec: Option<String>,
    pub meta: StreamMeta,
}

#[derive(Debug, Clone, PartialEq)]
pub enum ResolvedStream {
    Bts(BtsStream),
    Dash(DashStream),
}

/// Resolves track ids to playable streams. Tokens come from a
/// [`TokenProvider`] so tests can stub them and auth can own renewal.
pub struct StreamClient {
    http: HttpClient,
    api_base_url: String,
    tokens: Arc<dyn TokenProvider>,
}

impl StreamClient {
    pub fn new(http: HttpClient, tokens: Arc<dyn TokenProvider>) -> Self {
        Self {
            http,
            api_base_url: DEFAULT_API_BASE_URL.to_string(),
            tokens,
        }
    }

    pub fn with_api_base_url(mut self, url: impl Into<String>) -> Self {
        self.api_base_url = url.into();
        self
    }

    /// `GET /tracks/{id}/playbackinfopostpaywall` with `countryCode`,
    /// `audioquality`, `playbackmode=STREAM`, `assetpresentation=FULL`.
    pub async fn get_stream_url(
        &self,
        track_id: u64,
        quality: Quality,
        country_code: &str,
    ) -> Result<ResolvedStream, TidalError> {
        let token = self.tokens.access_token().ok_or_else(TidalError::not_authenticated)?;
        let url = format!(
            "{}/tracks/{}/playbackinfopostpaywall",
            self.api_base_url.trim_end_matches('/'),
            track_id
        );
        let query = [
            ("countryCode", country_code),
            ("audioquality", quality.as_str()),
            ("playbackmode", "STREAM"),
            ("assetpresentation", "FULL"),
        ];
        let resp = self.http.get(&url, &query, Some(&token)).await?;
        let status = resp.status().as_u16();
        let body = resp.text().await.unwrap_or_default();
        if !(200..300).contains(&status) {
            return Err(TidalError::api(status));
        }
        parse_playback_info(&body)
    }
}

/// The playbackinfo response fields this crate consumes (wire camelCase).
#[derive(Deserialize)]
#[serde(rename_all = "camelCase")]
struct PlaybackInfo {
    manifest_mime_type: String,
    manifest: String,
    #[serde(default)]
    audio_quality: Option<String>,
    #[serde(default)]
    bit_depth: Option<u32>,
    #[serde(default)]
    sample_rate: Option<u32>,
    #[serde(default)]
    album_replay_gain: Option<f64>,
    #[serde(default)]
    album_peak_amplitude: Option<f64>,
    #[serde(default)]
    track_replay_gain: Option<f64>,
    #[serde(default)]
    track_peak_amplitude: Option<f64>,
}

/// Parse a recorded playbackinfo body into a [`ResolvedStream`]. Pure — the
/// fixture tests exercise this directly as well as over HTTP.
pub fn parse_playback_info(body: &str) -> Result<ResolvedStream, TidalError> {
    let data: PlaybackInfo =
        serde_json::from_str(body).map_err(|e| TidalError::parse(format!("malformed playbackinfo response: {e}")))?;

    let manifest_bytes = base64::engine::general_purpose::STANDARD
        .decode(data.manifest.trim())
        .map_err(|_| TidalError::parse("manifest is not valid base64"))?;
    let manifest_str =
        String::from_utf8(manifest_bytes).map_err(|_| TidalError::parse("manifest is not valid UTF-8"))?;

    let meta = StreamMeta {
        audio_quality: data.audio_quality.clone(),
        bit_depth: data.bit_depth,
        sample_rate: data.sample_rate,
        loudness: Loudness {
            album_replay_gain: data.album_replay_gain,
            album_peak_amplitude: data.album_peak_amplitude,
            track_replay_gain: data.track_replay_gain,
            track_peak_amplitude: data.track_peak_amplitude,
        },
    };

    if data.manifest_mime_type.contains("vnd.tidal.bts") {
        parse_bts_manifest(&manifest_str, meta)
    } else if data.manifest_mime_type.contains("dash+xml") {
        Ok(ResolvedStream::Dash(DashStream {
            codec: sniff_dash_codec(&manifest_str),
            manifest: manifest_str,
            meta,
        }))
    } else {
        // JSON fallback: some manifests are plain `{"urls":[...]}` JSON.
        #[derive(Deserialize)]
        struct JsonManifest {
            urls: Option<Vec<String>>,
        }
        if let Ok(parsed) = serde_json::from_str::<JsonManifest>(&manifest_str) {
            let url = parsed
                .urls
                .and_then(|u| u.into_iter().next())
                .ok_or_else(|| TidalError::parse("empty URL list in JSON manifest"))?;
            return Ok(ResolvedStream::Bts(BtsStream {
                url,
                codec: None,
                mime_type: Some(data.manifest_mime_type.clone()),
                encryption_type: None,
                meta,
            }));
        }
        Err(TidalError::parse(format!(
            "unknown manifest format '{}'",
            data.manifest_mime_type
        )))
    }
}

#[derive(Deserialize)]
#[serde(rename_all = "camelCase")]
#[allow(dead_code)]
struct BtsManifest {
    urls: Vec<String>,
    codecs: Option<String>,
    mime_type: Option<String>,
    encryption_type: Option<String>,
}

fn parse_bts_manifest(manifest_str: &str, meta: StreamMeta) -> Result<ResolvedStream, TidalError> {
    let parsed: BtsManifest =
        serde_json::from_str(manifest_str).map_err(|_| TidalError::parse("malformed BTS manifest"))?;
    let codec = parsed
        .codecs
        .map(|c| c.to_uppercase().split('.').next().unwrap_or("").to_string());
    let url = parsed
        .urls
        .into_iter()
        .next()
        .ok_or_else(|| TidalError::parse("no URL in BTS manifest"))?;
    Ok(ResolvedStream::Bts(BtsStream {
        url,
        codec,
        mime_type: parsed.mime_type,
        encryption_type: parsed.encryption_type,
        meta,
    }))
}

/// Codec sniff from `codecs="..."` in the MPD (SONE's rule: `flac` is
/// normalized to `FLAC`, anything else uppercased raw).
fn sniff_dash_codec(manifest: &str) -> Option<String> {
    let start = manifest.find("codecs=\"")? + 8;
    let end = manifest[start..].find('"')? + start;
    let raw = &manifest[start..end];
    Some(if raw.contains("flac") {
        "FLAC".to_string()
    } else {
        raw.to_uppercase()
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    fn b64(s: &str) -> String {
        base64::engine::general_purpose::STANDARD.encode(s.as_bytes())
    }

    #[test]
    fn bts_codec_is_uppercased_before_first_dot() {
        let body = format!(
            r#"{{"manifestMimeType":"application/vnd.tidal.bts","manifest":"{}"}}"#,
            b64(
                r#"{"urls":["https://cdn.example/a.flac"],"codecs":"aac.lc","mimeType":"audio/mp4","encryptionType":"NONE"}"#
            )
        );
        let ResolvedStream::Bts(bts) = parse_playback_info(&body).unwrap() else {
            panic!("expected BTS");
        };
        assert_eq!(bts.codec.as_deref(), Some("AAC"));
    }

    #[test]
    fn dash_flac_codec_is_normalized() {
        assert_eq!(
            sniff_dash_codec(r#"<MPD><AdaptationSet codecs="flac"></AdaptationSet></MPD>"#),
            Some("FLAC".into())
        );
        assert_eq!(
            sniff_dash_codec(r#"<AdaptationSet codecs="mp4a.40.2">"#),
            Some("MP4A.40.2".into())
        );
        assert_eq!(sniff_dash_codec("<MPD>"), None);
    }
}
