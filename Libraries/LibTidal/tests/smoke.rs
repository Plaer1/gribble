//! Smoke test for the crate scaffold. Real slice tests live in
//! `auth_tests.rs`, `streams_tests.rs`, `reporting_tests.rs`.

use tidal::rate_gate::RateGate;

#[test]
fn crate_loads_and_rate_gate_works() {
    let gate = RateGate::new();
    assert_eq!(gate.cooling_down_at(100), None);
    gate.trip_at(100, 5);
    assert_eq!(gate.cooling_down_at(102), Some(3));
}

#[test]
fn quality_strings_match_sone() {
    use tidal::streams::Quality;
    assert_eq!(Quality::High.as_str(), "HIGH");
    assert_eq!(Quality::Lossless.as_str(), "LOSSLESS");
    assert_eq!(Quality::HiRes.as_str(), "HI_RES");
    assert_eq!(Quality::HiResLossless.as_str(), "HI_RES_LOSSLESS");
}
