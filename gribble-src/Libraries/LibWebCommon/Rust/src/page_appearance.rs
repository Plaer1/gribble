/*
 * Copyright (c) 2026-present, the Ladybird developers.
 * Copyright (c) 2026 Dark Reader Ltd. (ported generator portions)
 *
 * SPDX-License-Identifier: BSD-2-Clause AND MIT
 */

//! Bounded native policy for first-party website appearance. Data is provided by
//! the browser service; this module never performs I/O or network requests.

use std::collections::{BTreeMap, HashMap, VecDeque};
use std::sync::{Arc, Mutex, OnceLock};

use liburl_rust::url::{BasicParseOptions, ExcludeFragment, basic_parse};
use regex::{Regex, RegexBuilder};
use serde_json::{Map, Value, json};

const MAX_REQUEST: usize = 8 * 1024 * 1024;
const MAX_TOTAL_DATA: usize = 8 * 1024 * 1024;
const MAX_FILE: usize = 2 * 1024 * 1024;
const MAX_FIXES: usize = 100_000;
const MAX_CSS: usize = 128 * 1024;
const MAX_PATTERNS_PER_LIST: usize = 1024;
const DATA_FILES: [&str; 6] = [
    "dark-sites.config",
    "detector-hints.config",
    "dynamic-theme-fixes.config",
    "inversion-fixes.config",
    "static-themes.config",
    "color-schemes.drconf",
];

#[derive(Clone, Debug)]
struct SiteFix {
    patterns: Vec<String>,
    commands: BTreeMap<String, String>,
}

#[derive(Clone, Debug)]
struct CompiledData {
    id: String,
    source_files: HashMap<String, String>,
    dark_sites: Vec<String>,
    detector: Vec<SiteFix>,
    dynamic: Vec<SiteFix>,
    inversion: Vec<SiteFix>,
    static_theme: Vec<SiteFix>,
    schemes: Value,
    counts: Value,
    // Domain suffix -> source rule indices. Common and non-domain rules are
    // also retained separately so evaluation never scans the full corpus.
    indices: HashMap<String, Vec<usize>>,
    wildcard_indices: Vec<usize>,
    nonstandard_indices: Vec<usize>,
}

static DATA_CACHE: OnceLock<Mutex<VecDeque<Arc<CompiledData>>>> = OnceLock::new();
static LOCAL_FIX_CACHE: OnceLock<Mutex<VecDeque<Arc<CompiledData>>>> = OnceLock::new();

fn cache() -> &'static Mutex<VecDeque<Arc<CompiledData>>> {
    DATA_CACHE.get_or_init(|| Mutex::new(VecDeque::new()))
}

fn local_fix_cache() -> &'static Mutex<VecDeque<Arc<CompiledData>>> {
    LOCAL_FIX_CACHE.get_or_init(|| Mutex::new(VecDeque::new()))
}

fn err(message: impl Into<String>) -> Value {
    json!({"ok": false, "error": message.into()})
}

fn success(mut fields: Map<String, Value>) -> Value {
    fields.insert("ok".into(), json!(true));
    Value::Object(fields)
}

fn field_string<'a>(value: &'a Value, key: &str) -> Option<&'a str> {
    value.get(key).and_then(Value::as_str)
}

fn string(value: &Value, key: &str, fallback: &str, max: usize) -> Result<String, String> {
    let Some(raw) = value.get(key) else {
        return Ok(fallback.to_owned());
    };
    let Some(raw) = raw.as_str() else {
        return Err(format!("{key} must be text"));
    };
    if raw.len() > max || raw.chars().any(char::is_control) {
        return Err(format!("{key} exceeds its text limit or contains control characters"));
    }
    Ok(raw.to_owned())
}

fn boolean(value: &Value, key: &str, fallback: bool) -> Result<bool, String> {
    match value.get(key) {
        None => Ok(fallback),
        Some(Value::Bool(value)) => Ok(*value),
        Some(_) => Err(format!("{key} must be boolean")),
    }
}

fn number(value: &Value, key: &str, fallback: f64, min: f64, max: f64) -> Result<f64, String> {
    let Some(raw) = value.get(key) else { return Ok(fallback) };
    let Some(raw) = raw.as_f64() else {
        return Err(format!("{key} must be a finite number"));
    };
    if !raw.is_finite() || raw < min || raw > max {
        return Err(format!("{key} must be between {min} and {max}"));
    }
    Ok(raw)
}

fn valid_color(value: &str, allow_auto: bool) -> bool {
    if allow_auto && (value.is_empty() || value == "auto") {
        return true;
    }
    let hex = value.strip_prefix('#').unwrap_or("");
    (hex.len() == 6 || hex.len() == 3) && hex.bytes().all(|b| b.is_ascii_hexdigit())
}

fn canonical_color(value: String, key: &str, allow_auto: bool) -> Result<String, String> {
    if !valid_color(&value, allow_auto) {
        return Err(format!(
            "{key} must be a 3/6 digit hex color{}",
            if allow_auto { " or auto" } else { "" }
        ));
    }
    if value.starts_with('#') {
        let value = value.to_ascii_lowercase();
        if value.len() == 4 {
            let mut expanded = String::with_capacity(7);
            expanded.push('#');
            for digit in value[1..].chars() {
                expanded.push(digit);
                expanded.push(digit);
            }
            Ok(expanded)
        } else {
            Ok(value)
        }
    } else {
        Ok(value)
    }
}

fn multiline_string(value: &Value, key: &str, fallback: &str, max: usize) -> Result<String, String> {
    let Some(raw) = value.get(key) else {
        return Ok(fallback.to_owned());
    };
    let Some(raw) = raw.as_str() else {
        return Err(format!("{key} must be text"));
    };
    if raw.len() > max
        || raw
            .chars()
            .any(|c| c == '\0' || (c.is_control() && c != '\n' && c != '\r' && c != '\t'))
    {
        return Err(format!("{key} exceeds its text limit or contains control characters"));
    }
    Ok(raw.to_owned())
}

fn css_import_at_keyword(bytes: &[u8], start: usize) -> bool {
    let mut index = start;
    let mut name = String::new();
    while index < bytes.len() {
        if bytes[index] == b'\\' {
            index += 1;
            if index >= bytes.len() {
                break;
            }
            if bytes[index].is_ascii_hexdigit() {
                let mut codepoint = 0u32;
                let mut digits = 0;
                while index < bytes.len() && digits < 6 && bytes[index].is_ascii_hexdigit() {
                    codepoint = codepoint * 16 + (bytes[index] as char).to_digit(16).unwrap_or(0);
                    index += 1;
                    digits += 1;
                }
                if index < bytes.len() && bytes[index].is_ascii_whitespace() {
                    index += 1;
                }
                let Some(character) = char::from_u32(codepoint) else {
                    return false;
                };
                name.push(character.to_ascii_lowercase());
            } else {
                name.push((bytes[index] as char).to_ascii_lowercase());
                index += 1;
            }
        } else if bytes[index].is_ascii_alphanumeric() || bytes[index] == b'-' || bytes[index] == b'_' {
            name.push((bytes[index] as char).to_ascii_lowercase());
            index += 1;
        } else {
            break;
        }
        if name.len() > 16 {
            return false;
        }
    }
    name == "import"
}

fn contains_css_import_rule(stylesheet: &str) -> bool {
    let bytes = stylesheet.as_bytes();
    let mut index = 0;
    while index < bytes.len() {
        if bytes[index] == b'/' && bytes.get(index + 1) == Some(&b'*') {
            index += 2;
            while index + 1 < bytes.len() && !(bytes[index] == b'*' && bytes[index + 1] == b'/') {
                index += 1;
            }
            index = (index + 2).min(bytes.len());
            continue;
        }
        if bytes[index] == b'\'' || bytes[index] == b'"' {
            let quote = bytes[index];
            index += 1;
            while index < bytes.len() {
                if bytes[index] == b'\\' {
                    index = (index + 2).min(bytes.len());
                    continue;
                }
                if bytes[index] == quote {
                    index += 1;
                    break;
                }
                index += 1;
            }
            continue;
        }
        if bytes[index] == b'\\' {
            index += 1;
            if index < bytes.len() && bytes[index].is_ascii_hexdigit() {
                let mut digits = 0;
                while index < bytes.len() && digits < 6 && bytes[index].is_ascii_hexdigit() {
                    index += 1;
                    digits += 1;
                }
                if index < bytes.len() && bytes[index].is_ascii_whitespace() {
                    index += 1;
                }
            } else if index < bytes.len() {
                index += 1;
            }
            continue;
        }
        if bytes[index] == b'@' {
            let mut token = index + 1;
            loop {
                while token < bytes.len() && bytes[token].is_ascii_whitespace() {
                    token += 1;
                }
                if token + 1 < bytes.len() && bytes[token] == b'/' && bytes[token + 1] == b'*' {
                    token += 2;
                    while token + 1 < bytes.len() && !(bytes[token] == b'*' && bytes[token + 1] == b'/') {
                        token += 1;
                    }
                    token = (token + 2).min(bytes.len());
                    continue;
                }
                break;
            }
            if css_import_at_keyword(bytes, token) {
                return true;
            }
        }
        index += 1;
    }
    false
}

fn nested_object<'a>(input: &'a Value, key: &str, fallback: &'a Value) -> Result<&'a Value, String> {
    let value = input.get(key).unwrap_or(fallback);
    if !value.is_object() {
        return Err(format!("{key} must be an object"));
    }
    Ok(value)
}

// Match the Open Clank browser page surface and text colors.
const DEFAULT_DARK_BACKGROUND: &str = "#191a1e";
const DEFAULT_DARK_TEXT: &str = "#fff4d6";
const DEFAULT_LIGHT_BACKGROUND: &str = "#f3eedb";
const DEFAULT_LIGHT_TEXT: &str = "#17202a";
const DEFAULT_PAGE_FONT: &str = "Comic Clank";

fn default_theme() -> Value {
    json!({
        "mode": 1, "brightness": 100, "contrast": 100, "grayscale": 0, "sepia": 0,
        "useFont": false, "fontFamily": DEFAULT_PAGE_FONT, "textStroke": 0,
        "engine": "dynamicTheme", "stylesheet": "",
        "darkSchemeBackgroundColor": DEFAULT_DARK_BACKGROUND, "darkSchemeTextColor": DEFAULT_DARK_TEXT,
        "lightSchemeBackgroundColor": DEFAULT_LIGHT_BACKGROUND, "lightSchemeTextColor": DEFAULT_LIGHT_TEXT,
        "useBrowserBackground": false,
        "scrollbarColor": "", "selectionColor": "auto", "styleSystemControls": true,
        "lightColorScheme": "Default", "darkColorScheme": "Default", "immediateModify": false
    })
}

fn defaults() -> Value {
    json!({
        "version": 1, "theme": default_theme(), "enabledByDefault": true,
        "enabledFor": [], "disabledFor": [], "detectDarkTheme": false,
        "enableForPDF": true, "enableForFilePages": false, "presets": [], "customThemes": [],
        "automation": {"enabled": false, "mode": "none", "behavior": "OnOff"},
        "time": {"activation": "18:00", "deactivation": "09:00"},
        "location": {"latitude": null, "longitude": null}, "changeBrowserTheme": false,
        "updates": {"automatic": true, "intervalDays": 0},
        "localFixes": {"darkSites": "", "detector": "", "dynamic": "", "inversion": "", "static": ""}
    })
}

fn normalize_theme(input: &Value, inherited: &Value) -> Result<Value, String> {
    let object = input.as_object().ok_or_else(|| "theme must be an object".to_owned())?;
    let mut theme = inherited.as_object().cloned().unwrap_or_default();
    for (key, value) in object {
        theme.insert(key.clone(), value.clone());
    }
    let merged = Value::Object(theme);
    let mode = merged
        .get("mode")
        .and_then(Value::as_u64)
        .ok_or_else(|| "theme.mode must be 0 or 1".to_owned())?;
    if mode > 1 {
        return Err("theme.mode must be 0 or 1".into());
    }
    let engine = string(&merged, "engine", "dynamicTheme", 32)?;
    if !["dynamicTheme", "staticTheme", "cssFilter", "svgFilter"].contains(&engine.as_str()) {
        return Err("theme.engine is unsupported".into());
    }
    let stylesheet = multiline_string(&merged, "stylesheet", "", MAX_CSS)?;
    if contains_css_import_rule(&stylesheet) {
        return Err(
            "theme.stylesheet cannot use @import because native appearance stylesheets do not fetch imported resources"
                .into(),
        );
    }
    let mut result = json!({
        "mode": mode,
        "brightness": number(&merged,"brightness",100.0,0.0,200.0)?,
        "contrast": number(&merged,"contrast",100.0,0.0,200.0)?,
        "grayscale": number(&merged,"grayscale",0.0,0.0,100.0)?,
        "sepia": number(&merged,"sepia",0.0,0.0,100.0)?,
        "useFont": boolean(&merged,"useFont",false)?,
        "fontFamily": string(&merged,"fontFamily",DEFAULT_PAGE_FONT,128)?,
        "textStroke": number(&merged,"textStroke",0.0,0.0,2.0)?,
        "engine": engine,
        "stylesheet": stylesheet,
        "darkSchemeBackgroundColor": canonical_color(string(&merged,"darkSchemeBackgroundColor",DEFAULT_DARK_BACKGROUND,8)?,"darkSchemeBackgroundColor",false)?,
        "darkSchemeTextColor": canonical_color(string(&merged,"darkSchemeTextColor",DEFAULT_DARK_TEXT,8)?,"darkSchemeTextColor",false)?,
        "lightSchemeBackgroundColor": canonical_color(string(&merged,"lightSchemeBackgroundColor",DEFAULT_LIGHT_BACKGROUND,8)?,"lightSchemeBackgroundColor",false)?,
        "lightSchemeTextColor": canonical_color(string(&merged,"lightSchemeTextColor",DEFAULT_LIGHT_TEXT,8)?,"lightSchemeTextColor",false)?,
        "useBrowserBackground": boolean(&merged,"useBrowserBackground",false)?,
        "scrollbarColor": canonical_color(string(&merged,"scrollbarColor","",8)?,"scrollbarColor",true)?,
        "selectionColor": canonical_color(string(&merged,"selectionColor","auto",8)?,"selectionColor",true)?,
        "styleSystemControls": boolean(&merged,"styleSystemControls",true)?,
        "lightColorScheme": string(&merged,"lightColorScheme","Default",64)?,
        "darkColorScheme": string(&merged,"darkColorScheme","Default",64)?,
        "immediateModify": boolean(&merged,"immediateModify",false)?
    });
    // Unknown addon-only theme fields are deliberately not copied into native state.
    let _ = object;
    Ok(result.take())
}

fn normalize_patterns(value: Option<&Value>, key: &str) -> Result<Vec<String>, String> {
    let Some(value) = value else { return Ok(Vec::new()) };
    let list = value.as_array().ok_or_else(|| format!("{key} must be a list"))?;
    if list.len() > MAX_PATTERNS_PER_LIST {
        return Err(format!("{key} exceeds {MAX_PATTERNS_PER_LIST} entries"));
    }
    let mut output = Vec::with_capacity(list.len());
    let mut regex_count = 0usize;
    for item in list {
        let Some(item) = item.as_str() else {
            return Err(format!("{key} entries must be text"));
        };
        if item.is_empty() || item.len() > 2048 || item.chars().any(char::is_control) {
            return Err(format!("{key} contains an invalid pattern"));
        }
        validate_pattern(item)?;
        regex_count += usize::from(item.starts_with('/') && item.ends_with('/') && item.len() > 2);
        if regex_count > 64 {
            return Err(format!("{key} exceeds 64 slash-regex patterns"));
        }
        output.push(item.to_owned());
    }
    Ok(output)
}

fn normalize_options(input: &Value) -> Result<(Value, Vec<Value>), String> {
    let object = input
        .as_object()
        .ok_or_else(|| "options must be an object".to_owned())?;
    let defaults = defaults();
    let mut diagnostics = Vec::new();
    let theme = normalize_theme(object.get("theme").unwrap_or(&defaults["theme"]), &defaults["theme"])?;
    let enabled_for = normalize_patterns(object.get("enabledFor"), "enabledFor")?;
    let disabled_for = normalize_patterns(object.get("disabledFor"), "disabledFor")?;
    let enabled_by_default = boolean(input, "enabledByDefault", true)?;
    let detect_dark = boolean(input, "detectDarkTheme", false)?;
    let enable_pdf = boolean(input, "enableForPDF", true)?;
    let enable_files = boolean(input, "enableForFilePages", false)?;
    let change_browser_theme = boolean(input, "changeBrowserTheme", false)?;
    let automation_input = nested_object(input, "automation", &defaults["automation"])?;
    let automation_mode = string(automation_input, "mode", "none", 16)?;
    if !["none", "system", "time", "location"].contains(&automation_mode.as_str()) {
        return Err("automation.mode is unsupported".into());
    }
    let behavior = string(automation_input, "behavior", "OnOff", 16)?;
    if !["OnOff", "Scheme"].contains(&behavior.as_str()) {
        return Err("automation.behavior is unsupported".into());
    }
    let automation =
        json!({"enabled": boolean(automation_input,"enabled",false)?, "mode": automation_mode, "behavior": behavior});
    let time_input = nested_object(input, "time", &defaults["time"])?;
    let activation = string(time_input, "activation", "18:00", 5)?;
    let deactivation = string(time_input, "deactivation", "09:00", 5)?;
    if parse_minutes(&activation).is_none() || parse_minutes(&deactivation).is_none() {
        return Err("time values must use HH:MM".into());
    }
    let location_input = nested_object(input, "location", &defaults["location"])?;
    let latitude = nullable_number(location_input, "latitude", -90.0, 90.0)?;
    let longitude = nullable_number(location_input, "longitude", -180.0, 180.0)?;
    let presets = normalize_profiles(object.get("presets"), true, &theme)?;
    let custom_themes = normalize_profiles(object.get("customThemes"), false, &theme)?;
    if let Some(local) = object.get("localFixes") {
        if !local.is_object() {
            return Err("localFixes must be an object".into());
        }
        let total = ["darkSites", "detector", "dynamic", "inversion", "static"]
            .iter()
            .map(|key| local.get(*key).and_then(Value::as_str).map(str::len).unwrap_or(0))
            .sum::<usize>();
        if total > 2 * 1024 * 1024 {
            return Err("localFixes exceeds the 2 MiB aggregate limit".into());
        }
    }
    let local = input.get("localFixes").unwrap_or(&defaults["localFixes"]);
    validate_local_fixes(local)?;
    let local_fixes = json!({
        "darkSites": site_fix_text(local,"darkSites")?,
        "detector": site_fix_text(local,"detector")?,
        "dynamic": site_fix_text(local,"dynamic")?,
        "inversion": site_fix_text(local,"inversion")?,
        "static": site_fix_text(local,"static")?
    });
    let updates_input = nested_object(input, "updates", &defaults["updates"])?;
    let interval_days = match updates_input.get("intervalDays") {
        None => 0,
        Some(value) => value.as_u64().ok_or("updates.intervalDays must be an integer")?,
    };
    if interval_days > 30 {
        return Err("updates.intervalDays must be 0 through 30".into());
    }
    let updates = json!({"automatic": boolean(updates_input,"automatic",true)?, "intervalDays": interval_days});
    // Settings accepted by upstream extensions but without native meaning are
    // removed with a diagnostic instead of persisting misleading state.
    for key in [
        "syncSettings",
        "syncSitesFixes",
        "enableForProtectedPages",
        "enableContextMenus",
        "fetchNews",
        "previewNewDesign",
        "previewNewestDesign",
    ] {
        if object.contains_key(key) {
            diagnostics.push(json!({"field":key,"message":"Extension-only setting is not used by native browser policy and was omitted"}));
        }
    }
    let supported_keys = [
        "version",
        "theme",
        "enabledByDefault",
        "enabledFor",
        "disabledFor",
        "detectDarkTheme",
        "enableForPDF",
        "enableForFilePages",
        "presets",
        "customThemes",
        "automation",
        "time",
        "location",
        "changeBrowserTheme",
        "updates",
        "localFixes",
        "syncSettings",
        "syncSitesFixes",
        "enableForProtectedPages",
        "enableContextMenus",
        "fetchNews",
        "previewNewDesign",
        "previewNewestDesign",
    ];
    for key in object.keys().filter(|key| !supported_keys.contains(&key.as_str())) {
        diagnostics.push(json!({"field":key,"message":"Unknown setting was omitted by the native policy"}));
    }
    Ok((
        json!({
            "version":1,"theme":theme,"enabledByDefault":enabled_by_default,
            "enabledFor":enabled_for,"disabledFor":disabled_for,"detectDarkTheme":detect_dark,
            "enableForPDF":enable_pdf,"enableForFilePages":enable_files,"presets":presets,"customThemes":custom_themes,
            "automation":automation,"time":{"activation":activation,"deactivation":deactivation},
            "location":{"latitude":latitude,"longitude":longitude},"changeBrowserTheme":change_browser_theme,
            "updates":updates,"localFixes":local_fixes
        }),
        diagnostics,
    ))
}

fn nullable_number(value: &Value, key: &str, min: f64, max: f64) -> Result<Value, String> {
    match value.get(key) {
        None | Some(Value::Null) => Ok(Value::Null),
        Some(raw) => {
            let n = raw
                .as_f64()
                .filter(|n| n.is_finite() && *n >= min && *n <= max)
                .ok_or_else(|| format!("location.{key} is out of range"))?;
            Ok(json!(n))
        }
    }
}

fn normalize_profiles(value: Option<&Value>, presets: bool, global_theme: &Value) -> Result<Vec<Value>, String> {
    let Some(value) = value else { return Ok(Vec::new()) };
    let list = value
        .as_array()
        .ok_or_else(|| format!("{} must be a list", if presets { "presets" } else { "customThemes" }))?;
    if list.len() > 128 {
        return Err("Profile list exceeds 128 entries".into());
    }
    let mut out = Vec::with_capacity(list.len());
    for entry in list {
        let object = entry
            .as_object()
            .ok_or_else(|| "Profile entry must be an object".to_owned())?;
        let key = if presets { "urls" } else { "url" };
        let patterns = normalize_patterns(object.get(key), key)?;
        if !presets && patterns.is_empty() {
            return Err(format!("Custom theme {key} must not be empty"));
        }
        let mut normalized =
            json!({key:patterns,"theme":normalize_theme(object.get("theme").unwrap_or(global_theme),global_theme)?});
        if presets {
            let name = string(entry, "name", "", 128)?;
            if name.is_empty() {
                return Err("Preset name must not be empty".into());
            }
            let id = string(entry, "id", "", 64)?;
            if id.is_empty() {
                return Err("Preset id must not be empty".into());
            }
            normalized["name"] = json!(name);
            normalized["id"] = json!(id);
        } else if let Some(id) = entry.get("presetId").and_then(Value::as_str) {
            if id.len() > 64 {
                return Err("custom theme presetId too long".into());
            }
            normalized["presetId"] = json!(id);
        }
        out.push(normalized);
    }
    Ok(out)
}

fn validate_local_fixes(local: &Value) -> Result<(), String> {
    if !local.is_object() {
        return Err("localFixes must be an object".into());
    }
    let dark_sites = site_fix_text(local, "darkSites")?;
    for pattern in parse_array(&dark_sites) {
        validate_pattern(&pattern)?;
    }
    for (key, allowed) in [
        (
            "detector",
            &["TARGET", "MATCH", "NO DARK THEME", "SYSTEM THEME", "IFRAME"] as &[&str],
        ),
        (
            "dynamic",
            &[
                "INVERT",
                "CSS",
                "IGNORE INLINE STYLE",
                "IGNORE IMAGE ANALYSIS",
                "IGNORE CSS URL",
            ],
        ),
        ("inversion", &["INVERT", "NO INVERT", "REMOVE BG", "CSS"]),
        (
            "static",
            &[
                "NEUTRAL BG",
                "NEUTRAL BG ACTIVE",
                "NEUTRAL TEXT",
                "NEUTRAL TEXT ACTIVE",
                "NEUTRAL BORDER",
                "RED BG",
                "RED BG ACTIVE",
                "RED TEXT",
                "RED TEXT ACTIVE",
                "RED BORDER",
                "GREEN BG",
                "GREEN BG ACTIVE",
                "GREEN TEXT",
                "GREEN TEXT ACTIVE",
                "GREEN BORDER",
                "BLUE BG",
                "BLUE BG ACTIVE",
                "BLUE TEXT",
                "BLUE TEXT ACTIVE",
                "BLUE BORDER",
                "FADE BG",
                "FADE TEXT",
                "TRANSPARENT BG",
                "NO IMAGE",
                "NO COMMON",
                "INVERT",
            ],
        ),
    ] {
        let text = site_fix_text(local, key)?;
        if !text.trim().is_empty() {
            let fixes = parse_site_fixes_with_policy(&text, allowed, true)
                .map_err(|error| format!("localFixes.{key}: {error}"))?;
            for fix in fixes {
                for (command, content) in fix.commands {
                    validate_site_fix_command(&command, &content, true)
                        .map_err(|error| format!("localFixes.{key}: {error}"))?;
                }
            }
        }
    }
    Ok(())
}

fn site_fix_text(value: &Value, key: &str) -> Result<String, String> {
    let Some(raw) = value.get(key) else {
        return Ok(String::new());
    };
    let Some(raw) = raw.as_str() else {
        return Err(format!("localFixes.{key} must be text"));
    };
    if raw.len() > MAX_FILE
        || raw
            .chars()
            .any(|c| c == '\0' || (c.is_control() && c != '\n' && c != '\r' && c != '\t'))
    {
        return Err(format!(
            "localFixes.{key} exceeds its text limit or contains control characters"
        ));
    }
    Ok(raw.to_owned())
}

fn local_fix_data(local: &Value) -> Result<Option<Arc<CompiledData>>, String> {
    let fields = ["darkSites", "detector", "dynamic", "inversion", "static"];
    let mut files = HashMap::new();
    for (name, key) in [
        ("dark-sites.config", "darkSites"),
        ("detector-hints.config", "detector"),
        ("dynamic-theme-fixes.config", "dynamic"),
        ("inversion-fixes.config", "inversion"),
        ("static-themes.config", "static"),
    ] {
        files.insert(name.to_owned(), site_fix_text(local, key)?);
    }
    if fields
        .iter()
        .all(|key| local.get(*key).and_then(Value::as_str).is_none_or(str::is_empty))
    {
        return Ok(None);
    }
    let id = data_fingerprint(&files);
    {
        let mut cache = local_fix_cache().lock().unwrap_or_else(|e| e.into_inner());
        if let Some(index) = cache
            .iter()
            .position(|entry| entry.id == id && entry.source_files == files)
        {
            let entry = cache.remove(index).expect("index came from cache");
            cache.push_front(entry.clone());
            return Ok(Some(entry));
        }
    }
    let dark_sites = parse_array(&files["dark-sites.config"]);
    for pattern in &dark_sites {
        validate_pattern(pattern)?;
    }
    let detector = parse_site_fixes(
        &files["detector-hints.config"],
        &["TARGET", "MATCH", "NO DARK THEME", "SYSTEM THEME", "IFRAME"],
    )?;
    let dynamic = parse_site_fixes(
        &files["dynamic-theme-fixes.config"],
        &[
            "INVERT",
            "CSS",
            "IGNORE INLINE STYLE",
            "IGNORE IMAGE ANALYSIS",
            "IGNORE CSS URL",
        ],
    )?;
    let inversion = parse_site_fixes(
        &files["inversion-fixes.config"],
        &["INVERT", "NO INVERT", "REMOVE BG", "CSS"],
    )?;
    let static_theme = parse_site_fixes(
        &files["static-themes.config"],
        &[
            "NEUTRAL BG",
            "NEUTRAL BG ACTIVE",
            "NEUTRAL TEXT",
            "NEUTRAL TEXT ACTIVE",
            "NEUTRAL BORDER",
            "RED BG",
            "RED BG ACTIVE",
            "RED TEXT",
            "RED TEXT ACTIVE",
            "RED BORDER",
            "GREEN BG",
            "GREEN BG ACTIVE",
            "GREEN TEXT",
            "GREEN TEXT ACTIVE",
            "GREEN BORDER",
            "BLUE BG",
            "BLUE BG ACTIVE",
            "BLUE TEXT",
            "BLUE TEXT ACTIVE",
            "BLUE BORDER",
            "FADE BG",
            "FADE TEXT",
            "TRANSPARENT BG",
            "NO IMAGE",
            "NO COMMON",
            "INVERT",
        ],
    )?;
    let counts = json!({"darkSites":dark_sites.len(),"detectorHints":detector.len(),"dynamicFixes":dynamic.len(),"inversionFixes":inversion.len(),"staticThemes":static_theme.len()});
    let (indices, wildcard_indices, nonstandard_indices) =
        build_indices(&detector, &dynamic, &inversion, &static_theme)?;
    let compiled = Arc::new(CompiledData {
        id,
        source_files: files.clone(),
        dark_sites,
        detector,
        dynamic,
        inversion,
        static_theme,
        schemes: json!({"light":{},"dark":{}}),
        counts,
        indices,
        wildcard_indices,
        nonstandard_indices,
    });
    let mut cache = local_fix_cache().lock().unwrap_or_else(|e| e.into_inner());
    cache.push_front(compiled.clone());
    while cache.len() > 2 {
        cache.pop_back();
    }
    Ok(Some(compiled))
}

fn parse_minutes(value: &str) -> Option<u16> {
    let (hour, minute) = value.split_once(':')?;
    if hour.len() != 2 || minute.len() != 2 {
        return None;
    }
    let hour = hour.parse::<u16>().ok()?;
    let minute = minute.parse::<u16>().ok()?;
    (hour < 24 && minute < 60).then_some(hour * 60 + minute)
}

fn parse_array(text: &str) -> Vec<String> {
    text.lines()
        .map(str::trim)
        .filter(|line| !line.is_empty())
        .map(str::to_owned)
        .collect()
}

fn is_command(line: &str, allowed: &[&str]) -> bool {
    allowed.contains(&line.trim())
}

fn parse_site_fixes(text: &str, allowed: &[&str]) -> Result<Vec<SiteFix>, String> {
    parse_site_fixes_with_policy(text, allowed, false)
}

fn parse_site_fixes_with_policy(text: &str, allowed: &[&str], strict_local: bool) -> Result<Vec<SiteFix>, String> {
    let mut result = Vec::new();
    let mut total_patterns = 0usize;
    let normalized = text.replace('\r', "");
    for block in normalized
        .split_inclusive('\n')
        .collect::<Vec<_>>()
        .split(|line| line.trim().len() >= 2 && line.trim().chars().all(|c| c == '='))
    {
        let lines = block.iter().flat_map(|line| line.lines()).collect::<Vec<_>>();
        let command_at = lines.iter().position(|line| is_command(line, allowed));
        let Some(command_at) = command_at else {
            if lines
                .iter()
                .any(|line| line.trim().len() >= 2 && line.trim().chars().all(|c| c == '='))
            {
                continue;
            }
            if lines.iter().any(|line| !line.trim().is_empty()) {
                return Err("Fix block contains no recognized command".into());
            }
            continue;
        };
        let patterns = lines[..command_at]
            .iter()
            .flat_map(|line| parse_array(line))
            .collect::<Vec<_>>();
        if patterns.is_empty() {
            return Err("Fix block has no URL pattern".into());
        }
        total_patterns = total_patterns.saturating_add(patterns.len());
        if total_patterns > 200_000 {
            return Err("Compatibility rule pattern count exceeds 200000".into());
        }
        for pattern in &patterns {
            validate_pattern(pattern)?;
        }
        let regex_count = patterns
            .iter()
            .filter(|p| p.starts_with('/') && p.ends_with('/') && p.len() > 2)
            .count();
        if regex_count > 64 {
            return Err("Fix data exceeds 64 slash-regex patterns in a block".into());
        }
        let mut commands = BTreeMap::new();
        let mut index = command_at;
        while index < lines.len() {
            let command = lines[index].trim();
            if !allowed.contains(&command) {
                index += 1;
                continue;
            }
            index += 1;
            let start = index;
            while index < lines.len() && !allowed.contains(&lines[index].trim()) {
                index += 1;
            }
            let content = lines[start..index].join("\n").trim().to_owned();
            validate_site_fix_command(command, &content, strict_local)?;
            if commands.insert(command.to_owned(), content).is_some() {
                return Err(format!("Duplicate {command} in site fix"));
            }
        }
        for line in &lines[command_at..] {
            let candidate = line.trim();
            if looks_like_unknown_command(candidate, allowed) {
                return Err(format!("Unsupported site-fix command: {candidate}"));
            }
        }
        result.push(SiteFix { patterns, commands });
        if result.len() > MAX_FIXES {
            return Err("Site fix count exceeds the limit".into());
        }
    }
    Ok(result)
}

fn looks_like_unknown_command(line: &str, allowed: &[&str]) -> bool {
    if line.is_empty() || allowed.contains(&line) {
        return false;
    }
    let mut has_letter = false;
    let mut has_space = false;
    for c in line.chars() {
        if c.is_ascii_uppercase() {
            has_letter = true;
        } else if c == ' ' {
            has_space = true;
        } else {
            return false;
        }
    }
    has_letter && has_space
}

fn validate_site_fix_command(command: &str, content: &str, strict_local: bool) -> Result<(), String> {
    if content.len() > MAX_FILE
        || content
            .chars()
            .any(|c| c == '\0' || (c.is_control() && c != '\n' && c != '\t'))
    {
        return Err(format!("{command} content contains invalid or oversized data"));
    }
    if command == "CSS" && contains_css_import_rule(content) {
        return Err("CSS @import rules are unsupported by native appearance injection".into());
    }
    if !strict_local {
        return Ok(());
    }
    match command {
        "CSS" => {
            if content.trim().is_empty() {
                return Err("CSS requires a non-empty stylesheet".into());
            }
            validate_css_structure(content)?;
        }
        "NO DARK THEME" | "SYSTEM THEME" | "IFRAME" | "NO COMMON" => {
            if !content.trim().is_empty() {
                return Err(format!("{command} does not accept a value"));
            }
        }
        _ => {
            if content.trim().is_empty() {
                return Err(format!("{command} requires at least one selector"));
            }
            validate_selector_list(content).map_err(|error| format!("{command}: {error}"))?;
        }
    }
    Ok(())
}

// Selector syntax is ultimately parsed by LibWeb when the generated sheet is
// installed. At settings-normalization time, reject structurally malformed
// lists (empty entries, unbalanced strings/brackets, controls) atomically.
fn validate_selector_list(content: &str) -> Result<(), String> {
    if content.len() > 128 * 1024 {
        return Err("selector list exceeds 128 KiB".into());
    }
    let mut stack = Vec::new();
    let mut quote = None;
    let mut escaped = false;
    for c in content.chars() {
        if escaped {
            escaped = false;
            continue;
        }
        if c == '\\' {
            escaped = true;
            continue;
        }
        if let Some(q) = quote {
            if c == q {
                quote = None;
            }
            continue;
        }
        if c == '\'' || c == '"' {
            quote = Some(c);
            continue;
        }
        match c {
            '[' | '(' => stack.push(c),
            ']' if stack.pop() != Some('[') => return Err("unbalanced selector brackets".into()),
            ')' if stack.pop() != Some('(') => return Err("unbalanced selector parentheses".into()),
            '\0' => return Err("selector contains a NUL".into()),
            _ => {}
        }
    }
    if escaped || quote.is_some() || !stack.is_empty() {
        return Err("unterminated selector escape, quote, or bracket".into());
    }
    for item in content.split(',') {
        if item.trim().is_empty() {
            return Err("selector list contains an empty entry".into());
        }
    }
    Ok(())
}

fn validate_css_structure(content: &str) -> Result<(), String> {
    let mut stack = Vec::new();
    let mut quote = None;
    let mut escaped = false;
    let mut comment = false;
    let mut chars = content.chars().peekable();
    while let Some(c) = chars.next() {
        if comment {
            if c == '*' && chars.peek() == Some(&'/') {
                chars.next();
                comment = false;
            }
            continue;
        }
        if escaped {
            escaped = false;
            continue;
        }
        if c == '\\' {
            escaped = true;
            continue;
        }
        if let Some(q) = quote {
            if c == q {
                quote = None;
            }
            continue;
        }
        if c == '/' && chars.peek() == Some(&'*') {
            chars.next();
            comment = true;
            continue;
        }
        if c == '\'' || c == '"' {
            quote = Some(c);
            continue;
        }
        match c {
            '{' | '(' | '[' => stack.push(c),
            '}' if stack.pop() != Some('{') => return Err("CSS has unbalanced braces".into()),
            ')' if stack.pop() != Some('(') => return Err("CSS has unbalanced parentheses".into()),
            ']' if stack.pop() != Some('[') => return Err("CSS has unbalanced brackets".into()),
            '\0' => return Err("CSS contains a NUL".into()),
            _ => {}
        }
    }
    if comment || escaped || quote.is_some() || !stack.is_empty() {
        return Err("CSS has an unterminated comment, string, escape, or block".into());
    }
    Ok(())
}

fn validate_pattern(pattern: &str) -> Result<(), String> {
    if pattern.is_empty() || pattern.len() > 2048 || pattern.chars().any(char::is_control) {
        return Err("Invalid URL pattern".into());
    }
    if pattern.starts_with('/') && pattern.ends_with('/') && pattern.len() > 2 {
        bounded_regex(&pattern[1..pattern.len() - 1]).map_err(|_| {
            "URL regex uses unsupported ECMAScript features or exceeds the bounded regex limits".to_owned()
        })?;
    }
    Ok(())
}

fn url_parts(input: &str) -> Option<(String, String, String, Option<u16>)> {
    let url = basic_parse(input, BasicParseOptions::new())?;
    let host = url.serialized_host()?.to_ascii_lowercase();
    let path = url.path_segments().collect::<Vec<_>>().join("/");
    Some((url.scheme().to_owned(), host, format!("/{path}"), url.port()))
}

fn bounded_regex(pattern: &str) -> Result<Regex, String> {
    RegexBuilder::new(pattern)
        .size_limit(64 * 1024)
        .dfa_size_limit(64 * 1024)
        .nest_limit(64)
        .build()
        .map_err(|_| "invalid or unsupported bounded regex".to_owned())
}

fn pattern_match(url: &str, pattern: &str) -> bool {
    if pattern == "*" {
        return true;
    }
    if pattern.starts_with('/') && pattern.ends_with('/') && pattern.len() > 2 {
        // Rust regex uses a linear-time engine and bounded compiled size.
        // ECMAScript-only lookarounds/backreferences are rejected at normalize time.
        return bounded_regex(&pattern[1..pattern.len() - 1]).is_ok_and(|re| re.is_match(url));
    }
    let Some((scheme, host, path, port)) = url_parts(url) else {
        return false;
    };
    let mut text = pattern;
    let exact_host = text.starts_with('^');
    if exact_host {
        text = &text[1..];
    }
    let exact_path = text.ends_with('$');
    if exact_path {
        text = &text[..text.len() - 1];
    }
    let (want_scheme, rest) = if let Some((scheme, rest)) = text.split_once("://") {
        (Some(scheme.trim_end_matches(':')), rest)
    } else {
        (None, text)
    };
    if want_scheme.is_some_and(|s| s != scheme) {
        return false;
    }
    let (pattern_host, path_pattern) = rest.split_once('/').map_or((rest, ""), |(h, p)| (h, p));
    let (pattern_host, want_port) = split_pattern_host_port(pattern_host);
    if let Some(want_port) = want_port {
        if want_port != "*" && port.map(|p| p.to_string()).as_deref() != Some(want_port) {
            return false;
        }
    }
    if !host_pattern_match(&pattern_host.to_ascii_lowercase(), &host, exact_host) {
        return false;
    }
    let path_segments = path
        .trim_start_matches('/')
        .split('/')
        .filter(|s| !s.is_empty())
        .collect::<Vec<_>>();
    let expected = path_pattern.split('/').filter(|s| !s.is_empty()).collect::<Vec<_>>();
    if expected.len() > path_segments.len() || (exact_path && expected.len() != path_segments.len()) {
        return false;
    }
    expected
        .iter()
        .zip(path_segments.iter())
        .all(|(a, b)| *a == "*" || a == b)
}

fn split_pattern_host_port(host: &str) -> (&str, Option<&str>) {
    if let Some(close) = host.find(']') {
        if host.starts_with('[') {
            let after = &host[close + 1..];
            if let Some(port) = after.strip_prefix(':') {
                return (&host[..=close], Some(port));
            }
            return (host, None);
        }
    }
    host.rsplit_once(':')
        .map_or((host, None), |(name, port)| (name, Some(port)))
}

fn host_pattern_match(pattern: &str, host: &str, exact: bool) -> bool {
    if pattern.starts_with('[') {
        return pattern.eq_ignore_ascii_case(host);
    }
    let expected = pattern.split('.').collect::<Vec<_>>();
    let actual = host.split('.').collect::<Vec<_>>();
    if expected.len() > actual.len() || (exact && expected.len() != actual.len()) {
        return false;
    }
    let offset = actual.len() - expected.len();
    if !expected
        .iter()
        .enumerate()
        .all(|(i, part)| *part == "*" || part.eq_ignore_ascii_case(actual[offset + i]))
    {
        return false;
    }
    if exact || expected.len() < 2 || expected.iter().any(|part| *part == "*") {
        return true;
    }
    offset == 0 || (offset == 1 && actual.first().is_some_and(|part| part.eq_ignore_ascii_case("www")))
}

fn data_fingerprint(files: &HashMap<String, String>) -> String {
    let mut names = files.keys().collect::<Vec<_>>();
    names.sort_unstable();
    let mut h = 0xcbf29ce484222325u64;
    for name in names {
        for b in name.bytes().chain(files[name].bytes()).chain([0xff]) {
            h ^= b as u64;
            h = h.wrapping_mul(0x100000001b3);
        }
    }
    format!("{:016x}", h)
}

fn parse_color_schemes(text: &str) -> Result<Value, String> {
    let mut light = Map::new();
    let mut dark = Map::new();
    let sections = text.split("================================");
    for section in sections {
        let lines = section
            .lines()
            .map(str::trim)
            .filter(|line| !line.is_empty())
            .collect::<Vec<_>>();
        if lines.is_empty() {
            continue;
        }
        let name = lines[0];
        if name.len() > 64 {
            return Err("Color scheme name exceeds limit".into());
        }
        let mut mode = "";
        let mut bg = None;
        let mut fg = None;
        let mut has_variant = false;
        for line in lines.iter().skip(1) {
            if *line == "DARK" || *line == "LIGHT" {
                if has_variant {
                    return Err("Color scheme variant is missing a color".into());
                }
                mode = *line;
                bg = None;
                fg = None;
                has_variant = true;
                continue;
            }
            if let Some(color) = line.strip_prefix("background: ") {
                bg = Some(color.to_owned());
            } else if let Some(color) = line.strip_prefix("text: ") {
                fg = Some(color.to_owned());
            } else {
                return Err("Unknown color scheme directive".into());
            }
            if let (Some(bg), Some(fg)) = (&bg, &fg) {
                let bg = canonical_color(bg.clone(), "color scheme background", false)?;
                let fg = canonical_color(fg.clone(), "color scheme text", false)?;
                let object = json!({"backgroundColor":bg,"textColor":fg});
                if mode == "DARK" {
                    dark.insert(name.to_owned(), object);
                } else if mode == "LIGHT" {
                    light.insert(name.to_owned(), object);
                } else {
                    return Err("Color scheme color appears before DARK/LIGHT".into());
                }
                has_variant = false;
            }
        }
        if has_variant {
            return Err("Color scheme variant is missing background/text".into());
        }
    }
    if !dark.contains_key("Default") || !light.contains_key("Default") {
        return Err("Color schemes must define Default dark and light variants".into());
    }
    // Compatibility updates must not replace the browser's Default palette.
    dark.insert(
        "Default".into(),
        json!({"backgroundColor":DEFAULT_DARK_BACKGROUND,"textColor":DEFAULT_DARK_TEXT}),
    );
    light.insert(
        "Default".into(),
        json!({"backgroundColor":DEFAULT_LIGHT_BACKGROUND,"textColor":DEFAULT_LIGHT_TEXT}),
    );
    Ok(json!({"light":light,"dark":dark}))
}

fn build_indices(
    detector: &[SiteFix],
    dynamic: &[SiteFix],
    inversion: &[SiteFix],
    static_theme: &[SiteFix],
) -> Result<(HashMap<String, Vec<usize>>, Vec<usize>, Vec<usize>), String> {
    let mut all = Vec::new();
    all.extend(detector.iter().cloned());
    all.extend(dynamic.iter().cloned());
    all.extend(inversion.iter().cloned());
    all.extend(static_theme.iter().cloned());
    let mut indices: HashMap<String, Vec<usize>> = HashMap::new();
    let mut wildcard_indices = Vec::new();
    let mut nonstandard_indices = Vec::new();
    for (i, fix) in all.iter().enumerate() {
        for pattern in &fix.patterns {
            if pattern == "*" {
                wildcard_indices.push(i);
                continue;
            }
            if pattern.starts_with('/') && pattern.ends_with('/') {
                nonstandard_indices.push(i);
                continue;
            }
            let pattern = pattern.trim_start_matches('^');
            let host = pattern
                .split_once("://")
                .map(|(_, rest)| rest)
                .unwrap_or(pattern)
                .split('/')
                .next()
                .unwrap_or_default();
            let (host, _) = split_pattern_host_port(host);
            let host = host.trim_start_matches("*.");
            if host.is_empty() || host.contains('*') || host.starts_with('[') {
                nonstandard_indices.push(i);
                continue;
            }
            indices.entry(host.to_ascii_lowercase()).or_default().push(i);
        }
    }
    let patterns_count =
        indices.values().map(Vec::len).sum::<usize>() + wildcard_indices.len() + nonstandard_indices.len();
    if patterns_count > 200_000 {
        return Err("Compatibility rule pattern count exceeds 200000".into());
    }
    Ok((indices, wildcard_indices, nonstandard_indices))
}

fn compile_data(files: HashMap<String, String>) -> Result<Arc<CompiledData>, String> {
    let total = files.values().map(String::len).sum::<usize>();
    if total > MAX_TOTAL_DATA {
        return Err("Compatibility data exceeds the aggregate 8 MiB limit".into());
    }
    for name in DATA_FILES {
        let text = files.get(name).ok_or_else(|| format!("Missing {name}"))?;
        if text.len() > MAX_FILE {
            return Err(format!("{name} exceeds 2 MiB"));
        }
    }
    let id = data_fingerprint(&files);
    {
        let mut cache = cache().lock().unwrap_or_else(|e| e.into_inner());
        if let Some(index) = cache
            .iter()
            .position(|data| data.id == id && data.source_files == files)
        {
            let existing = cache.remove(index).expect("cache index came from the cache");
            cache.push_front(existing.clone());
            return Ok(existing);
        }
    }
    let dark_sites = files[DATA_FILES[0]]
        .lines()
        .map(str::trim)
        .filter(|line| !line.is_empty())
        .map(str::to_owned)
        .collect::<Vec<_>>();
    for p in &dark_sites {
        validate_pattern(p)?;
    }
    let detector = parse_site_fixes(
        &files[DATA_FILES[1]],
        &["TARGET", "MATCH", "NO DARK THEME", "SYSTEM THEME", "IFRAME"],
    )?;
    let dynamic = parse_site_fixes(
        &files[DATA_FILES[2]],
        &[
            "INVERT",
            "CSS",
            "IGNORE INLINE STYLE",
            "IGNORE IMAGE ANALYSIS",
            "IGNORE CSS URL",
        ],
    )?;
    let inversion = parse_site_fixes(&files[DATA_FILES[3]], &["INVERT", "NO INVERT", "REMOVE BG", "CSS"])?;
    let static_theme = parse_site_fixes(
        &files[DATA_FILES[4]],
        &[
            "NEUTRAL BG",
            "NEUTRAL BG ACTIVE",
            "NEUTRAL TEXT",
            "NEUTRAL TEXT ACTIVE",
            "NEUTRAL BORDER",
            "RED BG",
            "RED BG ACTIVE",
            "RED TEXT",
            "RED TEXT ACTIVE",
            "RED BORDER",
            "GREEN BG",
            "GREEN BG ACTIVE",
            "GREEN TEXT",
            "GREEN TEXT ACTIVE",
            "GREEN BORDER",
            "BLUE BG",
            "BLUE BG ACTIVE",
            "BLUE TEXT",
            "BLUE TEXT ACTIVE",
            "BLUE BORDER",
            "FADE BG",
            "FADE TEXT",
            "TRANSPARENT BG",
            "NO IMAGE",
            "NO COMMON",
            "INVERT",
        ],
    )?;
    let schemes = parse_color_schemes(&files[DATA_FILES[5]])?;
    let counts = json!({"darkSites":dark_sites.len(),"detectorHints":detector.len(),"dynamicFixes":dynamic.len(),"inversionFixes":inversion.len(),"staticThemes":static_theme.len()});
    let (indices, wildcard_indices, nonstandard_indices) =
        build_indices(&detector, &dynamic, &inversion, &static_theme)?;
    // Fixed-size suffix index; avoid retaining a second copy of the 900 KiB corpus in the compiled index.
    let compiled = Arc::new(CompiledData {
        id,
        source_files: files,
        dark_sites,
        detector,
        dynamic,
        inversion,
        static_theme,
        schemes,
        counts,
        indices,
        wildcard_indices,
        nonstandard_indices,
    });
    let mut cache = cache().lock().unwrap_or_else(|e| e.into_inner());
    // Another thread may have completed the same load while this one parsed.
    if let Some(index) = cache
        .iter()
        .position(|data| data.id == compiled.id && data.source_files == compiled.source_files)
    {
        let existing = cache.remove(index).expect("cache index came from the cache");
        cache.push_front(existing.clone());
        return Ok(existing);
    }
    cache.push_front(compiled.clone());
    while cache.len() > 2 {
        cache.pop_back();
    }
    Ok(compiled)
}

fn candidate_indices(data: &CompiledData, url: &str, fix_count: usize) -> Vec<usize> {
    let mut found = data.wildcard_indices.clone();
    found.extend(data.nonstandard_indices.iter().copied());
    if let Some((_, host, _, _)) = url_parts(url) {
        let labels = host.split('.').collect::<Vec<_>>();
        for i in 0..labels.len() {
            let suffix = labels[i..].join(".");
            if let Some(indices) = data.indices.get(&suffix) {
                found.extend(indices.iter().copied());
            }
        }
    }
    found.sort_unstable();
    found.dedup();
    found.retain(|i| *i < fix_count);
    found
}

fn matching_fixes(data: &CompiledData, list: &[SiteFix], url: &str) -> Vec<SiteFix> {
    if list.is_empty() {
        return Vec::new();
    }
    let (offset, count) = if std::ptr::eq(list.as_ptr(), data.detector.as_ptr()) {
        (0, data.detector.len())
    } else if std::ptr::eq(list.as_ptr(), data.dynamic.as_ptr()) {
        (data.detector.len(), data.dynamic.len())
    } else if std::ptr::eq(list.as_ptr(), data.inversion.as_ptr()) {
        (data.detector.len() + data.dynamic.len(), data.inversion.len())
    } else if std::ptr::eq(list.as_ptr(), data.static_theme.as_ptr()) {
        (
            data.detector.len() + data.dynamic.len() + data.inversion.len(),
            data.static_theme.len(),
        )
    } else {
        return Vec::new();
    };
    let total_count = data.detector.len() + data.dynamic.len() + data.inversion.len() + data.static_theme.len();
    candidate_indices(data, url, total_count)
        .into_iter()
        .filter(|index| *index >= offset && *index < offset + count)
        .filter_map(|index| list.get(index - offset))
        .filter(|fix| fix.patterns.iter().any(|pattern| pattern_match(url, pattern)))
        .cloned()
        .collect()
}

fn relevant_fixes(data: &CompiledData, list: &[SiteFix], url: &str) -> Vec<SiteFix> {
    let matches = matching_fixes(data, list, url);
    let common = matches
        .iter()
        .find(|fix| fix.patterns.first().is_some_and(|pattern| pattern == "*"));
    let mut most_specific: Option<(&SiteFix, usize)> = None;
    for fix in matches
        .iter()
        .filter(|fix| !fix.patterns.first().is_some_and(|pattern| pattern == "*"))
    {
        // Match Dark Reader's compatibility behavior: specificity is the
        // length of the first pattern, and ties retain the earlier rule.
        let specificity = fix.patterns.first().map(|pattern| pattern.len()).unwrap_or(0);
        if most_specific.is_none_or(|(_, best)| specificity > best) {
            most_specific = Some((fix, specificity));
        }
    }
    let mut selected = Vec::with_capacity(2);
    if let Some(common) = common {
        selected.push(common.clone());
    }
    if let Some((specific, _)) = most_specific {
        selected.push(specific.clone());
    }
    selected
}

fn list_matches(url: &str, patterns: &[String]) -> bool {
    patterns.iter().any(|p| pattern_match(url, p))
}

fn clock_active(
    automation: &Value,
    time: &Value,
    location: &Value,
    system_dark: bool,
    local_minutes: u64,
    utc_millis: u64,
    timezone_offset: i64,
    diagnostics: &mut Vec<Value>,
) -> Result<Option<bool>, String> {
    if !automation["enabled"].as_bool().unwrap_or(false) {
        return Ok(None);
    }
    let mode = automation["mode"].as_str().unwrap_or("none");
    let active = match mode {
        "system" => Some(system_dark),
        "time" => {
            let start =
                parse_minutes(time["activation"].as_str().unwrap_or("18:00")).ok_or("Invalid activation time")? as u64;
            let end = parse_minutes(time["deactivation"].as_str().unwrap_or("09:00"))
                .ok_or("Invalid deactivation time")? as u64;
            Some(if start <= end {
                local_minutes >= start && local_minutes < end
            } else {
                local_minutes >= start || local_minutes < end
            })
        }
        "location" => {
            let lat = location["latitude"].as_f64();
            let lon = location["longitude"].as_f64();
            match (lat, lon) {
                (Some(lat), Some(lon)) => Some(is_solar_dark(utc_millis, timezone_offset, lat, lon)),
                _ => {
                    diagnostics.push(json!({"field":"automation.location","message":"Location automation is enabled but coordinates are unavailable; no automatic change was applied."}));
                    None
                }
            }
        }
        _ => None,
    };
    Ok(active)
}

fn apply_clock(
    automation: &Value,
    time: &Value,
    location: &Value,
    system_dark: bool,
    local_minutes: u64,
    utc_millis: u64,
    timezone_offset: i64,
    enabled: &mut bool,
    theme: &mut Value,
    diagnostics: &mut Vec<Value>,
) -> Result<(), String> {
    let active = clock_active(
        automation,
        time,
        location,
        system_dark,
        local_minutes,
        utc_millis,
        timezone_offset,
        diagnostics,
    )?;
    if let Some(active) = active {
        if automation["behavior"].as_str().unwrap_or("OnOff") == "OnOff" {
            *enabled = active;
        } else {
            theme["mode"] = json!(if active { 1 } else { 0 });
        }
    }
    Ok(())
}

fn is_solar_dark(utc_millis: u64, timezone_offset_minutes: i64, latitude: f64, longitude: f64) -> bool {
    // NOAA's compact sunrise/sunset approximation. Results are local wall-clock
    // minutes so the caller can use the native timezone without network data.
    let days = (utc_millis / 86_400_000) as i64;
    let (year, month, day) = civil_from_days(days);
    let leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    let month_days = [31, if leap { 29 } else { 28 }, 31, 30, 31, 30, 31, 31, 30, 31, 30, 31];
    let day_of_year = month_days[..month.saturating_sub(1) as usize].iter().sum::<i32>() + day as i32;
    let sunrise = solar_event_utc(day_of_year as f64, latitude, longitude, true);
    let sunset = solar_event_utc(day_of_year as f64, latitude, longitude, false);
    match (sunrise, sunset) {
        (Err(is_night), _) | (_, Err(is_night)) => is_night,
        (Ok(sunrise), Ok(sunset)) => {
            let local_now = ((utc_millis / 60_000) as i64 + timezone_offset_minutes).rem_euclid(1440) as f64;
            let sunrise = (sunrise * 60.0 + timezone_offset_minutes as f64).rem_euclid(1440.0);
            let sunset = (sunset * 60.0 + timezone_offset_minutes as f64).rem_euclid(1440.0);
            if sunrise < sunset {
                local_now < sunrise || local_now >= sunset
            } else {
                local_now >= sunset && local_now < sunrise
            }
        }
    }
}

fn solar_event_utc(day: f64, latitude: f64, longitude: f64, sunrise: bool) -> Result<f64, bool> {
    let lng_hour = longitude / 15.0;
    let t = day + (if sunrise { 6.0 } else { 18.0 } - lng_hour) / 24.0;
    let m = 0.9856 * t - 3.289;
    let mut l = m + 1.916 * (m.to_radians().sin()) + 0.020 * (2.0 * m.to_radians()).sin() + 282.634;
    l = l.rem_euclid(360.0);
    let mut ra = (0.91764 * l.to_radians().tan()).atan().to_degrees().rem_euclid(360.0);
    ra += (l / 90.0).floor() * 90.0 - (ra / 90.0).floor() * 90.0;
    ra /= 15.0;
    let sin_dec = 0.39782 * l.to_radians().sin();
    let cos_dec = (1.0 - sin_dec * sin_dec).sqrt();
    let cos_h = (90.833_f64.to_radians().cos() - sin_dec * latitude.to_radians().sin())
        / (cos_dec * latitude.to_radians().cos());
    if cos_h > 1.0 {
        return Err(true);
    }
    if cos_h < -1.0 {
        return Err(false);
    }
    let h = (if sunrise {
        360.0 - cos_h.acos().to_degrees()
    } else {
        cos_h.acos().to_degrees()
    }) / 15.0;
    let local_mean = h + ra - 0.06571 * t - 6.622;
    Ok((local_mean - lng_hour).rem_euclid(24.0))
}

fn civil_from_days(days_since_epoch: i64) -> (i64, u32, u32) {
    let z = days_since_epoch + 719_468;
    let era = if z >= 0 { z } else { z - 146_096 } / 146_097;
    let doe = (z - era * 146_097) as u32;
    let yoe = (doe - doe / 1460 + doe / 36524 - doe / 146096) / 365;
    let mut year = yoe as i64 + era * 400;
    let doy = doe - (365 * yoe + yoe / 4 - yoe / 100);
    let mp = (5 * doy + 2) / 153;
    let day = doy - (153 * mp + 2) / 5 + 1;
    let month = (mp as i32 + if mp < 10 { 3 } else { -9 }) as u32;
    year += i64::from(month <= 2);
    (year, month, day)
}

fn apply_named_color_schemes(data: &CompiledData, theme: &mut Value, diagnostics: &mut Vec<Value>) {
    for (name_field, palette, background, text) in [
        (
            "darkColorScheme",
            "dark",
            "darkSchemeBackgroundColor",
            "darkSchemeTextColor",
        ),
        (
            "lightColorScheme",
            "light",
            "lightSchemeBackgroundColor",
            "lightSchemeTextColor",
        ),
    ] {
        let name = theme[name_field].as_str().unwrap_or("Default");
        if name == "Default" {
            continue;
        }
        if let Some(scheme) = data.schemes[palette].get(name) {
            theme[background] = scheme["backgroundColor"].clone();
            theme[text] = scheme["textColor"].clone();
        } else {
            diagnostics.push(json!({"field":name_field,"message":format!("Unknown color scheme {name}; the effective Default palette was used.")}));
            theme[name_field] = json!("Default");
        }
    }
}

fn rewrite_compatibility_variables(css: &str) -> String {
    let mut result = css.to_owned();
    for (from, to) in [
        ("--darkreader-neutral-text-color", "--gribble-appearance-neutral-text"),
        (
            "--darkreader-neutral-background",
            "--gribble-appearance-neutral-background",
        ),
        (
            "--darkreader--neutral-background",
            "--gribble-appearance-neutral-background",
        ),
        ("--darkreader-neutral-text", "--gribble-appearance-neutral-text"),
        ("--darkreader-neutral-color", "--gribble-appearance-foreground"),
        (
            "--darkreader-selection-background",
            "--gribble-appearance-selection-background",
        ),
        ("--darkreader-selection-text", "--gribble-appearance-selection-text"),
    ] {
        result = result.replace(from, to);
    }
    // Dark Reader-generated per-site variables refer to an authored variable
    // that the native paint resolver already transforms.
    for prefix in ["--darkreader-bg--", "--darkreader-text--", "--darkreader-border--"] {
        let mut offset = 0;
        while let Some(found) = result[offset..].find(prefix) {
            let start = offset + found;
            let name_start = start + prefix.len();
            let end = result[name_start..]
                .find(|c: char| !(c.is_ascii_alphanumeric() || c == '-' || c == '_'))
                .map(|n| name_start + n)
                .unwrap_or(result.len());
            if end == name_start {
                offset = name_start;
                continue;
            }
            result.replace_range(start..end, &format!("--{}", &result[name_start..end]));
            offset = start
                + result[start..]
                    .find(|c: char| !(c.is_ascii_alphanumeric() || c == '-' || c == '_'))
                    .unwrap_or(result.len() - start);
            if offset >= result.len() {
                break;
            }
        }
    }
    result
}

type ColorMatrix = [[f64; 5]; 5];

fn identity_matrix() -> ColorMatrix {
    [
        [1.0, 0.0, 0.0, 0.0, 0.0],
        [0.0, 1.0, 0.0, 0.0, 0.0],
        [0.0, 0.0, 1.0, 0.0, 0.0],
        [0.0, 0.0, 0.0, 1.0, 0.0],
        [0.0, 0.0, 0.0, 0.0, 1.0],
    ]
}

fn multiply_matrix(left: ColorMatrix, right: ColorMatrix) -> ColorMatrix {
    let mut out = [[0.0; 5]; 5];
    for row in 0..5 {
        for col in 0..5 {
            for k in 0..5 {
                out[row][col] += left[row][k] * right[k][col];
            }
        }
    }
    out
}

fn filter_matrix(theme: &Value, include_mode: bool) -> ColorMatrix {
    let mut matrix = identity_matrix();
    let sepia = theme["sepia"].as_f64().unwrap_or(0.0) / 100.0;
    if sepia != 0.0 {
        matrix = multiply_matrix(
            matrix,
            [
                [
                    0.393 + 0.607 * (1.0 - sepia),
                    0.769 - 0.769 * (1.0 - sepia),
                    0.189 - 0.189 * (1.0 - sepia),
                    0.0,
                    0.0,
                ],
                [
                    0.349 - 0.349 * (1.0 - sepia),
                    0.686 + 0.314 * (1.0 - sepia),
                    0.168 - 0.168 * (1.0 - sepia),
                    0.0,
                    0.0,
                ],
                [
                    0.272 - 0.272 * (1.0 - sepia),
                    0.534 - 0.534 * (1.0 - sepia),
                    0.131 + 0.869 * (1.0 - sepia),
                    0.0,
                    0.0,
                ],
                [0.0, 0.0, 0.0, 1.0, 0.0],
                [0.0, 0.0, 0.0, 0.0, 1.0],
            ],
        );
    }
    let grayscale = theme["grayscale"].as_f64().unwrap_or(0.0) / 100.0;
    if grayscale != 0.0 {
        matrix = multiply_matrix(
            matrix,
            [
                [
                    0.2126 + 0.7874 * (1.0 - grayscale),
                    0.7152 - 0.7152 * (1.0 - grayscale),
                    0.0722 - 0.0722 * (1.0 - grayscale),
                    0.0,
                    0.0,
                ],
                [
                    0.2126 - 0.2126 * (1.0 - grayscale),
                    0.7152 + 0.2848 * (1.0 - grayscale),
                    0.0722 - 0.0722 * (1.0 - grayscale),
                    0.0,
                    0.0,
                ],
                [
                    0.2126 - 0.2126 * (1.0 - grayscale),
                    0.7152 - 0.7152 * (1.0 - grayscale),
                    0.0722 + 0.9278 * (1.0 - grayscale),
                    0.0,
                    0.0,
                ],
                [0.0, 0.0, 0.0, 1.0, 0.0],
                [0.0, 0.0, 0.0, 0.0, 1.0],
            ],
        );
    }
    let contrast = theme["contrast"].as_f64().unwrap_or(100.0) / 100.0;
    if contrast != 1.0 {
        let t = (1.0 - contrast) / 2.0;
        matrix = multiply_matrix(
            matrix,
            [
                [contrast, 0.0, 0.0, 0.0, t],
                [0.0, contrast, 0.0, 0.0, t],
                [0.0, 0.0, contrast, 0.0, t],
                [0.0, 0.0, 0.0, 1.0, 0.0],
                [0.0, 0.0, 0.0, 0.0, 1.0],
            ],
        );
    }
    let brightness = theme["brightness"].as_f64().unwrap_or(100.0) / 100.0;
    if brightness != 1.0 {
        matrix = multiply_matrix(
            matrix,
            [
                [brightness, 0.0, 0.0, 0.0, 0.0],
                [0.0, brightness, 0.0, 0.0, 0.0],
                [0.0, 0.0, brightness, 0.0, 0.0],
                [0.0, 0.0, 0.0, 1.0, 0.0],
                [0.0, 0.0, 0.0, 0.0, 1.0],
            ],
        );
    }
    if include_mode && theme["mode"].as_u64() == Some(1) {
        matrix = multiply_matrix(
            matrix,
            [
                [0.333, -0.667, -0.667, 0.0, 1.0],
                [-0.667, 0.333, -0.667, 0.0, 1.0],
                [-0.667, -0.667, 0.333, 0.0, 1.0],
                [0.0, 0.0, 0.0, 1.0, 0.0],
                [0.0, 0.0, 0.0, 0.0, 1.0],
            ],
        );
    }
    matrix
}

fn apply_matrix_color(color: [u8; 3], matrix: ColorMatrix) -> [u8; 3] {
    let input = [
        color[0] as f64 / 255.0,
        color[1] as f64 / 255.0,
        color[2] as f64 / 255.0,
        1.0,
        1.0,
    ];
    let mut output = [0u8; 3];
    for row in 0..3 {
        let value = (0..5).map(|col| matrix[row][col] * input[col]).sum::<f64>();
        output[row] = (value * 255.0).round().clamp(0.0, 255.0) as u8;
    }
    output
}

fn parse_hex_color(value: &str) -> Option<[u8; 3]> {
    let value = value.strip_prefix('#')?;
    if value.len() != 6 {
        return None;
    }
    Some([
        u8::from_str_radix(&value[0..2], 16).ok()?,
        u8::from_str_radix(&value[2..4], 16).ok()?,
        u8::from_str_radix(&value[4..6], 16).ok()?,
    ])
}

fn rgb_string(color: [u8; 3]) -> String {
    format!("rgb({}, {}, {})", color[0], color[1], color[2])
}

// The matrix coefficients, static palette values/mixes, text exclusions, and
// filter stylesheet structure below are adapted from Dark Reader 4.9.135
// (MIT; see PAGE_APPEARANCE_NOTICE.txt and the bundled LICENSE).
fn filter_value(theme: &Value) -> String {
    let mut filters = Vec::new();
    if theme["mode"].as_u64() == Some(1) {
        filters.push("invert(100%) hue-rotate(180deg)".to_owned());
    }
    for (field, name, default) in [
        ("brightness", "brightness", 100.0),
        ("contrast", "contrast", 100.0),
        ("grayscale", "grayscale", 0.0),
        ("sepia", "sepia", 0.0),
    ] {
        let value = theme[field].as_f64().unwrap_or(default);
        if value != default {
            filters.push(format!("{name}({value}%)"));
        }
    }
    filters.join(" ")
}

fn svg_filter_reference(matrix: ColorMatrix, role: &str) -> (String, Value) {
    // IDs are paint-resource cache keys, not authorization tokens. Hash the
    // exact f32 coefficients consumed by native painting so CSS references
    // change whenever their matrix changes.
    let coefficients = matrix[..4]
        .iter()
        .flat_map(|row| row.iter().map(|value| *value as f32))
        .collect::<Vec<_>>();
    let mut hash = 0xcbf29ce484222325u64;
    for coefficient in &coefficients {
        for byte in coefficient.to_bits().to_le_bytes() {
            hash ^= byte as u64;
            hash = hash.wrapping_mul(0x100000001b3);
        }
    }
    let id = format!("gribble-appearance-{role}-{hash:016x}");
    let values = coefficients.into_iter().map(|value| json!(value)).collect::<Vec<_>>();
    (id, Value::Array(values))
}

fn create_text_style(theme: &Value) -> String {
    let use_font = theme["useFont"].as_bool().unwrap_or(false);
    let stroke = theme["textStroke"].as_f64().unwrap_or(0.0);
    if !use_font && stroke <= 0.0 {
        return String::new();
    }
    let excluded = [
        "pre",
        "pre *",
        "code",
        "[aria-hidden=\"true\"]",
        "[class*=\"fa-\"]",
        ".fa",
        ".fab",
        ".fad",
        ".fal",
        ".far",
        ".fas",
        ".fass",
        ".fasr",
        ".fat",
        ".icofont",
        "[style*=\"font-\"]",
        "[class*=\"icon\"]",
        "[class*=\"Icon\"]",
        "[class*=\"symbol\"]",
        "[class*=\"Symbol\"]",
        ".glyphicon",
        "[class*=\"material-symbol\"]",
        "[class*=\"material-icon\"]",
        "mu",
        "[class*=\"mu-\"]",
        ".typcn",
        "[class*=\"vjs-\"]",
    ];
    let mut css = format!("*:not({}) {{\n", excluded.join(", "));
    if use_font {
        let font_family = theme["fontFamily"]
            .as_str()
            .filter(|font| !font.is_empty())
            .unwrap_or(DEFAULT_PAGE_FONT);
        let font_family = if font_family == DEFAULT_PAGE_FONT {
            "\"Comic Clank\", sans-serif"
        } else {
            font_family
        };
        css.push_str(&format!("  font-family: {font_family} !important;\n"));
    }
    if stroke > 0.0 {
        css.push_str(&format!(
            "  -webkit-text-stroke: {stroke}px !important;\n  text-stroke: {stroke}px !important;\n"
        ));
    }
    css.push('}');
    css
}

fn join_selectors(content: Option<&String>) -> String {
    content.map(|value| parse_array(value).join(",\n")).unwrap_or_default()
}

fn emit_rule(lines: &mut Vec<String>, selectors: &str, selector_suffix: &str, declaration: &str) {
    if selectors.trim().is_empty() {
        return;
    }
    lines.push(format!(
        "{selectors}{selector_suffix} {{\n  {declaration} !important;\n}}"
    ));
}

fn selectors_with_pseudo(selectors: &str, pseudo: &str) -> String {
    let mut chunks = Vec::new();
    let mut start = 0usize;
    let mut depth = 0i32;
    let mut quote = None;
    let mut escaped = false;
    for (index, c) in selectors.char_indices() {
        if escaped {
            escaped = false;
            continue;
        }
        if c == '\\' {
            escaped = true;
            continue;
        }
        if let Some(q) = quote {
            if c == q {
                quote = None;
            }
            continue;
        }
        if c == '\'' || c == '"' {
            quote = Some(c);
            continue;
        }
        match c {
            '(' | '[' => depth += 1,
            ')' | ']' => depth -= 1,
            ',' if depth == 0 => {
                chunks.push(format!("{}{pseudo}", selectors[start..index].trim()));
                start = index + 1;
            }
            _ => {}
        }
    }
    if start < selectors.len() {
        chunks.push(format!("{}{pseudo}", selectors[start..].trim()));
    }
    chunks.join(",\n")
}

fn css_filter_stylesheet(
    theme: &Value,
    is_top_frame: bool,
    reverse_fixes: &[SiteFix],
    custom_css: &str,
    svg: bool,
) -> String {
    let filter = if svg {
        "url(#gribble-svg-main-filter)".to_owned()
    } else {
        filter_value(theme)
    };
    let reverse = if svg {
        "url(#gribble-svg-reverse-filter)"
    } else {
        "invert(100%) hue-rotate(180deg)"
    };
    let mut lines = vec!["@media screen {".to_owned()];
    if is_top_frame && !filter.is_empty() {
        lines.push(format!(
            "html {{\n  -webkit-filter: {filter} !important;\n  filter: {filter} !important;\n}}"
        ));
    }
    if theme["mode"].as_u64() == Some(1) {
        let invert = reverse_fixes
            .iter()
            .filter_map(|fix| fix.commands.get("INVERT"))
            .map(|v| parse_array(v))
            .flatten()
            .collect::<Vec<_>>()
            .join(",\n");
        let no_invert = reverse_fixes
            .iter()
            .filter_map(|fix| fix.commands.get("NO INVERT"))
            .map(|v| parse_array(v))
            .flatten()
            .collect::<Vec<_>>()
            .join(",\n");
        let remove_bg = reverse_fixes
            .iter()
            .filter_map(|fix| fix.commands.get("REMOVE BG"))
            .map(|v| parse_array(v))
            .flatten()
            .collect::<Vec<_>>()
            .join(",\n");
        emit_rule(&mut lines, &invert, "", &format!("-webkit-filter: {reverse}"));
        emit_rule(&mut lines, &invert, "", &format!("filter: {reverse}"));
        emit_rule(&mut lines, &no_invert, "", "-webkit-filter: none");
        emit_rule(&mut lines, &no_invert, "", "filter: none");
        emit_rule(&mut lines, &remove_bg, "", "background: white");
    }
    if theme["useFont"].as_bool().unwrap_or(false) || theme["textStroke"].as_f64().unwrap_or(0.0) > 0.0 {
        lines.push(create_text_style(theme));
    }
    lines.push(
        ":fullscreen, :fullscreen * {\n  -webkit-filter: none !important;\n  filter: none !important;\n}".to_owned(),
    );
    if is_top_frame {
        lines.push("html {\n  background: #fff !important;\n}".to_owned());
    }
    if !custom_css.trim().is_empty() {
        lines.push(custom_css.to_owned());
    }
    lines.push("}".to_owned());
    lines.join("\n")
}

fn static_palette(theme: &Value) -> HashMap<&'static str, [u8; 4]> {
    let base = if theme["mode"].as_u64() == Some(1) {
        HashMap::from([
            ("neutralBg", [16, 20, 23, 255]),
            ("neutralText", [167, 158, 139, 255]),
            ("redBg", [64, 12, 32, 255]),
            ("redText", [247, 142, 102, 255]),
            ("greenBg", [32, 64, 48, 255]),
            ("greenText", [128, 204, 148, 255]),
            ("blueBg", [32, 48, 64, 255]),
            ("blueText", [128, 182, 204, 255]),
            ("fadeBg", [16, 20, 23, 128]),
            ("fadeText", [167, 158, 139, 128]),
        ])
    } else {
        HashMap::from([
            ("neutralBg", [255, 242, 228, 255]),
            ("neutralText", [0, 0, 0, 255]),
            ("redBg", [255, 85, 170, 255]),
            ("redText", [140, 14, 48, 255]),
            ("greenBg", [192, 255, 170, 255]),
            ("greenText", [0, 128, 0, 255]),
            ("blueBg", [173, 215, 229, 255]),
            ("blueText", [28, 16, 171, 255]),
            ("fadeBg", [0, 0, 0, 128]),
            ("fadeText", [0, 0, 0, 128]),
        ])
    };
    let matrix = filter_matrix(theme, false);
    base.into_iter()
        .map(|(key, color)| {
            let rgb = apply_matrix_color([color[0], color[1], color[2]], matrix);
            (key, [rgb[0], rgb[1], rgb[2], color[3]])
        })
        .collect()
}

fn color_string(color: [u8; 4]) -> String {
    if color[3] == 255 {
        rgb_string([color[0], color[1], color[2]])
    } else {
        let alpha = if color[3] == 128 { 0.5 } else { color[3] as f64 / 255.0 };
        format!("rgba({}, {}, {}, {:.3})", color[0], color[1], color[2], alpha)
    }
}

fn mix_color(left: [u8; 4], right: [u8; 3], t: f64) -> [u8; 4] {
    [
        (left[0] as f64 * (1.0 - t) + right[0] as f64 * t).round() as u8,
        (left[1] as f64 * (1.0 - t) + right[1] as f64 * t).round() as u8,
        (left[2] as f64 * (1.0 - t) + right[2] as f64 * t).round() as u8,
        left[3],
    ]
}

fn static_rule_css(theme: &Value, matches: &[SiteFix], custom_css: &str) -> String {
    let common = matches.iter().find(|fix| fix.patterns.iter().any(|p| p == "*"));
    let specific = matches
        .iter()
        .filter(|fix| !fix.patterns.iter().any(|p| p == "*"))
        .max_by_key(|fix| {
            fix.patterns
                .iter()
                .map(|p| p.chars().filter(|c| *c != '*').count())
                .max()
                .unwrap_or(0)
        });
    let Some(common) = common else {
        return custom_css.to_owned();
    };
    let common_disabled = specific.is_some_and(|fix| fix.commands.contains_key("NO COMMON"));
    let palette = static_palette(theme);
    let mut lines = Vec::new();
    let commands = [
        ("NEUTRAL BG", "neutralBg", "background-color", None, false),
        (
            "NEUTRAL BG ACTIVE",
            "neutralBg",
            "background-color",
            Some([255, 255, 255]),
            true,
        ),
        ("NEUTRAL TEXT", "neutralText", "color", None, false),
        (
            "NEUTRAL TEXT ACTIVE",
            "neutralText",
            "color",
            Some([255, 255, 255]),
            false,
        ),
        ("NEUTRAL BORDER", "neutralBorder", "border-color", None, false),
        ("RED BG", "redBg", "background-color", None, false),
        ("RED BG ACTIVE", "redBg", "background-color", Some([255, 0, 64]), true),
        ("RED TEXT", "redText", "color", None, false),
        ("RED TEXT ACTIVE", "redText", "color", Some([255, 255, 0]), false),
        ("RED BORDER", "redBorder", "border-color", None, false),
        ("GREEN BG", "greenBg", "background-color", None, false),
        (
            "GREEN BG ACTIVE",
            "greenBg",
            "background-color",
            Some([128, 255, 182]),
            true,
        ),
        ("GREEN TEXT", "greenText", "color", None, false),
        ("GREEN TEXT ACTIVE", "greenText", "color", Some([182, 255, 224]), false),
        ("GREEN BORDER", "greenBorder", "border-color", None, false),
        ("BLUE BG", "blueBg", "background-color", None, false),
        (
            "BLUE BG ACTIVE",
            "blueBg",
            "background-color",
            Some([0, 128, 255]),
            true,
        ),
        ("BLUE TEXT", "blueText", "color", None, false),
        ("BLUE TEXT ACTIVE", "blueText", "color", Some([182, 224, 255]), false),
        ("BLUE BORDER", "blueBorder", "border-color", None, false),
        ("FADE BG", "fadeBg", "background-color", None, false),
        ("FADE TEXT", "fadeText", "color", None, false),
    ];
    for fix in [(!common_disabled).then_some(common), specific].into_iter().flatten() {
        for (command, key, property, hover, is_background) in commands {
            let selectors = join_selectors(fix.commands.get(command));
            if selectors.is_empty() {
                continue;
            }
            let color = if key == "neutralBorder" {
                mix_color(
                    palette["neutralBg"],
                    palette["neutralText"][..3].try_into().unwrap(),
                    0.5,
                )
            } else if key == "redBorder" {
                mix_color(palette["redBg"], palette["redText"][..3].try_into().unwrap(), 0.5)
            } else if key == "greenBorder" {
                mix_color(palette["greenBg"], palette["greenText"][..3].try_into().unwrap(), 0.5)
            } else if key == "blueBorder" {
                mix_color(palette["blueBg"], palette["blueText"][..3].try_into().unwrap(), 0.5)
            } else {
                palette[key]
            };
            emit_rule(
                &mut lines,
                &selectors,
                "",
                &format!("{property}: {}", color_string(color)),
            );
            if let Some(hover_color) = hover {
                let hover_value = if is_background {
                    mix_color(color, hover_color, 0.075)
                } else {
                    mix_color(color, hover_color, 0.25)
                };
                let active_value = if is_background {
                    mix_color(color, hover_color, 0.1)
                } else {
                    mix_color(color, hover_color, 0.5)
                };
                emit_rule(
                    &mut lines,
                    &selectors_with_pseudo(&selectors, ":hover"),
                    "",
                    &format!("{property}: {}", color_string(hover_value)),
                );
                let active_selectors = format!(
                    "{},\n{}",
                    selectors_with_pseudo(&selectors, ":active"),
                    selectors_with_pseudo(&selectors, ":focus")
                );
                emit_rule(
                    &mut lines,
                    &active_selectors,
                    "",
                    &format!("{property}: {}", color_string(active_value)),
                );
            }
        }
        let selectors = join_selectors(fix.commands.get("TRANSPARENT BG"));
        emit_rule(&mut lines, &selectors, "", "background-color: transparent");
        let selectors = join_selectors(fix.commands.get("NO IMAGE"));
        emit_rule(&mut lines, &selectors, "", "background-image: none");
        let selectors = join_selectors(fix.commands.get("INVERT"));
        emit_rule(&mut lines, &selectors, "", "filter: invert(100%) hue-rotate(180deg)");
    }
    if theme["useFont"].as_bool().unwrap_or(false) || theme["textStroke"].as_f64().unwrap_or(0.0) > 0.0 {
        lines.push(create_text_style(theme));
    }
    if !custom_css.trim().is_empty() {
        lines.push(custom_css.to_owned());
    }
    lines.join("\n")
}

fn rgb_to_hsl(color: [u8; 3]) -> (f64, f64, f64) {
    let [r, g, b] = color.map(|channel| channel as f64 / 255.0);
    let maximum = r.max(g).max(b);
    let minimum = r.min(g).min(b);
    let lightness = (maximum + minimum) / 2.0;
    let delta = maximum - minimum;
    if delta == 0.0 {
        return (0.0, 0.0, lightness);
    }
    let saturation = delta / (1.0 - (2.0 * lightness - 1.0).abs());
    let hue = if maximum == r {
        ((g - b) / delta).rem_euclid(6.0)
    } else if maximum == g {
        (b - r) / delta + 2.0
    } else {
        (r - g) / delta + 4.0
    } * 60.0;
    (hue, saturation, lightness)
}

fn theme_control_css(theme: &Value) -> String {
    let mut lines = Vec::new();
    let selection = theme["selectionColor"].as_str().unwrap_or("auto");
    if selection != "" {
        let (background, foreground) = if selection == "auto" {
            ("#0060d4".to_owned(), "#ffffff".to_owned())
        } else {
            let foreground = parse_hex_color(selection)
                .map(|rgb| {
                    let luma = (rgb[0] as f64 * 0.299 + rgb[1] as f64 * 0.587 + rgb[2] as f64 * 0.114) / 255.0;
                    if luma < 0.5 { "#ffffff" } else { "#000000" }
                })
                .unwrap_or("#ffffff");
            (selection.to_owned(), foreground.to_owned())
        };
        lines.push(format!(
            "::selection {{\n  background-color: {background} !important;\n  color: {foreground} !important;\n}}"
        ));
    }
    let scrollbar = theme["scrollbarColor"].as_str().unwrap_or("");
    if scrollbar != "" {
        let (thumb, track) = if scrollbar == "auto" {
            ("#b0b0b0".to_owned(), "#f1f1f1".to_owned())
        } else {
            let track = parse_hex_color(scrollbar)
                .map(|color| {
                    let (hue, saturation, lightness) = rgb_to_hsl(color);
                    format!(
                        "hsl({hue:.2}, {:.2}%, {:.2}%)",
                        saturation * 100.0,
                        (lightness * 100.0 - 40.0).clamp(0.0, 100.0)
                    )
                })
                .unwrap_or_else(|| scrollbar.to_owned());
            (scrollbar.to_owned(), track)
        };
        lines.push(format!("* {{\n  scrollbar-color: {thumb} {track} !important;\n}}"));
    }
    lines.join("\n")
}

fn evaluate(request: &Value) -> Result<Value, String> {
    let (options, mut diagnostics) = normalize_options(request.get("options").ok_or("evaluate requires options")?)?;
    let data_id = field_string(request, "dataId").ok_or("evaluate requires dataId")?;
    let data = {
        let cache = cache().lock().unwrap_or_else(|e| e.into_inner());
        cache
            .iter()
            .find(|data| data.id == data_id)
            .cloned()
            .ok_or("Compatibility data revision is not loaded")?
    };
    let local_data = local_fix_data(&options["localFixes"])?;
    let url = field_string(request, "url").ok_or("evaluate requires url")?;
    if url.len() > 8192 {
        return Err("Evaluation URL exceeds 8192 bytes".into());
    }
    let is_top_frame = request
        .get("isTopFrame")
        .and_then(Value::as_bool)
        .ok_or("evaluate requires isTopFrame")?;
    let parsed = basic_parse(url, BasicParseOptions::new()).ok_or("Evaluation URL is invalid")?;
    let scheme = parsed.scheme();
    if !["http", "https", "file", "about"].contains(&scheme) {
        return Err("Evaluation URL scheme is unsupported".into());
    }
    let url = parsed.serialize(ExcludeFragment::Yes).to_owned();
    let site_url = field_string(request, "topURL").unwrap_or(&url);
    if site_url.len() > 8192 {
        return Err("topURL exceeds 8192 bytes".into());
    }
    let site_url_parsed = basic_parse(site_url, BasicParseOptions::new()).ok_or("topURL is invalid")?;
    let site_url = site_url_parsed.serialize(ExcludeFragment::Yes).to_owned();
    let top_scheme = site_url_parsed.scheme();
    let inherits_top_policy = !is_top_frame
        && scheme == "about"
        && matches!(url.as_str(), "about:blank" | "about:srcdoc")
        && (matches!(top_scheme, "http" | "https")
            || (top_scheme == "file" && options["enableForFilePages"].as_bool().unwrap_or(false)));
    // A site profile takes priority over a preset, with the first match in each list winning.
    // Keep the indices so settings can explain the selection without repeating URL matching.
    let selection = [("customThemes", "url"), ("presets", "urls")]
        .into_iter()
        .find_map(|(group, field)| {
            options[group].as_array()?.iter().enumerate().find_map(|(index, row)| {
                let pattern = row[field]
                    .as_array()?
                    .iter()
                    .position(|value| value.as_str().is_some_and(|pattern| pattern_match(&site_url, pattern)))?;
                Some((group, index, pattern))
            })
        });
    let mut theme = match selection {
        Some((group, index, _)) => options[group][index]["theme"].clone(),
        None => options["theme"].clone(),
    };
    apply_named_color_schemes(&data, &mut theme, &mut diagnostics);
    let enabled_by_default = options["enabledByDefault"].as_bool().unwrap_or(true);
    let explicit = match request.get("hostOverride") {
        None | Some(Value::Null) => None,
        Some(Value::Bool(value)) => Some(*value),
        Some(_) => return Err("hostOverride must be boolean".into()),
    };
    let requested_enabled = request
        .get("enabled")
        .and_then(Value::as_bool)
        .ok_or("evaluate requires enabled")?;
    let mut global_active = requested_enabled;
    let mut reason = if explicit.is_some() {
        "explicit-host-choice"
    } else {
        "default"
    };
    // Automation adjusts the global baseline first. Site lists, dark-site
    // detection, and protected-document checks are final policy gates below.
    if explicit.is_none() {
        let local_minutes = request
            .get("localMinutes")
            .and_then(Value::as_u64)
            .ok_or("evaluate requires localMinutes")?;
        if local_minutes > 1439 {
            return Err("localMinutes must be 0 through 1439".into());
        }
        let timezone_offset = request
            .get("timezoneOffsetMinutes")
            .and_then(Value::as_i64)
            .ok_or("evaluate requires timezoneOffsetMinutes")?;
        if !(-840..=840).contains(&timezone_offset) {
            return Err("timezoneOffsetMinutes is out of range".into());
        }
        apply_clock(
            &options["automation"],
            &options["time"],
            &options["location"],
            request.get("systemDark").and_then(Value::as_bool).unwrap_or(false),
            local_minutes,
            request
                .get("utcMillis")
                .and_then(Value::as_u64)
                .ok_or("evaluate requires utcMillis")?,
            timezone_offset,
            &mut global_active,
            &mut theme,
            &mut diagnostics,
        )?;
        if options["automation"]["enabled"].as_bool().unwrap_or(false)
            && options["automation"]["mode"].as_str() != Some("none")
        {
            reason = "automation";
        }
    }
    let mut enabled = explicit.unwrap_or(global_active && enabled_by_default);
    let enabled_for_match = explicit.is_none()
        && global_active
        && list_matches(&site_url, &normalize_patterns(options.get("enabledFor"), "enabledFor")?);
    if explicit.is_none() {
        if enabled_for_match {
            enabled = true;
            reason = "enabled-for-site";
        } else if list_matches(
            &site_url,
            &normalize_patterns(options.get("disabledFor"), "disabledFor")?,
        ) {
            enabled = false;
            reason = "disabled-for-site";
        }
    }
    let is_pdf = request.get("isPDF").and_then(Value::as_bool).unwrap_or(false);
    let pdf_appearance_enabled = is_pdf && options["enableForPDF"].as_bool().unwrap_or(true);
    let keep_native_dark = options["detectDarkTheme"].as_bool().unwrap_or(false);
    let check_dark_site = enabled && explicit.is_none() && !enabled_for_match && !pdf_appearance_enabled;
    if check_dark_site {
        let custom_dark_site = local_data
            .as_ref()
            .is_some_and(|local| local.dark_sites.iter().any(|pattern| pattern_match(&site_url, pattern)));
        if custom_dark_site
            || (keep_native_dark && data.dark_sites.iter().any(|pattern| pattern_match(&site_url, pattern)))
        {
            enabled = false;
            reason = "site-already-dark";
        } else if keep_native_dark
            && request
                .get("detectedDarkTheme")
                .and_then(Value::as_bool)
                .unwrap_or(false)
        {
            enabled = false;
            reason = "native-dark-theme-detected";
        }
    }
    if is_pdf && !options["enableForPDF"].as_bool().unwrap_or(true) {
        enabled = false;
        reason = "pdf-disabled";
    }
    if scheme == "file" && !options["enableForFilePages"].as_bool().unwrap_or(false) {
        enabled = false;
        reason = "file-pages-disabled";
    }
    if scheme == "about" && !inherits_top_policy {
        enabled = false;
        reason = "protected-page";
    }
    let engine = theme["engine"].as_str().unwrap_or("dynamicTheme");
    let needs_detector_hints = keep_native_dark && check_dark_site && enabled;
    let mut dynamic_matches = Vec::new();
    let mut inversion_matches = Vec::new();
    let mut static_matches = Vec::new();
    let mut detector_matches = Vec::new();
    for source in std::iter::once(&data).chain(local_data.iter()) {
        match engine {
            "dynamicTheme" => dynamic_matches.extend(relevant_fixes(source, &source.dynamic, &url)),
            "cssFilter" | "svgFilter" => inversion_matches.extend(relevant_fixes(source, &source.inversion, &url)),
            "staticTheme" => static_matches.extend(matching_fixes(source, &source.static_theme, &url)),
            _ => return Err("Unsupported appearance engine".into()),
        }
        if needs_detector_hints {
            detector_matches.extend(matching_fixes(source, &source.detector, &url));
        }
    }
    let user_stylesheet = theme.get("stylesheet").and_then(Value::as_str).unwrap_or("");
    let fix_css = |fixes: &[SiteFix]| {
        fixes
            .iter()
            .filter_map(|fix| fix.commands.get("CSS"))
            .map(String::as_str)
            .collect::<Vec<_>>()
            .join("\n")
    };
    let custom_css = user_stylesheet.trim();
    let mut css = match engine {
        "dynamicTheme" => {
            let mut chunks = vec![fix_css(&dynamic_matches)];
            if !custom_css.is_empty() {
                chunks.push(custom_css.to_owned());
            }
            let mut output = chunks
                .into_iter()
                .filter(|chunk| !chunk.is_empty())
                .collect::<Vec<_>>()
                .join("\n");
            if theme["useFont"].as_bool().unwrap_or(false) || theme["textStroke"].as_f64().unwrap_or(0.0) > 0.0 {
                output.push('\n');
                output.push_str(&create_text_style(&theme));
            }
            output
        }
        "staticTheme" => {
            if !custom_css.is_empty() {
                custom_css.to_owned()
            } else {
                static_rule_css(&theme, &static_matches, "")
            }
        }
        "cssFilter" | "svgFilter" => {
            let compat_css = if theme["mode"].as_u64() == Some(1) {
                fix_css(&inversion_matches)
            } else {
                String::new()
            };
            let custom = [compat_css.as_str(), custom_css]
                .into_iter()
                .filter(|value| !value.is_empty())
                .collect::<Vec<_>>()
                .join("\n");
            css_filter_stylesheet(&theme, is_top_frame, &inversion_matches, &custom, engine == "svgFilter")
        }
        _ => return Err("Unsupported appearance engine".into()),
    };
    let controls_css = if engine == "dynamicTheme" {
        theme_control_css(&theme)
    } else {
        String::new()
    };
    if !controls_css.is_empty() {
        css.push('\n');
        css.push_str(&controls_css);
    }
    // Native paint transforms authored colors; strip the extension interpolation wrapper.
    css = rewrite_compatibility_variables(&strip_color_wrappers(&css));
    if css.len() > MAX_CSS {
        return Err("Generated appearance stylesheet exceeds 128 KiB".into());
    }
    if !css.is_empty() && !css.ends_with('\n') {
        css.push('\n');
    }
    // Dynamic native painting consumes only dynamic-theme rules. Inversion
    // engine commands are already emitted by their stylesheet generators.
    let (invert, no_invert, ignore_inline, ignore_images, ignore_css_url) = if engine == "dynamicTheme" {
        collect_dynamic_selector_lists(&dynamic_matches)
    } else {
        (Vec::new(), Vec::new(), Vec::new(), Vec::new(), Vec::new())
    };
    let svg_filters = if enabled && engine == "svgFilter" {
        let (main_id, main_matrix) = svg_filter_reference(filter_matrix(&theme, true), "main");
        let (reverse_id, reverse_matrix) = svg_filter_reference(
            [
                [0.333, -0.667, -0.667, 0.0, 1.0],
                [-0.667, 0.333, -0.667, 0.0, 1.0],
                [-0.667, -0.667, 0.333, 0.0, 1.0],
                [0.0, 0.0, 0.0, 1.0, 0.0],
                [0.0, 0.0, 0.0, 0.0, 1.0],
            ],
            "reverse",
        );
        json!([
            {"id":main_id,"matrix":main_matrix},
            {"id":reverse_id,"matrix":reverse_matrix}
        ])
    } else {
        json!([])
    };
    if engine == "svgFilter" {
        css = css.replace(
            "#gribble-svg-main-filter",
            &format!("#{}", svg_filters[0]["id"].as_str().unwrap_or("")),
        );
        css = css.replace(
            "#gribble-svg-reverse-filter",
            &format!("#{}", svg_filters[1]["id"].as_str().unwrap_or("")),
        );
    }
    let detector_hints = detector_matches
        .iter()
        .map(|fix| {
            let mut hint = Map::new();
            hint.insert("url".into(), json!(fix.patterns));
            for (command, key) in [
                ("TARGET", "target"),
                ("MATCH", "match"),
                ("NO DARK THEME", "noDarkTheme"),
                ("SYSTEM THEME", "systemTheme"),
                ("IFRAME", "iframe"),
            ] {
                if let Some(value) = fix.commands.get(command) {
                    if key == "target" {
                        hint.insert(key.into(), json!(value));
                    } else if key == "noDarkTheme" || key == "systemTheme" {
                        hint.insert(key.into(), json!(true));
                    } else {
                        hint.insert(key.into(), json!(parse_array(value)));
                    }
                }
            }
            Value::Object(hint)
        })
        .collect::<Vec<_>>();
    if !enabled {
        css.clear();
    }
    let mut result = json!({"ok":true,"enabled":enabled,"reason":reason,"engine":theme["engine"],"theme":theme,"stylesheet":css,"svgFilters":svg_filters,"invert":invert,"noInvert":no_invert,"ignoreInlineStyle":ignore_inline,"ignoreImageAnalysis":ignore_images,"ignoreCSSURL":ignore_css_url,"detectorHints":detector_hints,"shouldDetectDarkTheme":needs_detector_hints,"diagnostics":diagnostics,"dataId":data.id,"isTopFrame":is_top_frame});
    // Keep reading surfaces separate from downloaded fixes. The client knows
    // whether it actually installed a backdrop (including a window-owned one).
    if enabled && is_top_frame {
        result["panelCSS"] = json!(include_str!("website_panels.css"));
    }
    if request.get("includeThemeSource").and_then(Value::as_bool) == Some(true) {
        result["themeSource"] = match selection {
            Some((group, index, pattern)) => json!({"group":group,"index":index,"pattern":pattern}),
            None => json!({"group":"theme"}),
        };
    }
    Ok(result)
}

fn collect_dynamic_selector_lists(
    dynamic: &[SiteFix],
) -> (Vec<String>, Vec<String>, Vec<String>, Vec<String>, Vec<String>) {
    let mut invert = Vec::new();
    let no_invert = Vec::new();
    let mut inline = Vec::new();
    let mut images = Vec::new();
    let mut css_urls = Vec::new();
    for fix in dynamic {
        for (command, out) in [
            ("INVERT", &mut invert),
            ("IGNORE INLINE STYLE", &mut inline),
            ("IGNORE IMAGE ANALYSIS", &mut images),
            ("IGNORE CSS URL", &mut css_urls),
        ] {
            if let Some(value) = fix.commands.get(command) {
                out.extend(parse_array(value));
            }
        }
    }
    (
        dedup(invert),
        dedup(no_invert),
        dedup(inline),
        dedup(images),
        dedup(css_urls),
    )
}

fn dedup(values: Vec<String>) -> Vec<String> {
    let mut seen = std::collections::HashSet::new();
    values.into_iter().filter(|value| seen.insert(value.clone())).collect()
}

fn strip_color_wrappers(css: &str) -> String {
    let mut out = String::with_capacity(css.len());
    let mut rest = css;
    while let Some(start) = rest.find("${") {
        out.push_str(&rest[..start]);
        if let Some(end) = rest[start + 2..].find('}') {
            out.push_str(&rest[start + 2..start + 2 + end]);
            rest = &rest[start + 3 + end..];
        } else {
            out.push_str(&rest[start..]);
            return out;
        }
    }
    out.push_str(rest);
    out
}

fn load_data(request: &Value) -> Result<Value, String> {
    let files = request
        .get("files")
        .and_then(Value::as_object)
        .ok_or("loadData requires a files object")?;
    if files.len() != DATA_FILES.len() {
        return Err("loadData requires exactly the six supported files".into());
    }
    let mut owned = HashMap::new();
    for name in DATA_FILES {
        let text = files
            .get(name)
            .and_then(Value::as_str)
            .ok_or_else(|| format!("{name} must be text"))?;
        if text.len() > MAX_FILE {
            return Err(format!("{name} exceeds 2 MiB"));
        }
        owned.insert(name.to_owned(), text.to_owned());
    }
    let data = compile_data(owned)?;
    Ok(json!({"ok":true,"dataId":data.id,"schemes":data.schemes,"counts":data.counts,"diagnostics":[]}))
}

fn normalize_site_overrides(value: Option<&Value>) -> Result<Value, String> {
    let Some(value) = value else {
        return Ok(json!({}));
    };
    let object = value.as_object().ok_or("siteOverrides must be an object")?;
    if object.len() > 512 {
        return Err("siteOverrides exceeds 512 entries".into());
    }
    let mut normalized = Map::new();
    for (host, enabled) in object {
        if host.is_empty() || host.len() > 2048 || host.chars().any(char::is_control) {
            return Err("siteOverrides contains an invalid host key".into());
        }
        validate_pattern(host).map_err(|_| format!("siteOverrides host pattern is invalid: {host}"))?;
        let enabled = enabled
            .as_bool()
            .ok_or_else(|| format!("siteOverrides[{host}] must be boolean"))?;
        normalized.insert(host.to_ascii_lowercase(), json!(enabled));
    }
    Ok(Value::Object(normalized))
}

fn import_settings(request: &Value) -> Result<Value, String> {
    let text = field_string(request, "text").ok_or("import requires text")?;
    if text.len() > MAX_REQUEST {
        return Err("Import text exceeds 8 MiB".into());
    }
    let imported: Value = serde_json::from_str(text).map_err(|_| "Import must be valid JSON")?;
    let object = imported.as_object().ok_or("Import root must be an object")?;
    let is_native = object.get("format").and_then(Value::as_str) == Some("gribble-force-dark");
    if let Some(format) = object.get("format").and_then(Value::as_str) {
        if format != "gribble-force-dark" {
            return Err("Unsupported Force Dark export format".into());
        }
    }
    if is_native && object.get("version").and_then(Value::as_u64) != Some(1) {
        return Err("Unsupported Gribble Force Dark export version".into());
    }
    let raw_options = if is_native {
        object.get("options").ok_or("Native export is missing options")?
    } else {
        &imported
    };
    if !is_native
        && ![
            "theme",
            "enabledByDefault",
            "enabledFor",
            "disabledFor",
            "customThemes",
            "presets",
            "automation",
            "time",
            "location",
            "localFixes",
        ]
        .iter()
        .any(|key| raw_options.get(*key).is_some())
    {
        return Err("JSON does not contain recognized Dark Reader settings".into());
    }
    let (options, diagnostics) = normalize_options(raw_options)?;
    let enabled = object
        .get("enabled")
        .map(|value| value.as_bool().ok_or("enabled must be boolean"))
        .transpose()?;
    let site_overrides = normalize_site_overrides(object.get("siteOverrides"))?;
    let supported = [
        "version",
        "schemeVersion",
        "format",
        "enabled",
        "options",
        "theme",
        "enabledByDefault",
        "enabledFor",
        "disabledFor",
        "detectDarkTheme",
        "enableForPDF",
        "enableForFilePages",
        "presets",
        "customThemes",
        "automation",
        "time",
        "location",
        "changeBrowserTheme",
        "updates",
        "localFixes",
        "siteOverrides",
    ];
    let mut diagnostics = diagnostics;
    for key in object.keys().filter(|key| !supported.contains(&key.as_str())).take(32) {
        let field = key.chars().take(128).collect::<String>();
        diagnostics.push(json!({"field":field,"message":"This addon-specific field is not used by native Force Dark and was ignored."}));
    }
    if let Some(theme) = raw_options.get("theme").and_then(Value::as_object) {
        let supported_theme = [
            "mode",
            "brightness",
            "contrast",
            "grayscale",
            "sepia",
            "useFont",
            "fontFamily",
            "textStroke",
            "engine",
            "stylesheet",
            "darkSchemeBackgroundColor",
            "darkSchemeTextColor",
            "lightSchemeBackgroundColor",
            "lightSchemeTextColor",
            "useBrowserBackground",
            "scrollbarColor",
            "selectionColor",
            "styleSystemControls",
            "lightColorScheme",
            "darkColorScheme",
            "immediateModify",
        ];
        for key in theme
            .keys()
            .filter(|key| !supported_theme.contains(&key.as_str()))
            .take(32)
        {
            let field = key.chars().take(128).collect::<String>();
            diagnostics.push(
                json!({"field":format!("theme.{field}"),"message":"This addon-only theme field was not imported."}),
            );
        }
    }
    for (collection_name, allowed_fields) in [
        ("presets", ["id", "name", "urls", "theme", "presetId"].as_slice()),
        ("customThemes", ["url", "theme", "presetId"].as_slice()),
    ] {
        if let Some(entries) = raw_options.get(collection_name).and_then(Value::as_array) {
            for (index, entry) in entries.iter().enumerate() {
                if let Some(entry) = entry.as_object() {
                    for key in entry
                        .keys()
                        .filter(|key| !allowed_fields.contains(&key.as_str()))
                        .take(8)
                    {
                        let field = key.chars().take(96).collect::<String>();
                        diagnostics.push(json!({"field":format!("{collection_name}[{index}].{field}"),"message":"This addon-only profile field was not imported."}));
                    }
                }
            }
        }
    }
    diagnostics.truncate(128);
    let mut result = Map::new();
    result.insert("options".into(), options);
    result.insert("siteOverrides".into(), site_overrides);
    result.insert("diagnostics".into(), json!(diagnostics));
    if let Some(enabled) = enabled {
        result.insert("enabled".into(), json!(enabled));
    }
    Ok(Value::Object(result))
}

fn export_settings(request: &Value) -> Result<Value, String> {
    let (options, mut diagnostics) = normalize_options(request.get("options").ok_or("export requires options")?)?;
    let enabled = request
        .get("enabled")
        .and_then(Value::as_bool)
        .ok_or("export requires enabled boolean")?;
    let site_overrides = normalize_site_overrides(request.get("siteOverrides"))?;
    let exported = json!({"format":"gribble-force-dark","version":1,"enabled":enabled,"options":options,"siteOverrides":site_overrides});
    let text = serde_json::to_string_pretty(&exported).map_err(|_| "Could not serialize Force Dark settings")?;
    if text.len() > MAX_REQUEST {
        return Err("Export exceeds 8 MiB".into());
    }
    diagnostics.shrink_to_fit();
    Ok(json!({"text":text,"diagnostics":diagnostics}))
}

fn evaluate_automation(request: &Value) -> Result<Value, String> {
    let (options, mut diagnostics) = normalize_options(request.get("options").ok_or("automation requires options")?)?;
    let system_dark = request
        .get("systemDark")
        .and_then(Value::as_bool)
        .ok_or("automation requires systemDark boolean")?;
    let local_minutes = request
        .get("localMinutes")
        .and_then(Value::as_u64)
        .ok_or("automation requires localMinutes")?;
    if local_minutes > 1439 {
        return Err("localMinutes must be 0 through 1439".into());
    }
    let utc_millis = request
        .get("utcMillis")
        .and_then(Value::as_u64)
        .ok_or("automation requires utcMillis")?;
    let timezone_offset = request
        .get("timezoneOffsetMinutes")
        .and_then(Value::as_i64)
        .ok_or("automation requires timezoneOffsetMinutes")?;
    if !(-840..=840).contains(&timezone_offset) {
        return Err("timezoneOffsetMinutes is out of range".into());
    }
    let active = clock_active(
        &options["automation"],
        &options["time"],
        &options["location"],
        system_dark,
        local_minutes,
        utc_millis,
        timezone_offset,
        &mut diagnostics,
    )?;
    let mode = active
        .map(|value| u64::from(value))
        .unwrap_or_else(|| options["theme"]["mode"].as_u64().unwrap_or(1));
    Ok(json!({"active":active,"mode":mode,"diagnostics":diagnostics}))
}

pub fn process(input: &[u8]) -> Vec<u8> {
    if input.len() > MAX_REQUEST {
        return err("Appearance request exceeds 8 MiB").to_string().into_bytes();
    }
    let parsed = match serde_json::from_slice::<Value>(input) {
        Ok(value) => value,
        Err(_) => return err("Appearance request is not valid JSON").to_string().into_bytes(),
    };
    let result = match field_string(&parsed, "operation") {
        Some("defaults") => success(Map::from_iter([("options".into(), defaults())])),
        Some("normalize") => match normalize_options(parsed.get("options").unwrap_or(&Value::Null)) {
            Ok((options, diagnostics)) => success(Map::from_iter([
                ("options".into(), options),
                ("diagnostics".into(), json!(diagnostics)),
            ])),
            Err(message) => err(message),
        },
        Some("loadData") => load_data(&parsed).unwrap_or_else(err),
        Some("evaluate") => evaluate(&parsed).unwrap_or_else(err),
        Some("import") => import_settings(&parsed)
            .map_err(|e| e.to_owned())
            .map(|mut value| {
                if let Value::Object(ref mut object) = value {
                    object.insert("ok".into(), json!(true));
                }
                value
            })
            .unwrap_or_else(err),
        Some("export") => export_settings(&parsed)
            .map(|mut value| {
                if let Value::Object(ref mut object) = value {
                    object.insert("ok".into(), json!(true));
                }
                value
            })
            .unwrap_or_else(err),
        Some("automation") => evaluate_automation(&parsed)
            .map(|mut value| {
                if let Value::Object(ref mut object) = value {
                    object.insert("ok".into(), json!(true));
                }
                value
            })
            .unwrap_or_else(err),
        _ => err("Unknown appearance operation"),
    };
    let output = result.to_string();
    if output.len() > MAX_REQUEST {
        return err("Appearance response exceeds 8 MiB").to_string().into_bytes();
    }
    output.into_bytes()
}

#[cfg(test)]
mod tests {
    use super::*;

    static EVALUATE_TEST_LOCK: Mutex<()> = Mutex::new(());

    fn sample_files() -> HashMap<String, String> {
        HashMap::from([
            ("dark-sites.config".into(),"dark.example".into()),
            ("detector-hints.config".into(),"example.com\n\nNO DARK THEME\n".into()),
            ("dynamic-theme-fixes.config".into(),"*\n\nCSS\nbody { color: ${#fff}; }\n\nINVERT\nimg.logo\n\nIGNORE IMAGE ANALYSIS\nimg.photograph\n\n====================\n\nexample.com\n\nCSS\n.broad-dynamic { color: red; }\n\nINVERT\nimg.broad\n\n====================\n\nwww.example.com\n\nCSS\n.specific-dynamic { color: blue; }\n\nINVERT\nimg.specific".into()),
            ("inversion-fixes.config".into(),"*\n\nCSS\n.from-common-inversion { color: red; }\n\nNO INVERT\nimg.common\n\n====================\n\nexample.com\n\nCSS\n.from-broad-inversion { color: green; }\n\nNO INVERT\nimg.broad\n\n====================\n\nwww.example.com\n\nCSS\n.from-specific-inversion { color: blue; }\n\nNO INVERT\nimg.specific".into()),
            ("static-themes.config".into(),"*\n\nNO COMMON\n".into()),
            ("color-schemes.drconf".into(),"Default\n\nDARK\nbackground: #000000\ntext: #ffffff\n\nLIGHT\nbackground: #ffffff\ntext: #000000\n".into()),
        ])
    }

    #[test]
    fn normalizes_defaults_and_rejects_nonfinite_or_invalid_ranges() {
        let (normalized, diagnostics) = normalize_options(&json!({"theme":{"brightness":125.5}})).unwrap();
        assert_eq!(normalized["theme"]["brightness"], json!(125.5));
        assert_eq!(normalized["theme"]["lightSchemeBackgroundColor"], json!(DEFAULT_LIGHT_BACKGROUND));
        assert_eq!(normalized["theme"]["useBrowserBackground"], json!(false));
        assert!(diagnostics.is_empty());
        assert!(normalize_options(&json!({"theme":{"brightness":201}})).is_err());
        assert!(normalize_options(&json!({"theme":{"contrast":"NaN"}})).is_err());

        let multiline = normalize_options(&json!({"theme":{"stylesheet":".sample {\n  color: #fff;\n}"}}))
            .unwrap()
            .0;
        assert_eq!(multiline["theme"]["stylesheet"], json!(".sample {\n  color: #fff;\n}"));
        assert!(
            normalize_options(&json!({"theme":{"stylesheet":"@import url(https://example.test/theme.css);"}})).is_err()
        );
        assert!(
            normalize_options(&json!({"theme":{"stylesheet":"@\\69mport url(https://example.test/theme.css);"}}))
                .is_err(),
            "CSS escapes must not bypass import validation"
        );
        assert!(
            normalize_options(&json!({"theme":{"stylesheet":".sample::before { content: '@import'; }"}})).is_ok(),
            "an @import string literal is not an import rule"
        );
        assert!(
            normalize_options(&json!({"theme":{"stylesheet":".foo\\@import { color: red; }"}})).is_ok(),
            "an escaped at-sign in a selector is not an import rule"
        );
        assert!(normalize_options(&json!({"theme":{"lightSchemeBackgroundColor":""}})).is_err());
        let shorthand = normalize_options(&json!({"theme":{"lightSchemeBackgroundColor":"#AbC"}}))
            .unwrap()
            .0;
        assert_eq!(shorthand["theme"]["lightSchemeBackgroundColor"], json!("#aabbcc"));
        for invalid in [
            json!({"automation":[]} ),
            json!({"time":"18:00"}),
            json!({"location":false}),
            json!({"updates":7}),
            json!({"updates":{"intervalDays":"7"}}),
            json!({"updates":{"intervalDays":31}}),
        ] {
            assert!(normalize_options(&invalid).is_err(), "must reject {invalid}");
        }
    }

    #[test]
    fn custom_profiles_and_global_presets_use_native_shapes() {
        let (options, _) = normalize_options(&json!({
            "presets":[{"id":"global","name":"Global","urls":[],"theme":{"brightness":95}}],
            "customThemes":[{"url":["example.com"],"theme":{"contrast":110}}]
        }))
        .unwrap();
        assert_eq!(options["presets"][0]["urls"], json!([]));
        assert_eq!(options["customThemes"][0]["url"], json!(["example.com"]));
        assert!(options["customThemes"][0].get("name").is_none());
        assert!(normalize_options(&json!({"customThemes":[{"url":[],"theme":{}}]})).is_err());
    }

    #[test]
    fn theme_source_follows_the_top_url_and_matching_order() {
        let data = compile_data(sample_files()).unwrap();
        let mut request = json!({
            "dataId":data.id,"url":"https://frame.test/","topURL":"https://www.example.com/docs/start",
            "isTopFrame":false,"enabled":false,"systemDark":false,"localMinutes":600,"utcMillis":0,"timezoneOffsetMinutes":0,
            "options":{
                "presets":[{"id":"preset","name":"Docs","urls":["example.com/docs"],"theme":{"brightness":102}}],
                "customThemes":[
                    {"url":["other.test","example.com"],"theme":{"brightness":103}},
                    {"url":["*"],"theme":{"brightness":104}}
                ]
            }
        });
        assert!(evaluate(&request).unwrap().get("themeSource").is_none());
        request["includeThemeSource"] = json!(true);
        let profile = evaluate(&request).unwrap();
        assert_eq!(profile["themeSource"], json!({"group":"customThemes","index":0,"pattern":1}));
        assert_eq!(profile["theme"]["brightness"].as_f64(), Some(103.0));
        request["options"]["customThemes"] = json!([]);
        let preset = evaluate(&request).unwrap();
        assert_eq!(preset["themeSource"], json!({"group":"presets","index":0,"pattern":0}));
        assert_eq!(preset["theme"]["brightness"].as_f64(), Some(102.0));
        request["topURL"] = json!("https://other.test/");
        assert_eq!(evaluate(&request).unwrap()["themeSource"], json!({"group":"theme"}));
    }

    #[test]
    fn data_load_is_atomic_and_reuses_identical_revision() {
        let files = sample_files();
        let data = compile_data(files.clone()).unwrap();
        let repeated = compile_data(files).unwrap();
        assert_eq!(data.id, repeated.id);
        assert!(
            Arc::ptr_eq(&data, &repeated),
            "identical bundle reload should reuse the cached compiled Arc"
        );
        let mut invalid = sample_files();
        invalid.remove("static-themes.config");
        assert!(compile_data(invalid).is_err());
        assert_eq!(data.counts["dynamicFixes"], json!(3));

        let accepted = load_data(&json!({"files":sample_files()})).unwrap();
        let accepted_id = accepted["dataId"].as_str().unwrap().to_owned();
        let mut imported_with_unsupported_css = sample_files();
        imported_with_unsupported_css.insert(
            "dynamic-theme-fixes.config".into(),
            "example.com\n\nCSS\n@import url(https://example.test/theme.css);".into(),
        );
        assert!(
            load_data(&json!({"files":imported_with_unsupported_css})).is_err(),
            "remote data containing @import must not replace the last valid cache entry"
        );
        let still_loaded = evaluate(&json!({
            "dataId":accepted_id,"options":defaults(),"url":"https://www.example.com/","topURL":"https://www.example.com/","isTopFrame":true,
            "enabled":true,"systemDark":false,"localMinutes":600,"utcMillis":0,"timezoneOffsetMinutes":0
        })).unwrap();
        assert_eq!(still_loaded["dataId"], json!(accepted_id));
    }

    #[test]
    fn matching_supports_domain_path_scheme_port_and_star_rules() {
        assert!(pattern_match("https://www.example.com/path/one", "example.com/path"));
        assert!(!pattern_match("https://docs.example.com/path/one", "example.com/path"));
        assert!(pattern_match("http://example.com:8080/a", "http://example.com:8080/a"));
        assert!(!pattern_match("https://example.com/a", "http://example.com/a"));
        assert!(pattern_match("https://example.com/a/b", "example.com/a/*"));
        assert!(pattern_match("https://x.example.com/a", "*.example.com"));
        assert!(
            pattern_match("about:srcdoc", r#"/about:srcdoc/"#),
            "bounded regexes can match valid hostless document URLs"
        );
        assert!(pattern_match("https://www.example.com/a", "example.com"));
        assert!(!pattern_match("https://x.example.com/a", "example.com"));
        assert!(pattern_match("http://[::1]/a", "http://[::1]/a"));
        assert!(!pattern_match("https://badexample.com/a", "example.com"));
        assert!(pattern_match(
            "https://example.com/report/42",
            r#"/example\.com\/report\/\d+$/"#
        ));
        assert!(!pattern_match(
            "https://example.com/report/42/extra",
            r#"/example\.com\/report\/\d+$/"#
        ));
        assert!(validate_pattern("/example\\.com(?=\\/report)/").is_err());
    }

    #[test]
    fn evaluation_returns_native_enabled_reason_effective_theme_and_exceptions() {
        let _guard = EVALUATE_TEST_LOCK.lock().unwrap();
        let data = compile_data(sample_files()).unwrap();
        cache().lock().unwrap().push_front(data.clone());
        let options = defaults();
        let result = evaluate(&json!({"dataId":data.id,"options":options,"url":"https://www.example.com/","isTopFrame":true,"enabled":true,"systemDark":false,"localMinutes":600,"utcMillis":0,"timezoneOffsetMinutes":0})).unwrap();
        assert_eq!(result["enabled"], json!(true));
        assert_eq!(result["engine"], json!("dynamicTheme"));
        assert_eq!(result["invert"][0], json!("img.logo"));
        assert!(
            result["noInvert"].as_array().unwrap().is_empty(),
            "inversion-fix selectors belong to CSS/SVG filter engines, not native dynamic painting"
        );
        assert_eq!(result["ignoreImageAnalysis"][0], json!("img.photograph"));
        assert!(result["stylesheet"].as_str().unwrap().contains("color: #fff"));
        assert!(
            !result["stylesheet"].as_str().unwrap().contains("from-inversion"),
            "dynamic theme must not borrow inversion-filter CSS rules"
        );
        assert!(result["stylesheet"].as_str().unwrap().contains("specific-dynamic"));
        assert!(
            !result["stylesheet"].as_str().unwrap().contains("broad-dynamic"),
            "dynamic fixes combine the common block and only the most-specific matching site block"
        );
        assert_eq!(result["invert"], json!(["img.logo", "img.specific"]));
    }

    #[test]
    fn local_fixes_are_validated_cached_and_applied_without_rebuilding_remote_data() {
        let local = json!({"darkSites":"local-dark.example","dynamic":"local.example\n\nINVERT\nimg.logo"});
        validate_local_fixes(&local).unwrap();
        let first = local_fix_data(&local).unwrap().unwrap();
        let second = local_fix_data(&local).unwrap().unwrap();
        assert_eq!(first.id, second.id);
        assert!(first.dark_sites.contains(&"local-dark.example".to_owned()));
        assert_eq!(
            matching_fixes(&first, &first.dynamic, "https://www.local.example/").len(),
            1
        );
        let invalid = json!({"dynamic":"local.example\n\nUNKNOWN COMMAND\nimg"});
        assert!(validate_local_fixes(&invalid).is_err());

        let unknown_after_valid = json!({"dynamic":"local.example\n\nINVERT\nimg.logo\n\nUNKNOWN COMMAND\nother"});
        assert!(
            validate_local_fixes(&unknown_after_valid)
                .unwrap_err()
                .contains("Unsupported site-fix command")
        );
        let empty_selector = json!({"dynamic":"local.example\n\nINVERT\n, .logo"});
        assert!(
            validate_local_fixes(&empty_selector)
                .unwrap_err()
                .contains("empty entry")
        );
        let unbalanced_selector = json!({"dynamic":"local.example\n\nIGNORE CSS URL\nhttps://cdn.example/[("});
        assert!(validate_local_fixes(&unbalanced_selector).is_err());
        let invalid_css = json!({"dynamic":"local.example\n\nCSS\n.logo { color: red;"});
        let invalid_css_error = validate_local_fixes(&invalid_css).unwrap_err();
        assert!(invalid_css_error.contains("block"), "{invalid_css_error}");
        let valid_css = json!({"dynamic":"local.example\n\nCSS\n.LOGO { color: red; }"});
        validate_local_fixes(&valid_css).unwrap();
        let import_css = json!({"dynamic":"local.example\n\nCSS\n@import url(https://example.test/theme.css);"});
        let import_error = validate_local_fixes(&import_css).unwrap_err();
        assert!(
            import_error.contains("@import") && import_error.contains("unsupported"),
            "local CSS imports are rejected before persisted settings can poison renderer output"
        );
        let valid_static_invert = json!({"static":"local.example\n\nINVERT\nimg.logo"});
        validate_local_fixes(&valid_static_invert).unwrap();
        let invalid_static_selector = json!({"static":"local.example\n\nREMOVE BG\n, .logo"});
        assert!(validate_local_fixes(&invalid_static_selector).is_err());
    }

    #[test]
    fn pinned_full_corpus_parses_and_exposes_all_directive_families() {
        let _guard = EVALUATE_TEST_LOCK.lock().unwrap();
        let files = HashMap::from([
            (
                "dark-sites.config".into(),
                include_str!("../../../../Base/res/ladybird/dark-appearance/dark-sites.config").to_owned(),
            ),
            (
                "detector-hints.config".into(),
                include_str!("../../../../Base/res/ladybird/dark-appearance/detector-hints.config").to_owned(),
            ),
            (
                "dynamic-theme-fixes.config".into(),
                include_str!("../../../../Base/res/ladybird/dark-appearance/dynamic-theme-fixes.config").to_owned(),
            ),
            (
                "inversion-fixes.config".into(),
                include_str!("../../../../Base/res/ladybird/dark-appearance/inversion-fixes.config").to_owned(),
            ),
            (
                "static-themes.config".into(),
                include_str!("../../../../Base/res/ladybird/dark-appearance/static-themes.config").to_owned(),
            ),
            (
                "color-schemes.drconf".into(),
                include_str!("../../../../Base/res/ladybird/dark-appearance/color-schemes.drconf").to_owned(),
            ),
        ]);
        let data = compile_data(files).expect("pinned complete Dark Reader corpus must parse");
        cache().lock().unwrap().push_front(data.clone());
        assert_eq!(data.dark_sites.len(), 1318);
        assert!(data.detector.len() > 100);
        assert!(data.dynamic.len() > 1000);
        assert!(data.inversion.len() > 100);
        assert_eq!(data.static_theme.len(), 8);
        assert_eq!(data.schemes["dark"]["Default"]["backgroundColor"], json!(DEFAULT_DARK_BACKGROUND));
        assert_eq!(data.schemes["light"]["Default"]["backgroundColor"], json!(DEFAULT_LIGHT_BACKGROUND));
        assert!(data.indices.len() > 500);
        for engine in ["dynamicTheme", "staticTheme", "cssFilter", "svgFilter"] {
            let mut options = defaults();
            options["theme"]["engine"] = json!(engine);
            let result = evaluate(&json!({"dataId":data.id,"options":options,"url":"https://www.google.com/search?q=dark","topURL":"https://www.google.com/","isTopFrame":true,"enabled":true,"systemDark":false,"localMinutes":600,"utcMillis":1_700_000_000_000u64,"timezoneOffsetMinutes":0})).expect("all supported engines should evaluate the complete pinned compatibility corpus");
            assert_eq!(result["engine"], json!(engine));
            assert!(result["stylesheet"].as_str().unwrap().len() <= MAX_CSS);
            assert!(
                !result["diagnostics"]
                    .as_array()
                    .unwrap()
                    .iter()
                    .any(|diagnostic| diagnostic["field"] == "theme.engine")
            );
        }
    }

    #[test]
    fn dark_site_and_explicit_host_choice_precedence_are_distinct() {
        let _guard = EVALUATE_TEST_LOCK.lock().unwrap();
        let mut files = sample_files();
        files.insert("dark-sites.config".into(), "dark.example".into());
        let data = compile_data(files).unwrap();
        cache().lock().unwrap().push_front(data.clone());
        let mut request = json!({
            "dataId":data.id, "options":normalize_options(&json!({})).unwrap().0, "url":"https://dark.example/",
            "isTopFrame":true, "enabled":true, "systemDark":false, "localMinutes":1,
            "utcMillis":0, "timezoneOffsetMinutes":0
        });
        assert_eq!(request["options"]["detectDarkTheme"], json!(false));
        request["options"]["theme"]["stylesheet"] = json!("body { letter-spacing: 1px; }");
        let check = |request: &Value, expected: bool, reason: Option<&str>| {
            let result = evaluate(request).unwrap();
            assert_eq!(result["enabled"], json!(expected));
            assert_eq!(
                result["stylesheet"].as_str().unwrap().contains("letter-spacing: 1px"),
                expected
            );
            if let Some(reason) = reason {
                assert_eq!(result["reason"], json!(reason));
            }
        };
        check(&request, true, None);
        request["detectedDarkTheme"] = json!(true);
        check(&request, true, None);
        request["url"] = json!("https://unlisted.example/");
        check(&request, true, None);

        request["url"] = json!("https://example.com/");
        request["detectedDarkTheme"] = json!(false);
        let universal = evaluate(&request).unwrap();
        assert_eq!(universal["shouldDetectDarkTheme"], json!(false));
        assert!(universal["detectorHints"].as_array().unwrap().is_empty());

        request["options"]["detectDarkTheme"] = json!(true);
        request["options"] = normalize_options(&request["options"]).unwrap().0;
        let opt_in = evaluate(&request).unwrap();
        assert_eq!(opt_in["shouldDetectDarkTheme"], json!(true));
        assert!(!opt_in["detectorHints"].as_array().unwrap().is_empty());
        request["url"] = json!("https://unlisted.example/");
        request["detectedDarkTheme"] = json!(true);
        check(&request, false, Some("native-dark-theme-detected"));
        request["url"] = json!("https://dark.example/");
        check(&request, false, Some("site-already-dark"));
        request["hostOverride"] = json!(true);
        check(&request, true, Some("explicit-host-choice"));
        request.as_object_mut().unwrap().remove("hostOverride");
        request["options"]["disabledFor"] = json!(["dark.example"]);
        check(&request, false, Some("disabled-for-site"));
        request["options"]["detectDarkTheme"] = json!(false);
        request["options"]["localFixes"]["darkSites"] = json!("unlisted.example");
        request["url"] = json!("https://unlisted.example/");
        check(&request, false, Some("site-already-dark"));
    }

    #[test]
    fn enabled_list_precedes_automatic_dark_detection_and_custom_theme_precedes_preset() {
        let _guard = EVALUATE_TEST_LOCK.lock().unwrap();
        let mut files = sample_files();
        files.insert("dark-sites.config".into(), "dark.example".into());
        files.insert("color-schemes.drconf".into(), "Default\n\nDARK\nbackground: #000000\ntext: #ffffff\n\nLIGHT\nbackground: #ffffff\ntext: #000000\n\n================================\n\nOcean\n\nDARK\nbackground: #123\ntext: #abc\n\nLIGHT\nbackground: #abcdef\ntext: #fedcba\n".into());
        let data = compile_data(files).unwrap();
        cache().lock().unwrap().push_front(data.clone());
        let mut options = defaults();
        options["detectDarkTheme"] = json!(true);
        options["enabledFor"] = json!(["dark.example"]);
        options["disabledFor"] = json!(["dark.example"]);
        options["presets"] = json!([{"id":"preset","name":"Preset","urls":["example.com"],"theme":{"brightness":80,"darkColorScheme":"Ocean"}}]);
        options["customThemes"] = json!([{"url":["example.com"],"theme":{"brightness":125,"darkColorScheme":"Ocean"}}]);
        let options = normalize_options(&options).unwrap().0;
        let mut request = json!({"dataId":data.id,"options":options,"url":"https://dark.example/","topURL":"https://dark.example/","isTopFrame":true,"enabled":true,"detectedDarkTheme":true,"systemDark":false,"localMinutes":600,"utcMillis":0,"timezoneOffsetMinutes":0});
        let enabled_by_list = evaluate(&request).unwrap();
        assert_eq!(enabled_by_list["enabled"], json!(true));
        assert_eq!(enabled_by_list["reason"], json!("enabled-for-site"));

        request["url"] = json!("https://www.example.com/");
        request["topURL"] = json!("https://www.example.com/");
        request["detectedDarkTheme"] = json!(false);
        let profiled = evaluate(&request).unwrap();
        assert_eq!(profiled["theme"]["brightness"], json!(125.0));
        assert_eq!(profiled["theme"]["darkSchemeBackgroundColor"], json!("#112233"));
        assert_eq!(profiled["theme"]["darkSchemeTextColor"], json!("#aabbcc"));

        request["url"] = json!("about:blank");
        request["topURL"] = json!("about:blank");
        request["hostOverride"] = json!(true);
        let protected = evaluate(&request).unwrap();
        assert_eq!(protected["enabled"], json!(false));
        assert_eq!(protected["reason"], json!("protected-page"));
    }

    #[test]
    fn scheduled_onoff_cannot_reenable_site_denials_or_protected_documents() {
        let _guard = EVALUATE_TEST_LOCK.lock().unwrap();
        let data = compile_data(sample_files()).unwrap();
        cache().lock().unwrap().push_front(data.clone());
        let mut options = defaults();
        options["enabledByDefault"] = json!(false);
        options["enabledFor"] = json!(["allowed.example"]);
        options["disabledFor"] = json!(["blocked.example"]);
        options["enableForPDF"] = json!(false);
        options["enableForFilePages"] = json!(false);
        options["automation"] = json!({"enabled":true,"mode":"time","behavior":"OnOff"});
        options["time"] = json!({"activation":"18:00","deactivation":"09:00"});
        let options = normalize_options(&options).unwrap().0;
        let evaluate_url =
            |url: &str, is_pdf: bool, local_minutes: u64, initially_enabled: bool, host_override: Option<bool>| {
                let mut request = json!({
                    "dataId":data.id,"options":options,"url":url,"topURL":url,"isTopFrame":true,
                    "enabled":initially_enabled,"isPDF":is_pdf,"systemDark":false,"localMinutes":local_minutes,
                    "utcMillis":0,"timezoneOffsetMinutes":0
                });
                if let Some(value) = host_override {
                    request["hostOverride"] = json!(value);
                }
                evaluate(&request).unwrap()
            };
        let scheduled_site = evaluate_url("https://allowed.example/", false, 1200, false, None);
        assert_eq!(scheduled_site["enabled"], json!(true));
        assert_eq!(scheduled_site["reason"], json!("enabled-for-site"));
        let unknown_site = evaluate_url("https://unknown.example/", false, 1200, true, None);
        assert_eq!(
            unknown_site["enabled"],
            json!(false),
            "enabledByDefault=false remains restrictive even while automation is active"
        );
        let schedule_off = evaluate_url("https://allowed.example/", false, 600, true, None);
        assert_eq!(
            schedule_off["enabled"],
            json!(false),
            "enabledFor cannot override a globally inactive schedule"
        );
        let manual_override = evaluate_url("https://blocked.example/", false, 600, false, Some(true));
        assert_eq!(manual_override["enabled"], json!(true));
        assert_eq!(manual_override["reason"], json!("explicit-host-choice"));
        let blocked_site = evaluate_url("https://blocked.example/", false, 1200, true, None);
        assert_eq!(blocked_site["enabled"], json!(false));
        assert_eq!(blocked_site["reason"], json!("disabled-for-site"));
        let pdf = evaluate_url("https://example.test/document.pdf", true, 1200, true, None);
        assert_eq!(pdf["enabled"], json!(false));
        assert_eq!(pdf["reason"], json!("pdf-disabled"));
        let mut pdf_files = sample_files();
        pdf_files.insert("dark-sites.config".into(), "pdf-dark.example".into());
        let pdf_data = compile_data(pdf_files).unwrap();
        cache().lock().unwrap().push_front(pdf_data.clone());
        let mut pdf_options = defaults();
        pdf_options["detectDarkTheme"] = json!(true);
        pdf_options["enableForPDF"] = json!(true);
        let pdf_options = normalize_options(&pdf_options).unwrap().0;
        let enabled_pdf = evaluate(&json!({
            "dataId":pdf_data.id,"options":pdf_options,"url":"https://pdf-dark.example/document.pdf","topURL":"https://pdf-dark.example/document.pdf",
            "isTopFrame":true,"isPDF":true,"enabled":true,"detectedDarkTheme":true,"systemDark":false,"localMinutes":600,"utcMillis":0,"timezoneOffsetMinutes":0
        })).unwrap();
        assert_eq!(
            enabled_pdf["enabled"],
            json!(true),
            "enabled PDF rendering bypasses webpage dark-site and detector suppression"
        );
        let disabled_pdf_options = options.clone();
        let disabled_pdf = evaluate(&json!({
            "dataId":pdf_data.id,"options":disabled_pdf_options,"url":"https://pdf-dark.example/document.pdf","topURL":"https://pdf-dark.example/document.pdf",
            "isTopFrame":true,"isPDF":true,"enabled":true,"detectedDarkTheme":false,"systemDark":false,"localMinutes":1200,"utcMillis":0,"timezoneOffsetMinutes":0
        })).unwrap();
        assert_eq!(
            disabled_pdf["enabled"],
            json!(false),
            "PDF preference remains an explicit gate"
        );
        let explicit_pdf_off = evaluate(&json!({
            "dataId":pdf_data.id,"options":pdf_options,"url":"https://pdf-dark.example/document.pdf","topURL":"https://pdf-dark.example/document.pdf",
            "isTopFrame":true,"isPDF":true,"enabled":true,"hostOverride":false,"detectedDarkTheme":false,"systemDark":false,"localMinutes":1200,"utcMillis":0,"timezoneOffsetMinutes":0
        })).unwrap();
        assert_eq!(
            explicit_pdf_off["enabled"],
            json!(false),
            "an explicit host disable still wins for PDF documents"
        );
        let file = evaluate_url("file:///tmp/document.html", false, 1200, true, None);
        assert_eq!(file["enabled"], json!(false));
        assert_eq!(file["reason"], json!("file-pages-disabled"));
        let protected = evaluate_url("about:blank", false, 1200, true, None);
        assert_eq!(protected["enabled"], json!(false));
        assert_eq!(protected["reason"], json!("protected-page"));
    }

    #[test]
    fn about_blank_and_srcdoc_children_inherit_only_an_eligible_top_page() {
        let _guard = EVALUATE_TEST_LOCK.lock().unwrap();
        let data = compile_data(sample_files()).unwrap();
        cache().lock().unwrap().push_front(data.clone());
        let mut options = defaults();
        options["enableForFilePages"] = json!(true);
        let options = normalize_options(&options).unwrap().0;
        let evaluate_document = |url: &str, top_url: &str, is_top_frame: bool| {
            evaluate(&json!({
                "dataId":data.id,"options":options,"url":url,"topURL":top_url,"isTopFrame":is_top_frame,
                "enabled":true,"systemDark":false,"localMinutes":600,"utcMillis":0,"timezoneOffsetMinutes":0
            }))
            .unwrap()
        };

        let blank_child = evaluate_document("about:blank", "https://example.test/page", false);
        assert_eq!(blank_child["enabled"], json!(true));
        let srcdoc_child = evaluate_document("about:srcdoc", "https://example.test/page", false);
        assert_eq!(srcdoc_child["enabled"], json!(true));
        assert!(
            srcdoc_child["stylesheet"].as_str().unwrap().contains("body { color:"),
            "common dynamic fixes apply to hostless srcdoc URLs"
        );
        let file_child = evaluate_document("about:blank", "file:///tmp/page.html", false);
        assert_eq!(file_child["enabled"], json!(true));
        let top_blank = evaluate_document("about:blank", "https://example.test/page", true);
        assert_eq!(top_blank["enabled"], json!(false));
        assert_eq!(top_blank["reason"], json!("protected-page"));
        assert!(
            top_blank["stylesheet"].as_str().unwrap().is_empty(),
            "a protected top-level about page receives no common stylesheet"
        );
        let child_of_internal = evaluate_document("about:blank", "about:settings", false);
        assert_eq!(child_of_internal["enabled"], json!(false));
        assert_eq!(child_of_internal["reason"], json!("protected-page"));
        let internal_child = evaluate_document("about:settings", "https://example.test/page", false);
        assert_eq!(internal_child["enabled"], json!(false));
        assert_eq!(internal_child["reason"], json!("protected-page"));

        let mut static_options = options.clone();
        static_options["theme"]["engine"] = json!("staticTheme");
        let static_data = compile_data(HashMap::from([
            ("dark-sites.config".into(), "".into()),
            ("detector-hints.config".into(), "".into()),
            (
                "dynamic-theme-fixes.config".into(),
                "*\n\nCSS\nbody { color: red; }".into(),
            ),
            ("inversion-fixes.config".into(), "".into()),
            ("static-themes.config".into(), "*\n\nNEUTRAL BG\nbody".into()),
            (
                "color-schemes.drconf".into(),
                "Default\n\nDARK\nbackground: #000000\ntext: #ffffff\n\nLIGHT\nbackground: #ffffff\ntext: #000000"
                    .into(),
            ),
        ]))
        .unwrap();
        cache().lock().unwrap().push_front(static_data.clone());
        let static_srcdoc = evaluate(&json!({
            "dataId":static_data.id,"options":static_options,"url":"about:srcdoc","topURL":"https://example.test/page","isTopFrame":false,
            "enabled":true,"systemDark":false,"localMinutes":600,"utcMillis":0,"timezoneOffsetMinutes":0
        })).unwrap();
        assert!(
            static_srcdoc["stylesheet"].as_str().unwrap().contains("body {"),
            "static common rules apply to hostless srcdoc URLs"
        );
    }

    #[test]
    fn compatibility_aliases_are_rewritten_longest_first() {
        let rewritten = rewrite_compatibility_variables(
            "color: var(--darkreader-neutral-text-color); background: var(--darkreader-neutral-background);",
        );
        assert!(rewritten.contains("var(--gribble-appearance-neutral-text)"));
        assert!(rewritten.contains("var(--gribble-appearance-neutral-background)"));
        assert!(!rewritten.contains("appearance-neutral-text-color"));
    }

    #[test]
    fn css_filter_svg_filter_and_static_engines_emit_real_stylesheets() {
        let mut files = sample_files();
        files.insert("inversion-fixes.config".into(), "*\n\nCSS\n.from-common-inversion { color: red; }\n\nNO INVERT\nimg.common\n\n====================\n\nexample.com\n\nCSS\n.from-broad-inversion { color: green; }\n\nNO INVERT\nimg.broad\n\n====================\n\nwww.example.com\n\nCSS\n.from-specific-inversion { color: blue; }\n\nINVERT\nimg.logo\n\nNO INVERT\nimg.keep\n\nREMOVE BG\nbody.notice".into());
        files.insert("static-themes.config".into(), "*\n\nNEUTRAL BG\nbody\n\nNEUTRAL BG ACTIVE\nbutton\n\nNEUTRAL TEXT\np\n\nTRANSPARENT BG\n.panel\n\nNO IMAGE\n.hero\n\nINVERT\nimg.icon\n\n====================\n\nexample.com\n\nNO COMMON\n\nRED BG\n.card\n\nNEUTRAL BG ACTIVE\nbutton\n\nNO IMAGE\n.hero\n\nINVERT\nimg.icon".into());
        let data = compile_data(files).unwrap();
        let _guard = EVALUATE_TEST_LOCK.lock().unwrap();
        cache().lock().unwrap().push_front(data.clone());
        let evaluate_engine = |engine: &str, top: bool, custom_stylesheet: &str| {
            let mut options = defaults();
            options["theme"]["engine"] = json!(engine);
            options["theme"]["mode"] = json!(1);
            options["theme"]["brightness"] = json!(82);
            options["theme"]["useFont"] = json!(true);
            options["theme"]["fontFamily"] = json!("Gribble Test Sans");
            options["theme"]["textStroke"] = json!(0.4);
            options["theme"]["selectionColor"] = json!("#336699");
            options["theme"]["scrollbarColor"] = json!("#6688aa");
            options["theme"]["stylesheet"] = json!(custom_stylesheet);
            evaluate(&json!({"dataId":data.id,"options":options,"url":"https://www.example.com/","topURL":"https://www.example.com/","isTopFrame":top,"enabled":true,"systemDark":false,"localMinutes":600,"utcMillis":0,"timezoneOffsetMinutes":0})).unwrap()
        };

        let css_filter = evaluate_engine("cssFilter", false, "");
        assert!(css_filter["stylesheet"].as_str().unwrap().contains("img.logo"));
        assert!(css_filter["stylesheet"].as_str().unwrap().contains("img.keep"));
        assert!(
            css_filter["stylesheet"]
                .as_str()
                .unwrap()
                .contains("from-common-inversion")
        );
        assert!(
            css_filter["stylesheet"]
                .as_str()
                .unwrap()
                .contains("from-specific-inversion")
        );
        assert!(
            !css_filter["stylesheet"]
                .as_str()
                .unwrap()
                .contains("from-broad-inversion"),
            "inversion fixes combine common and only the most-specific matching rule"
        );
        assert!(
            css_filter["invert"].as_array().unwrap().is_empty(),
            "CSS filter reverse selectors are stylesheet-only"
        );
        assert!(css_filter["noInvert"].as_array().unwrap().is_empty());
        assert!(
            !css_filter["stylesheet"].as_str().unwrap().contains("::selection"),
            "selection and scrollbar options are emitted only for the dynamic engine"
        );
        assert!(!css_filter["stylesheet"].as_str().unwrap().contains("scrollbar-color:"));
        let mut auto_options = defaults();
        auto_options["theme"]["engine"] = json!("dynamicTheme");
        auto_options["theme"]["selectionColor"] = json!("auto");
        auto_options["theme"]["scrollbarColor"] = json!("auto");
        let auto_controls = evaluate(&json!({"dataId":data.id,"options":auto_options,"url":"https://www.example.com/","topURL":"https://www.example.com/","isTopFrame":true,"enabled":true,"systemDark":false,"localMinutes":600,"utcMillis":0,"timezoneOffsetMinutes":0})).unwrap();
        let auto_css = auto_controls["stylesheet"].as_str().unwrap();
        assert!(
            auto_css.contains("background-color: #0060d4"),
            "automatic selection blue is authored once for native paint"
        );
        assert!(auto_css.contains("color: #ffffff"));
        assert!(
            auto_css.contains("scrollbar-color: #b0b0b0 #f1f1f1"),
            "automatic scrollbar colors are authored once for native paint"
        );
        assert!(
            !css_filter["stylesheet"].as_str().unwrap().contains("::-moz-selection"),
            "generated selection CSS uses only the native-supported standard pseudo-element"
        );
        assert!(
            !css_filter["stylesheet"]
                .as_str()
                .unwrap()
                .contains(":-webkit-full-screen")
        );
        assert!(!css_filter["stylesheet"].as_str().unwrap().contains(":-moz-full-screen"));
        assert!(
            css_filter["stylesheet"].as_str().unwrap().contains(":fullscreen"),
            "generated fullscreen cancellation uses the native-supported standard pseudo-class"
        );
        assert!(!css_filter["stylesheet"].as_str().unwrap().contains("scrollbar-color:"));
        assert!(
            css_filter["stylesheet"]
                .as_str()
                .unwrap()
                .contains("font-family: Gribble Test Sans")
        );
        assert!(
            !css_filter["stylesheet"]
                .as_str()
                .unwrap()
                .contains("html {\n  -webkit-filter:"),
            "embedded documents must not receive a second whole-page filter"
        );
        assert!(
            !css_filter["diagnostics"]
                .as_array()
                .unwrap()
                .iter()
                .any(|d| d["field"] == "theme.engine")
        );
        let css_top = evaluate_engine("cssFilter", true, "");
        assert!(
            css_top["stylesheet"]
                .as_str()
                .unwrap()
                .contains("html {\n  -webkit-filter:")
        );
        let svg = evaluate_engine("svgFilter", true, "");
        let svg_filters = svg["svgFilters"].as_array().unwrap();
        assert_eq!(svg_filters.len(), 2);
        for descriptor in svg_filters {
            let id = descriptor["id"].as_str().unwrap();
            let prefix = if id.starts_with("gribble-appearance-main-") {
                "gribble-appearance-main-"
            } else {
                "gribble-appearance-reverse-"
            };
            assert_eq!(id.strip_prefix(prefix).unwrap().len(), 16);
            assert!(
                id.strip_prefix(prefix)
                    .unwrap()
                    .bytes()
                    .all(|byte| byte.is_ascii_hexdigit())
            );
            let matrix = descriptor["matrix"].as_array().unwrap();
            assert_eq!(matrix.len(), 20);
            assert!(matrix.iter().all(|value| {
                value
                    .as_f64()
                    .is_some_and(|number| number.is_finite() && (-32.0..=32.0).contains(&number))
            }));
            assert!(svg["stylesheet"].as_str().unwrap().contains(&format!("url(#{id})")));
        }
        assert!(
            !svg["stylesheet"].as_str().unwrap().contains("data:"),
            "SVG filters are native document paint resources, never data URI fetches"
        );
        assert!(svg["invert"].as_array().unwrap().is_empty());
        assert!(svg["noInvert"].as_array().unwrap().is_empty());

        let static_theme = evaluate_engine("staticTheme", true, "");
        let static_css = static_theme["stylesheet"].as_str().unwrap();
        assert!(static_css.contains(".card {"));
        assert!(
            !static_css.contains("body {"),
            "site NO COMMON must suppress only the common static rules"
        );
        assert!(static_css.contains("button:hover"));
        assert!(static_css.contains("button:active"));
        assert!(static_css.contains("background-image: none"));
        assert!(static_css.contains("img.icon"));
        assert!(
            static_theme["invert"].as_array().unwrap().is_empty(),
            "static INVERT is stylesheet-only"
        );
        let custom = evaluate_engine("staticTheme", true, ".manual { color: #fff; }");
        assert!(custom["stylesheet"].as_str().unwrap().contains(".manual"));
        assert!(
            !custom["stylesheet"].as_str().unwrap().contains(".card {"),
            "a supplied static stylesheet replaces generated site rules, matching the source engine"
        );
    }

    #[test]
    fn import_export_roundtrip_native_and_dark_reader_settings() {
        let imported = import_settings(&json!({"text":r##"{"enabled":false,"theme":{"engine":"cssFilter","mode":1,"brightness":88,"selectionColor":"#123456","useBrowserBackground":true,"injectionMode":"dynamic"},"enabledByDefault":true,"disabledFor":["example.com"],"enableContextMenus":true}"##})).unwrap();
        assert_eq!(imported["enabled"], json!(false));
        assert_eq!(imported["options"]["theme"]["engine"], json!("cssFilter"));
        assert_eq!(imported["options"]["theme"]["selectionColor"], json!("#123456"));
        assert_eq!(imported["options"]["theme"]["useBrowserBackground"], json!(true));
        assert_eq!(imported["options"]["disabledFor"], json!(["example.com"]));
        assert!(
            imported["diagnostics"]
                .as_array()
                .unwrap()
                .iter()
                .any(|item| item["field"] == "enableContextMenus")
        );
        assert!(
            imported["diagnostics"]
                .as_array()
                .unwrap()
                .iter()
                .any(|item| item["field"] == "theme.injectionMode")
        );

        let exported = export_settings(
            &json!({"options":imported["options"],"enabled":false,"siteOverrides":{"example.com":true}}),
        )
        .unwrap();
        let roundtrip = import_settings(&json!({"text":exported["text"]})).unwrap();
        assert_eq!(roundtrip["options"], imported["options"]);
        assert_eq!(roundtrip["enabled"], json!(false));
        assert_eq!(roundtrip["siteOverrides"]["example.com"], json!(true));
        assert!(import_settings(&json!({"text":"{\"format\":\"unknown\"}"})).is_err());
        assert!(import_settings(&json!({"text":"[]"})).is_err());
        let public_import = serde_json::from_slice::<Value>(&process(
            br#"{"operation":"import","text":"{\"theme\":{\"brightness\":91}}"}"#,
        ))
        .unwrap();
        assert_eq!(public_import["ok"], json!(true));
        let public_export = serde_json::from_slice::<Value>(&process(
            br#"{"operation":"export","options":{"theme":{"brightness":91}},"enabled":true}"#,
        ))
        .unwrap();
        assert_eq!(public_export["ok"], json!(true));
    }

    #[test]
    fn automation_operation_returns_clock_decision_without_site_policy() {
        let mut options = defaults();
        options["automation"] = json!({"enabled":true,"mode":"time","behavior":"OnOff"});
        options["time"] = json!({"activation":"18:00","deactivation":"09:00"});
        let request = |local_minutes| json!({"operation":"automation","options":options,"systemDark":false,"localMinutes":local_minutes,"utcMillis":0,"timezoneOffsetMinutes":0});
        let active = evaluate_automation(&request(1080)).unwrap();
        assert_eq!(active["active"], json!(true));
        assert_eq!(active["mode"], json!(1));
        let inactive = evaluate_automation(&request(540)).unwrap();
        assert_eq!(inactive["active"], json!(false));
        assert_eq!(inactive["mode"], json!(0));
        let public_automation = serde_json::from_slice::<Value>(&process(br#"{"operation":"automation","options":{"automation":{"enabled":true,"mode":"system","behavior":"Scheme"}},"systemDark":true,"localMinutes":600,"utcMillis":0,"timezoneOffsetMinutes":0}"#)).unwrap();
        assert_eq!(public_automation["ok"], json!(true));
        assert_eq!(public_automation["active"], json!(true));
        assert_eq!(public_automation["mode"], json!(1));

        options["automation"] = json!({"enabled":true,"mode":"location","behavior":"Scheme"});
        let missing_location = evaluate_automation(
            &json!({"options":options,"systemDark":false,"localMinutes":600,"utcMillis":0,"timezoneOffsetMinutes":0}),
        )
        .unwrap();
        assert!(missing_location["active"].is_null());
        assert_eq!(missing_location["mode"], json!(1));
        assert!(!missing_location["diagnostics"].as_array().unwrap().is_empty());
    }
}
