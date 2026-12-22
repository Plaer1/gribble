/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

use std::collections::HashSet;

use ak::Span;
use liburl_rust::url::{BasicParseOptions, basic_parse};
use serde_json::{Map, Value};

const MAX_SETTINGS_BYTES: usize = 64 * 1024;
const WIDGET_KINDS: &[&str] = &[
    "favorites",
    "resources",
    "clock",
    "notes",
    "blocking",
    "stacks",
    "weather",
];
const EFFECT_PATTERNS: &[&str] = &[
    "none",
    "dots",
    "clanker-routefield",
    "clanker-kene-weave",
    "clanker-signal-weave",
    "clanker-lcars",
    "clanker-gem-drift",
    "clanker-emoji-drift",
    "clanker-matrix-rain",
    "clanker-emoji-rain",
    "clanker-sweep",
    "clanker-starfield",
    "clanker-blueprint",
    "synapse",
    "rain",
    "constellations",
    "perlin-flow",
    "petals",
    "sparkles",
    "embers",
];

fn nonempty_string(value: &Value, max_bytes: usize) -> Option<&str> {
    value.as_str().filter(|s| !s.is_empty() && s.len() <= max_bytes)
}

fn valid_favorites(favorites: &[Value]) -> Option<()> {
    if favorites.len() > 512 {
        return None;
    }
    let mut ids = HashSet::with_capacity(favorites.len());
    for item in favorites {
        let favorite = item.as_object()?;
        let id = nonempty_string(favorite.get("id")?, 64)?;
        nonempty_string(favorite.get("title")?, 256)?;
        let url = nonempty_string(favorite.get("url")?, 4096)?;
        let url = basic_parse(url, BasicParseOptions::new())?;
        let valid_url = match url.scheme() {
            "about" => true,
            "http" | "https" => url.serialized_host().is_some(),
            _ => false,
        };
        if favorite.len() != 3 || !ids.insert(id) || !valid_url {
            return None;
        }
    }
    Some(())
}

fn valid_widgets(widgets: &[Value]) -> Option<()> {
    if widgets.len() != WIDGET_KINDS.len() {
        return None;
    }
    let mut kinds = HashSet::with_capacity(WIDGET_KINDS.len());
    for item in widgets {
        let widget = item.as_object()?;
        let kind = widget.get("kind")?.as_str()?;
        widget.get("enabled")?.as_bool()?;
        let width = widget.get("width")?.as_f64()?;
        if widget.len() != 3 || !WIDGET_KINDS.contains(&kind) || !kinds.insert(kind) || (width != 1.0 && width != 2.0) {
            return None;
        }
    }
    Some(())
}

fn valid_weather(weather: &Map<String, Value>) -> Option<()> {
    if weather.len() != 2 || !matches!(weather.get("temperatureUnit")?.as_str()?, "celsius" | "fahrenheit") {
        return None;
    }
    let location = weather.get("location")?;
    if location.is_null() {
        return Some(());
    }
    let place = location.as_object()?;
    nonempty_string(place.get("name")?, 160)?;
    let latitude = place.get("latitude")?.as_f64()?;
    let longitude = place.get("longitude")?.as_f64()?;
    if !(-90.0..=90.0).contains(&latitude) || !(-180.0..=180.0).contains(&longitude) {
        return None;
    }
    for (key, value) in place {
        let max_bytes = match key.as_str() {
            "id" => 128,
            "admin1" | "country" | "countryCode" => 96,
            "name" | "latitude" | "longitude" => continue,
            _ => return None,
        };
        nonempty_string(value, max_bytes)?;
    }
    Some(())
}

fn valid_effects(effects: &Map<String, Value>) -> Option<()> {
    effects.get("enabled")?.as_bool()?;
    let pattern = effects.get("pattern")?.as_str()?;
    let color = effects.get("color")?.as_str()?;
    let intensity = effects.get("intensity")?.as_f64()?;
    let size = effects.get("size")?.as_f64()?;
    let valid_color = color.is_empty()
        || color
            .strip_prefix('#')
            .is_some_and(|digits| digits.len() == 6 && digits.bytes().all(|digit| digit.is_ascii_hexdigit()));
    (effects.len() == 5
        && EFFECT_PATTERNS.contains(&pattern)
        && valid_color
        && (0.0..=1.0).contains(&intensity)
        && (0.25..=3.0).contains(&size))
    .then_some(())
}

fn valid_dashboard(settings: &Value) -> Option<()> {
    let settings = settings.as_object()?;
    if settings.len() != 8
        || settings.get("version")?.as_f64()? != 3.0
        || settings.get("notes")?.as_str()?.len() > 16 * 1024
        || !matches!(settings.get("favoritesSource")?.as_str()?, "favorites" | "bookmarks")
    {
        return None;
    }
    let folder = settings.get("favoritesFolderId")?;
    if !folder.is_null() {
        nonempty_string(folder, 128)?;
    }
    valid_favorites(settings.get("favorites")?.as_array()?)?;
    valid_widgets(settings.get("widgets")?.as_array()?)?;
    valid_weather(settings.get("weather")?.as_object()?)?;
    valid_effects(settings.get("effects")?.as_object()?)
}

/// # Safety
/// The serialized settings span must remain valid for the call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn dashboard_settings_valid(serialized: Span<'_, u8>) -> bool {
    crate::rust_panic::abort_on_panic(|| {
        let bytes = serialized.as_slice();
        bytes.len() <= MAX_SETTINGS_BYTES
            && serde_json::from_slice(bytes).is_ok_and(|value| valid_dashboard(&value).is_some())
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    #[test]
    fn validates_persisted_dashboard_shape_and_values() {
        let widgets: Vec<_> = WIDGET_KINDS
            .iter()
            .map(|kind| json!({ "kind": kind, "enabled": true, "width": 1.0 }))
            .collect();
        let mut dashboard = json!({
            "version": 3,
            "notes": "",
            "favoritesFolderId": null,
            "favoritesSource": "favorites",
            "favorites": [{ "id": "first", "title": "Settings", "url": "about:settings" }],
            "widgets": widgets,
            "weather": { "temperatureUnit": "fahrenheit", "location": {
                "name": "Cleveland", "latitude": 41.5, "longitude": -81.7, "countryCode": "US"
            }},
            "effects": { "enabled": true, "pattern": "clanker-emoji-drift",
                         "color": "#Abcf09", "intensity": 0.65, "size": 1 }
        });
        assert!(valid_dashboard(&dashboard).is_some());
        let mut invalid = dashboard.clone();
        invalid["widgets"][1]["kind"] = json!("favorites");
        assert!(valid_dashboard(&invalid).is_none());
        dashboard["favorites"][0]["url"] = json!("javascript:alert(1)");
        assert!(valid_dashboard(&dashboard).is_none());
    }
}
