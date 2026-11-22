//! Streams slice integration tests: BTS and DASH fixtures, loudness
//! round-trip, malformed manifests, request shape. No live network calls.

mod common;

use std::sync::Arc;

use base64::Engine;
use common::{FixtureServer, RouteResponse};
use tidal::auth::TokenProvider;
use tidal::streams::{Quality, ResolvedStream, StreamClient, parse_playback_info};

struct StubTokens {
    token: Option<String>,
}

impl TokenProvider for StubTokens {
    fn access_token(&self) -> Option<String> {
        self.token.clone()
    }

    fn client_id(&self) -> String {
        "gribble-client".into()
    }
}

fn b64(s: &str) -> String {
    base64::engine::general_purpose::STANDARD.encode(s.as_bytes())
}

fn bts_playbackinfo() -> String {
    let manifest = b64(
        r#"{"urls":["https://cdn.example/track1.flac","https://cdn.example/track1-mirror.flac"],"codecs":"flac","mimeType":"audio/flac","encryptionType":"NONE"}"#,
    );
    format!(
        r#"{{"manifestMimeType":"application/vnd.tidal.bts","manifest":"{manifest}","audioQuality":"LOSSLESS","bitDepth":24,"sampleRate":44100,"albumReplayGain":-10.1,"albumPeakAmplitude":1.0,"trackReplayGain":-8.25,"trackPeakAmplitude":0.98}}"#
    )
}

fn dash_playbackinfo() -> String {
    let manifest = b64(
        r#"<?xml version="1.0"?><MPD><AdaptationSet><Representation codecs="flac" bandwidth="1411000"/></AdaptationSet></MPD>"#,
    );
    format!(
        r#"{{"manifestMimeType":"application/dash+xml","manifest":"{manifest}","audioQuality":"HI_RES_LOSSLESS","bitDepth":24,"sampleRate":96000,"albumReplayGain":-9.0,"albumPeakAmplitude":0.9,"trackReplayGain":-7.5,"trackPeakAmplitude":1.0}}"#
    )
}

fn client_for(server: &FixtureServer, token: Option<&str>) -> StreamClient {
    let http =
        tidal::http::HttpClient::new(std::time::Duration::from_secs(5), tidal::http::RetryPolicy::NO_DELAY).unwrap();
    StreamClient::new(
        http,
        Arc::new(StubTokens {
            token: token.map(String::from),
        }),
    )
    .with_api_base_url(server.base_url())
}

// --- acceptance: BTS and DASH fixtures resolve -------------------------------

#[tokio::test]
async fn bts_fixture_resolves_first_url_codec_and_loudness() {
    let server = FixtureServer::start();
    server.route(
        "GET",
        "/tracks/42/playbackinfopostpaywall",
        RouteResponse::json(200, &bts_playbackinfo()),
    );
    let client = client_for(&server, Some("tok-1"));

    let resolved = client.get_stream_url(42, Quality::Lossless, "US").await.unwrap();
    let ResolvedStream::Bts(bts) = resolved else {
        panic!("expected BTS, got {resolved:?}");
    };
    assert_eq!(bts.url, "https://cdn.example/track1.flac");
    assert_eq!(bts.codec.as_deref(), Some("FLAC"));
    assert_eq!(bts.mime_type.as_deref(), Some("audio/flac"));
    assert_eq!(bts.encryption_type.as_deref(), Some("NONE"));

    // Loudness + format metadata survive the round-trip.
    assert_eq!(bts.meta.audio_quality.as_deref(), Some("LOSSLESS"));
    assert_eq!(bts.meta.bit_depth, Some(24));
    assert_eq!(bts.meta.sample_rate, Some(44100));
    assert_eq!(bts.meta.loudness.album_replay_gain, Some(-10.1));
    assert_eq!(bts.meta.loudness.album_peak_amplitude, Some(1.0));
    assert_eq!(bts.meta.loudness.track_replay_gain, Some(-8.25));
    assert_eq!(bts.meta.loudness.track_peak_amplitude, Some(0.98));
}

#[tokio::test]
async fn dash_fixture_carries_manifest_and_sniffs_codec() {
    let server = FixtureServer::start();
    server.route(
        "GET",
        "/tracks/7/playbackinfopostpaywall",
        RouteResponse::json(200, &dash_playbackinfo()),
    );
    let client = client_for(&server, Some("tok-1"));

    let resolved = client.get_stream_url(7, Quality::HiResLossless, "DE").await.unwrap();
    let ResolvedStream::Dash(dash) = resolved else {
        panic!("expected DASH, got {resolved:?}");
    };
    assert_eq!(dash.codec.as_deref(), Some("FLAC"));
    assert!(dash.manifest.contains("<MPD>"), "raw MPD preserved");
    assert!(dash.manifest.contains("codecs=\"flac\""));
    assert_eq!(dash.meta.bit_depth, Some(24));
    assert_eq!(dash.meta.sample_rate, Some(96000));
    assert_eq!(dash.meta.loudness.track_replay_gain, Some(-7.5));
}

// --- acceptance: malformed manifest yields a typed error ---------------------

#[test]
fn malformed_manifests_yield_typed_errors() {
    // Not JSON at all.
    let body = format!(
        r#"{{"manifestMimeType":"application/vnd.tidal.bts","manifest":"{}"}}"#,
        b64("this is not json")
    );
    let err = parse_playback_info(&body).unwrap_err();
    assert_eq!(err.kind(), tidal::TidalErrorKind::Parse);
    assert!(err.message().contains("BTS"), "{err}");

    // Valid JSON, empty URL list.
    let body = format!(
        r#"{{"manifestMimeType":"application/vnd.tidal.bts","manifest":"{}"}}"#,
        b64(r#"{"urls":[],"codecs":"flac"}"#)
    );
    let err = parse_playback_info(&body).unwrap_err();
    assert_eq!(err.kind(), tidal::TidalErrorKind::Parse);

    // Manifest is not base64.
    let body = r#"{"manifestMimeType":"application/vnd.tidal.bts","manifest":"!!!not base64!!!"}"#;
    let err = parse_playback_info(body).unwrap_err();
    assert_eq!(err.kind(), tidal::TidalErrorKind::Parse);

    // Completely unknown manifest format.
    let body = format!(
        r#"{{"manifestMimeType":"application/x-mystery","manifest":"{}"}}"#,
        b64("mystery bytes")
    );
    let err = parse_playback_info(&body).unwrap_err();
    assert_eq!(err.kind(), tidal::TidalErrorKind::Parse);
    assert!(err.message().contains("application/x-mystery"), "{err}");
}

// --- request shape ----------------------------------------------------------

#[tokio::test]
async fn request_carries_quality_country_and_bearer() {
    let server = FixtureServer::start();
    server.route(
        "GET",
        "/tracks/42/playbackinfopostpaywall",
        RouteResponse::json(200, &bts_playbackinfo()),
    );
    let client = client_for(&server, Some("tok-1"));

    client.get_stream_url(42, Quality::HiRes, "US").await.unwrap();

    let requests = server.requests();
    let req = &requests[0];
    assert!(req.target.contains("countryCode=US"), "{}", req.target);
    assert!(req.target.contains("audioquality=HI_RES"), "{}", req.target);
    assert!(req.target.contains("playbackmode=STREAM"), "{}", req.target);
    assert!(req.target.contains("assetpresentation=FULL"), "{}", req.target);
    let auth = req
        .headers
        .iter()
        .find(|(name, _)| name.eq_ignore_ascii_case("authorization"))
        .map(|(_, v)| v.clone())
        .unwrap_or_default();
    assert_eq!(auth, "Bearer tok-1");
}

#[tokio::test]
async fn quality_strings_match_sone() {
    assert_eq!(Quality::High.as_str(), "HIGH");
    assert_eq!(Quality::Lossless.as_str(), "LOSSLESS");
    assert_eq!(Quality::HiRes.as_str(), "HI_RES");
    assert_eq!(Quality::HiResLossless.as_str(), "HI_RES_LOSSLESS");
}

// --- failure paths ----------------------------------------------------------

#[tokio::test]
async fn no_token_is_a_clean_typed_error() {
    let server = FixtureServer::start();
    let client = client_for(&server, None);
    let err = client.get_stream_url(1, Quality::High, "US").await.unwrap_err();
    assert_eq!(err.kind(), tidal::TidalErrorKind::Authorization);
    assert_eq!(server.requests().len(), 0, "no request without a token");
}

#[tokio::test]
async fn api_error_status_is_surfaced() {
    let server = FixtureServer::start();
    server.route(
        "GET",
        "/tracks/42/playbackinfopostpaywall",
        RouteResponse::json(404, "{}"),
    );
    let client = client_for(&server, Some("tok-1"));
    let err = client.get_stream_url(42, Quality::High, "US").await.unwrap_err();
    assert_eq!(err.kind(), tidal::TidalErrorKind::Api);
}
