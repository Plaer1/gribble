/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

//! Bounded native policy for first-party website appearance. Data is provided by
//! the browser service; this module never performs I/O or network requests.

use std::collections::{BTreeMap, HashMap, VecDeque};
use std::sync::{Arc, Mutex, OnceLock};

use regex::{Regex, RegexBuilder};
use liburl_rust::url::{BasicParseOptions, ExcludeFragment, basic_parse};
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
    let Some(raw) = value.get(key) else { return Ok(fallback.to_owned()) };
    let Some(raw) = raw.as_str() else { return Err(format!("{key} must be text")) };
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
    let Some(raw) = raw.as_f64() else { return Err(format!("{key} must be a finite number")) };
    if !raw.is_finite() || raw < min || raw > max {
        return Err(format!("{key} must be between {min} and {max}"));
    }
    Ok(raw)
}

fn valid_color(value: &str, allow_auto: bool) -> bool {
    if value.is_empty() || (allow_auto && value == "auto") { return true; }
    let hex = value.strip_prefix('#').unwrap_or("");
    (hex.len() == 6 || hex.len() == 3) && hex.bytes().all(|b| b.is_ascii_hexdigit())
}

fn canonical_color(value: String, key: &str, allow_auto: bool) -> Result<String, String> {
    if !valid_color(&value, allow_auto) { return Err(format!("{key} must be a 3/6 digit hex color{}", if allow_auto { " or auto" } else { "" })); }
    if value.starts_with('#') { Ok(value.to_ascii_lowercase()) } else { Ok(value) }
}

fn default_theme() -> Value {
    json!({
        "mode": 1, "brightness": 100, "contrast": 100, "grayscale": 0, "sepia": 0,
        "useFont": false, "fontFamily": "Open Sans", "textStroke": 0,
        "engine": "dynamicTheme", "stylesheet": "",
        "darkSchemeBackgroundColor": "#181a1b", "darkSchemeTextColor": "#e8e6e3",
        "lightSchemeBackgroundColor": "#dcdad7", "lightSchemeTextColor": "#181a1b",
        "scrollbarColor": "", "selectionColor": "auto", "styleSystemControls": true,
        "lightColorScheme": "Default", "darkColorScheme": "Default", "immediateModify": false
    })
}

fn defaults() -> Value {
    json!({
        "version": 1, "theme": default_theme(), "enabledByDefault": true,
        "enabledFor": [], "disabledFor": [], "detectDarkTheme": true,
        "enableForPDF": true, "enableForFilePages": false, "presets": [], "customThemes": [],
        "automation": {"enabled": false, "mode": "none", "behavior": "OnOff"},
        "time": {"activation": "18:00", "deactivation": "09:00"},
        "location": {"latitude": null, "longitude": null}, "changeBrowserTheme": false,
        "updates": {"automatic": false, "intervalDays": 7},
        "localFixes": {"darkSites": "", "detector": "", "dynamic": "", "inversion": "", "static": ""}
    })
}

fn normalize_theme(input: &Value, inherited: &Value) -> Result<Value, String> {
    let object = input.as_object().ok_or_else(|| "theme must be an object".to_owned())?;
    let mut theme = inherited.as_object().cloned().unwrap_or_default();
    for (key, value) in object { theme.insert(key.clone(), value.clone()); }
    let merged = Value::Object(theme);
    let mode = merged.get("mode").and_then(Value::as_u64).ok_or_else(|| "theme.mode must be 0 or 1".to_owned())?;
    if mode > 1 { return Err("theme.mode must be 0 or 1".into()); }
    let engine = string(&merged, "engine", "dynamicTheme", 32)?;
    if !["dynamicTheme", "staticTheme", "cssFilter", "svgFilter"].contains(&engine.as_str()) { return Err("theme.engine is unsupported".into()); }
    let mut result = json!({
        "mode": mode,
        "brightness": number(&merged,"brightness",100.0,0.0,200.0)?,
        "contrast": number(&merged,"contrast",100.0,0.0,200.0)?,
        "grayscale": number(&merged,"grayscale",0.0,0.0,100.0)?,
        "sepia": number(&merged,"sepia",0.0,0.0,100.0)?,
        "useFont": boolean(&merged,"useFont",false)?,
        "fontFamily": string(&merged,"fontFamily","Open Sans",128)?,
        "textStroke": number(&merged,"textStroke",0.0,0.0,2.0)?,
        "engine": engine,
        "stylesheet": string(&merged,"stylesheet","",MAX_CSS)?,
        "darkSchemeBackgroundColor": canonical_color(string(&merged,"darkSchemeBackgroundColor","#181a1b",8)?,"darkSchemeBackgroundColor",false)?,
        "darkSchemeTextColor": canonical_color(string(&merged,"darkSchemeTextColor","#e8e6e3",8)?,"darkSchemeTextColor",false)?,
        "lightSchemeBackgroundColor": canonical_color(string(&merged,"lightSchemeBackgroundColor","#dcdad7",8)?,"lightSchemeBackgroundColor",false)?,
        "lightSchemeTextColor": canonical_color(string(&merged,"lightSchemeTextColor","#181a1b",8)?,"lightSchemeTextColor",false)?,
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
    if list.len() > MAX_PATTERNS_PER_LIST { return Err(format!("{key} exceeds {MAX_PATTERNS_PER_LIST} entries")); }
    let mut output = Vec::with_capacity(list.len());
    let mut regex_count = 0usize;
    for item in list {
        let Some(item) = item.as_str() else { return Err(format!("{key} entries must be text")) };
        if item.is_empty() || item.len() > 2048 || item.chars().any(char::is_control) { return Err(format!("{key} contains an invalid pattern")); }
        validate_pattern(item)?;
        regex_count += usize::from(item.starts_with('/') && item.ends_with('/') && item.len() > 2);
        if regex_count > 64 { return Err(format!("{key} exceeds 64 slash-regex patterns")); }
        output.push(item.to_owned());
    }
    Ok(output)
}

fn normalize_options(input: &Value) -> Result<(Value, Vec<Value>), String> {
    let object = input.as_object().ok_or_else(|| "options must be an object".to_owned())?;
    let defaults = defaults();
    let mut diagnostics = Vec::new();
    let theme = normalize_theme(object.get("theme").unwrap_or(&defaults["theme"]), &defaults["theme"])?;
    let enabled_for = normalize_patterns(object.get("enabledFor"), "enabledFor")?;
    let disabled_for = normalize_patterns(object.get("disabledFor"), "disabledFor")?;
    let enabled_by_default = boolean(input,"enabledByDefault",true)?;
    let detect_dark = boolean(input,"detectDarkTheme",true)?;
    let enable_pdf = boolean(input,"enableForPDF",true)?;
    let enable_files = boolean(input,"enableForFilePages",false)?;
    let change_browser_theme = boolean(input,"changeBrowserTheme",false)?;
    let automation_input = input.get("automation").unwrap_or(&defaults["automation"]);
    let automation_mode = string(automation_input,"mode","none",16)?;
    if !["none","system","time","location"].contains(&automation_mode.as_str()) { return Err("automation.mode is unsupported".into()); }
    let behavior = string(automation_input,"behavior","OnOff",16)?;
    if !["OnOff","Scheme"].contains(&behavior.as_str()) { return Err("automation.behavior is unsupported".into()); }
    let automation = json!({"enabled": boolean(automation_input,"enabled",false)?, "mode": automation_mode, "behavior": behavior});
    let time_input = input.get("time").unwrap_or(&defaults["time"]);
    let activation = string(time_input,"activation","18:00",5)?;
    let deactivation = string(time_input,"deactivation","09:00",5)?;
    if parse_minutes(&activation).is_none() || parse_minutes(&deactivation).is_none() { return Err("time values must use HH:MM".into()); }
    let location_input = input.get("location").unwrap_or(&defaults["location"]);
    let latitude = nullable_number(location_input,"latitude",-90.0,90.0)?;
    let longitude = nullable_number(location_input,"longitude",-180.0,180.0)?;
    let presets = normalize_profiles(object.get("presets"), true, &theme)?;
    let custom_themes = normalize_profiles(object.get("customThemes"), false, &theme)?;
    if let Some(local) = object.get("localFixes") {
        if !local.is_object() { return Err("localFixes must be an object".into()); }
        let total = ["darkSites","detector","dynamic","inversion","static"].iter().map(|key| local.get(*key).and_then(Value::as_str).map(str::len).unwrap_or(0)).sum::<usize>();
        if total > 2 * 1024 * 1024 { return Err("localFixes exceeds the 2 MiB aggregate limit".into()); }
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
    let updates_input = input.get("updates").unwrap_or(&defaults["updates"]);
    let interval_days = updates_input.get("intervalDays").and_then(Value::as_u64).unwrap_or(7);
    if !(1..=30).contains(&interval_days) { return Err("updates.intervalDays must be 1 through 30".into()); }
    let updates = json!({"automatic": boolean(updates_input,"automatic",false)?, "intervalDays": interval_days});
    // Settings accepted by upstream extensions but without native meaning are
    // removed with a diagnostic instead of persisting misleading state.
    for key in ["syncSettings","syncSitesFixes","enableForProtectedPages","enableContextMenus","fetchNews","previewNewDesign","previewNewestDesign"] {
        if object.contains_key(key) { diagnostics.push(json!({"field":key,"message":"Extension-only setting is not used by native browser policy and was omitted"})); }
    }
    Ok((json!({
        "version":1,"theme":theme,"enabledByDefault":enabled_by_default,
        "enabledFor":enabled_for,"disabledFor":disabled_for,"detectDarkTheme":detect_dark,
        "enableForPDF":enable_pdf,"enableForFilePages":enable_files,"presets":presets,"customThemes":custom_themes,
        "automation":automation,"time":{"activation":activation,"deactivation":deactivation},
        "location":{"latitude":latitude,"longitude":longitude},"changeBrowserTheme":change_browser_theme,
        "updates":updates,"localFixes":local_fixes
    }), diagnostics))
}

fn nullable_number(value: &Value, key: &str, min: f64, max: f64) -> Result<Value, String> {
    match value.get(key) {
        None | Some(Value::Null) => Ok(Value::Null),
        Some(raw) => {
            let n = raw.as_f64().filter(|n| n.is_finite() && *n >= min && *n <= max).ok_or_else(|| format!("location.{key} is out of range"))?;
            Ok(json!(n))
        }
    }
}

fn normalize_profiles(value: Option<&Value>, presets: bool, global_theme: &Value) -> Result<Vec<Value>, String> {
    let Some(value) = value else { return Ok(Vec::new()) };
    let list = value.as_array().ok_or_else(|| format!("{} must be a list", if presets {"presets"} else {"customThemes"}))?;
    if list.len() > 128 { return Err("Profile list exceeds 128 entries".into()); }
    let mut out = Vec::with_capacity(list.len());
    for entry in list {
        let object = entry.as_object().ok_or_else(|| "Profile entry must be an object".to_owned())?;
        let key = if presets {"urls"} else {"url"};
        let patterns = normalize_patterns(object.get(key), key)?;
        if patterns.is_empty() { return Err(format!("Profile {key} must not be empty")); }
        let name = string(entry,"name","",128)?;
        if name.is_empty() { return Err("Profile name must not be empty".into()); }
        let mut normalized = json!({"name":name,key:patterns,"theme":normalize_theme(object.get("theme").unwrap_or(global_theme),global_theme)?});
        if presets {
            let id = string(entry,"id","",64)?;
            if id.is_empty() { return Err("Preset id must not be empty".into()); }
            normalized["id"] = json!(id);
        } else if let Some(id) = entry.get("presetId").and_then(Value::as_str) {
            if id.len() > 64 { return Err("custom theme presetId too long".into()); }
            normalized["presetId"] = json!(id);
        }
        out.push(normalized);
    }
    Ok(out)
}

fn validate_local_fixes(local: &Value) -> Result<(), String> {
    if !local.is_object() { return Err("localFixes must be an object".into()); }
    let dark_sites = site_fix_text(local,"darkSites")?;
    for pattern in parse_array(&dark_sites) { validate_pattern(&pattern)?; }
    for (key, allowed) in [
        ("detector", &["TARGET","MATCH","NO DARK THEME","SYSTEM THEME","IFRAME"] as &[&str]),
        ("dynamic", &["INVERT","CSS","IGNORE INLINE STYLE","IGNORE IMAGE ANALYSIS","IGNORE CSS URL"]),
        ("inversion", &["INVERT","NO INVERT","REMOVE BG","CSS"]),
        ("static", &["NEUTRAL BG","NEUTRAL BG ACTIVE","NEUTRAL TEXT","NEUTRAL TEXT ACTIVE","NEUTRAL BORDER","RED BG","RED BG ACTIVE","RED TEXT","RED TEXT ACTIVE","RED BORDER","GREEN BG","GREEN BG ACTIVE","GREEN TEXT","GREEN TEXT ACTIVE","GREEN BORDER","BLUE BG","BLUE BG ACTIVE","BLUE TEXT","BLUE TEXT ACTIVE","BLUE BORDER","FADE BG","FADE TEXT","TRANSPARENT BG","NO IMAGE","NO COMMON"]),
    ] {
        let text = site_fix_text(local,key)?;
        if !text.trim().is_empty() {
            let fixes = parse_site_fixes_with_policy(&text,allowed,true).map_err(|error| format!("localFixes.{key}: {error}"))?;
            for fix in fixes {
                for (command,content) in fix.commands { validate_site_fix_command(&command,&content,true).map_err(|error| format!("localFixes.{key}: {error}"))?; }
            }
        }
    }
    Ok(())
}

fn site_fix_text(value: &Value, key: &str) -> Result<String, String> {
    let Some(raw) = value.get(key) else { return Ok(String::new()) };
    let Some(raw) = raw.as_str() else { return Err(format!("localFixes.{key} must be text")) };
    if raw.len() > MAX_FILE || raw.chars().any(|c| c == '\0' || (c.is_control() && c != '\n' && c != '\r' && c != '\t')) {
        return Err(format!("localFixes.{key} exceeds its text limit or contains control characters"));
    }
    Ok(raw.to_owned())
}

fn local_fix_data(local: &Value) -> Result<Option<Arc<CompiledData>>, String> {
    let fields = ["darkSites","detector","dynamic","inversion","static"];
    let mut files = HashMap::new();
    for (name,key) in [
        ("dark-sites.config","darkSites"),
        ("detector-hints.config","detector"),
        ("dynamic-theme-fixes.config","dynamic"),
        ("inversion-fixes.config","inversion"),
        ("static-themes.config","static"),
    ] { files.insert(name.to_owned(), site_fix_text(local,key)?); }
    if fields.iter().all(|key| local.get(*key).and_then(Value::as_str).is_none_or(str::is_empty)) { return Ok(None); }
    let id = data_fingerprint(&files);
    {
        let mut cache = local_fix_cache().lock().unwrap_or_else(|e| e.into_inner());
        if let Some(index) = cache.iter().position(|entry| entry.id == id && entry.source_files == files) {
            let entry = cache.remove(index).expect("index came from cache");
            cache.push_front(entry.clone());
            return Ok(Some(entry));
        }
    }
    let dark_sites = parse_array(&files["dark-sites.config"]);
    for pattern in &dark_sites { validate_pattern(pattern)?; }
    let detector = parse_site_fixes(&files["detector-hints.config"], &["TARGET","MATCH","NO DARK THEME","SYSTEM THEME","IFRAME"])?;
    let dynamic = parse_site_fixes(&files["dynamic-theme-fixes.config"], &["INVERT","CSS","IGNORE INLINE STYLE","IGNORE IMAGE ANALYSIS","IGNORE CSS URL"])?;
    let inversion = parse_site_fixes(&files["inversion-fixes.config"], &["INVERT","NO INVERT","REMOVE BG","CSS"])?;
    let static_theme = parse_site_fixes(&files["static-themes.config"], &["NEUTRAL BG","NEUTRAL BG ACTIVE","NEUTRAL TEXT","NEUTRAL TEXT ACTIVE","NEUTRAL BORDER","RED BG","RED BG ACTIVE","RED TEXT","RED TEXT ACTIVE","RED BORDER","GREEN BG","GREEN BG ACTIVE","GREEN TEXT","GREEN TEXT ACTIVE","GREEN BORDER","BLUE BG","BLUE BG ACTIVE","BLUE TEXT","BLUE TEXT ACTIVE","BLUE BORDER","FADE BG","FADE TEXT","TRANSPARENT BG","NO IMAGE","NO COMMON"])?;
    let counts = json!({"darkSites":dark_sites.len(),"detectorHints":detector.len(),"dynamicFixes":dynamic.len(),"inversionFixes":inversion.len(),"staticThemes":static_theme.len()});
    let (indices,wildcard_indices,nonstandard_indices) = build_indices(&detector,&dynamic,&inversion,&static_theme)?;
    let compiled = Arc::new(CompiledData { id, source_files:files.clone(),dark_sites,detector,dynamic,inversion,static_theme,schemes:json!({"light":{},"dark":{}}),counts,indices,wildcard_indices,nonstandard_indices });
    let mut cache = local_fix_cache().lock().unwrap_or_else(|e| e.into_inner());
    cache.push_front(compiled.clone()); while cache.len() > 2 { cache.pop_back(); }
    Ok(Some(compiled))
}

fn parse_minutes(value: &str) -> Option<u16> {
    let (hour, minute) = value.split_once(':')?;
    if hour.len() != 2 || minute.len() != 2 { return None; }
    let hour = hour.parse::<u16>().ok()?;
    let minute = minute.parse::<u16>().ok()?;
    (hour < 24 && minute < 60).then_some(hour * 60 + minute)
}

fn parse_array(text: &str) -> Vec<String> {
    text.lines().map(str::trim).filter(|line| !line.is_empty()).map(str::to_owned).collect()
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
    for block in normalized.split_inclusive('\n').collect::<Vec<_>>().split(|line| line.trim().len() >= 2 && line.trim().chars().all(|c| c == '=')) {
        let lines = block.iter().flat_map(|line| line.lines()).collect::<Vec<_>>();
        let command_at = lines.iter().position(|line| is_command(line, allowed));
        let Some(command_at) = command_at else {
            if lines.iter().any(|line| line.trim().len() >= 2 && line.trim().chars().all(|c| c == '=')) { continue; }
            if lines.iter().any(|line| !line.trim().is_empty()) { return Err("Fix block contains no recognized command".into()); }
            continue;
        };
        let patterns = lines[..command_at].iter().flat_map(|line| parse_array(line)).collect::<Vec<_>>();
        if patterns.is_empty() { return Err("Fix block has no URL pattern".into()); }
        total_patterns = total_patterns.saturating_add(patterns.len());
        if total_patterns > 200_000 { return Err("Compatibility rule pattern count exceeds 200000".into()); }
        for pattern in &patterns { validate_pattern(pattern)?; }
        let regex_count = patterns.iter().filter(|p| p.starts_with('/') && p.ends_with('/') && p.len() > 2).count();
        if regex_count > 64 { return Err("Fix data exceeds 64 slash-regex patterns in a block".into()); }
        let mut commands = BTreeMap::new();
        let mut index = command_at;
        while index < lines.len() {
            let command = lines[index].trim();
            if !allowed.contains(&command) { index += 1; continue; }
            index += 1;
            let start = index;
            while index < lines.len() && !allowed.contains(&lines[index].trim()) { index += 1; }
            let content = lines[start..index].join("\n").trim().to_owned();
            validate_site_fix_command(command, &content, strict_local)?;
            if commands.insert(command.to_owned(), content).is_some() { return Err(format!("Duplicate {command} in site fix")); }
        }
        for line in &lines[command_at..] {
            let candidate = line.trim();
            if strict_local && looks_like_unknown_command(candidate, allowed) {
                return Err(format!("Unsupported site-fix command: {candidate}"));
            }
        }
        result.push(SiteFix { patterns, commands });
        if result.len() > MAX_FIXES { return Err("Site fix count exceeds the limit".into()); }
    }
    Ok(result)
}

fn looks_like_unknown_command(line: &str, allowed: &[&str]) -> bool {
    if line.is_empty() || allowed.contains(&line) { return false; }
    let mut has_letter = false;
    let mut has_space = false;
    for c in line.chars() {
        if c.is_ascii_uppercase() { has_letter = true; }
        else if c == ' ' { has_space = true; }
        else { return false; }
    }
    has_letter && has_space
}

fn validate_site_fix_command(command: &str, content: &str, strict_local: bool) -> Result<(), String> {
    if content.len() > MAX_FILE || content.chars().any(|c| c == '\0' || (c.is_control() && c != '\n' && c != '\t')) {
        return Err(format!("{command} content contains invalid or oversized data"));
    }
    if !strict_local { return Ok(()); }
    match command {
        "INVERT" | "NO INVERT" | "IGNORE INLINE STYLE" | "IGNORE IMAGE ANALYSIS" | "IGNORE CSS URL" | "TARGET" | "MATCH" => {
            if content.trim().is_empty() { return Err(format!("{command} requires at least one selector")); }
            validate_selector_list(content).map_err(|error| format!("{command}: {error}"))?;
        }
        "CSS" => {
            if content.trim().is_empty() { return Err("CSS requires a non-empty stylesheet".into()); }
            validate_css_structure(content)?;
        }
        _ => {}
    }
    Ok(())
}

// Selector syntax is ultimately parsed by LibWeb when the generated sheet is
// installed. At settings-normalization time, reject structurally malformed
// lists (empty entries, unbalanced strings/brackets, controls) atomically.
fn validate_selector_list(content: &str) -> Result<(), String> {
    if content.len() > 128 * 1024 { return Err("selector list exceeds 128 KiB".into()); }
    let mut stack = Vec::new();
    let mut quote = None;
    let mut escaped = false;
    for c in content.chars() {
        if escaped { escaped = false; continue; }
        if c == '\\' { escaped = true; continue; }
        if let Some(q) = quote {
            if c == q { quote = None; }
            continue;
        }
        if c == '\'' || c == '"' { quote = Some(c); continue; }
        match c {
            '[' | '(' => stack.push(c),
            ']' if stack.pop() != Some('[') => return Err("unbalanced selector brackets".into()),
            ')' if stack.pop() != Some('(') => return Err("unbalanced selector parentheses".into()),
            '\0' => return Err("selector contains a NUL".into()),
            _ => {}
        }
    }
    if escaped || quote.is_some() || !stack.is_empty() { return Err("unterminated selector escape, quote, or bracket".into()); }
    for item in content.split(',') {
        if item.trim().is_empty() { return Err("selector list contains an empty entry".into()); }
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
            if c == '*' && chars.peek() == Some(&'/') { chars.next(); comment = false; }
            continue;
        }
        if escaped { escaped = false; continue; }
        if c == '\\' { escaped = true; continue; }
        if let Some(q) = quote {
            if c == q { quote = None; }
            continue;
        }
        if c == '/' && chars.peek() == Some(&'*') { chars.next(); comment = true; continue; }
        if c == '\'' || c == '"' { quote = Some(c); continue; }
        match c {
            '{' | '(' | '[' => stack.push(c),
            '}' if stack.pop() != Some('{') => return Err("CSS has unbalanced braces".into()),
            ')' if stack.pop() != Some('(') => return Err("CSS has unbalanced parentheses".into()),
            ']' if stack.pop() != Some('[') => return Err("CSS has unbalanced brackets".into()),
            '\0' => return Err("CSS contains a NUL".into()),
            _ => {}
        }
    }
    if comment || escaped || quote.is_some() || !stack.is_empty() { return Err("CSS has an unterminated comment, string, escape, or block".into()); }
    Ok(())
}

fn validate_pattern(pattern: &str) -> Result<(), String> {
    if pattern.is_empty() || pattern.len() > 2048 || pattern.chars().any(char::is_control) { return Err("Invalid URL pattern".into()); }
    if pattern.starts_with('/') && pattern.ends_with('/') && pattern.len() > 2 {
        bounded_regex(&pattern[1..pattern.len() - 1]).map_err(|_| "URL regex uses unsupported ECMAScript features or exceeds the bounded regex limits".to_owned())?;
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
    if pattern == "*" { return true; }
    let Some((scheme, host, path, port)) = url_parts(url) else { return false };
    if pattern.starts_with('/') && pattern.ends_with('/') && pattern.len() > 2 {
        // Rust regex uses a linear-time engine and bounded compiled size.
        // ECMAScript-only lookarounds/backreferences are rejected at normalize time.
        return bounded_regex(&pattern[1..pattern.len()-1]).is_ok_and(|re| re.is_match(url));
    }
    let mut text = pattern;
    let exact_host = text.starts_with('^');
    if exact_host { text = &text[1..]; }
    let exact_path = text.ends_with('$');
    if exact_path { text = &text[..text.len()-1]; }
    let (want_scheme, rest) = if let Some((scheme, rest)) = text.split_once("://") { (Some(scheme.trim_end_matches(':')), rest) } else { (None, text) };
    if want_scheme.is_some_and(|s| s != scheme) { return false; }
    let (pattern_host, path_pattern) = rest.split_once('/').map_or((rest, ""), |(h,p)| (h,p));
    let (pattern_host, want_port) = split_pattern_host_port(pattern_host);
    if let Some(want_port) = want_port { if want_port != "*" && port.map(|p| p.to_string()).as_deref() != Some(want_port) { return false; } }
    if !host_pattern_match(&pattern_host.to_ascii_lowercase(), &host, exact_host) { return false; }
    let path_segments = path.trim_start_matches('/').split('/').filter(|s| !s.is_empty()).collect::<Vec<_>>();
    let expected = path_pattern.split('/').filter(|s| !s.is_empty()).collect::<Vec<_>>();
    if expected.len() > path_segments.len() || (exact_path && expected.len() != path_segments.len()) { return false; }
    expected.iter().zip(path_segments.iter()).all(|(a,b)| *a == "*" || a == b)
}

fn split_pattern_host_port(host: &str) -> (&str, Option<&str>) {
    if let Some(close) = host.find(']') {
        if host.starts_with('[') {
            let after = &host[close + 1..];
            if let Some(port) = after.strip_prefix(':') { return (&host[..=close], Some(port)); }
            return (host, None);
        }
    }
    host.rsplit_once(':').map_or((host,None), |(name,port)| (name,Some(port)))
}

fn host_pattern_match(pattern: &str, host: &str, exact: bool) -> bool {
    if pattern.starts_with('[') { return pattern.eq_ignore_ascii_case(host); }
    let expected = pattern.split('.').collect::<Vec<_>>();
    let actual = host.split('.').collect::<Vec<_>>();
    if expected.len() > actual.len() || (exact && expected.len() != actual.len()) { return false; }
    let offset = actual.len() - expected.len();
    if !expected.iter().enumerate().all(|(i,part)| *part == "*" || part.eq_ignore_ascii_case(actual[offset+i])) { return false; }
    if exact || expected.len() < 2 || expected.iter().any(|part| *part == "*") { return true; }
    offset == 0 || (offset == 1 && actual.first().is_some_and(|part| part.eq_ignore_ascii_case("www")))
}

fn data_fingerprint(files: &HashMap<String,String>) -> String {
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
        let lines = section.lines().map(str::trim).filter(|line| !line.is_empty()).collect::<Vec<_>>();
        if lines.is_empty() { continue; }
        let name = lines[0];
        if name.len() > 64 { return Err("Color scheme name exceeds limit".into()); }
        let mut mode = "";
        let mut bg = None;
        let mut fg = None;
        let mut has_variant = false;
        for line in lines.iter().skip(1) {
            if *line == "DARK" || *line == "LIGHT" {
                if has_variant { return Err("Color scheme variant is missing a color".into()); }
                mode = *line; bg = None; fg = None; has_variant = true;
                continue;
            }
            if let Some(color) = line.strip_prefix("background: ") { bg = Some(color.to_owned()); }
            else if let Some(color) = line.strip_prefix("text: ") { fg = Some(color.to_owned()); }
            else { return Err("Unknown color scheme directive".into()); }
            if let (Some(bg), Some(fg)) = (&bg, &fg) {
                if !valid_color(bg, false) || !valid_color(fg, false) { return Err("Color scheme contains invalid color".into()); }
                let object = json!({"backgroundColor":bg,"textColor":fg});
                if mode == "DARK" { dark.insert(name.to_owned(), object); }
                else if mode == "LIGHT" { light.insert(name.to_owned(), object); }
                else { return Err("Color scheme color appears before DARK/LIGHT".into()); }
                has_variant = false;
            }
        }
        if has_variant { return Err("Color scheme variant is missing background/text".into()); }
    }
    if !dark.contains_key("Default") || !light.contains_key("Default") { return Err("Color schemes must define Default dark and light variants".into()); }
    // Upstream DEFAULT_COLORSCHEME, rather than the historical catalog's odd Default block, defines the effective Default.
    dark.insert("Default".into(), json!({"backgroundColor":"#181a1b","textColor":"#e8e6e3"}));
    light.insert("Default".into(), json!({"backgroundColor":"#dcdad7","textColor":"#181a1b"}));
    Ok(json!({"light":light,"dark":dark}))
}

fn build_indices(detector: &[SiteFix], dynamic: &[SiteFix], inversion: &[SiteFix], static_theme: &[SiteFix]) -> Result<(HashMap<String,Vec<usize>>,Vec<usize>,Vec<usize>),String> {
    let mut all = Vec::new();
    all.extend(detector.iter().cloned()); all.extend(dynamic.iter().cloned()); all.extend(inversion.iter().cloned()); all.extend(static_theme.iter().cloned());
    let mut indices: HashMap<String,Vec<usize>> = HashMap::new();
    let mut wildcard_indices = Vec::new();
    let mut nonstandard_indices = Vec::new();
    for (i, fix) in all.iter().enumerate() {
        for pattern in &fix.patterns {
            if pattern == "*" { wildcard_indices.push(i); continue; }
            if pattern.starts_with('/') && pattern.ends_with('/') { nonstandard_indices.push(i); continue; }
            let pattern = pattern.trim_start_matches('^');
            let host = pattern.split_once("://").map(|(_,rest)| rest).unwrap_or(pattern).split('/').next().unwrap_or_default();
            let (host, _) = split_pattern_host_port(host);
            let host = host.trim_start_matches("*.");
            if host.is_empty() || host.contains('*') || host.starts_with('[') { nonstandard_indices.push(i); continue; }
            indices.entry(host.to_ascii_lowercase()).or_default().push(i);
        }
    }
    let patterns_count = indices.values().map(Vec::len).sum::<usize>() + wildcard_indices.len() + nonstandard_indices.len();
    if patterns_count > 200_000 { return Err("Compatibility rule pattern count exceeds 200000".into()); }
    Ok((indices,wildcard_indices,nonstandard_indices))
}

fn compile_data(files: HashMap<String,String>) -> Result<CompiledData,String> {
    let total = files.values().map(String::len).sum::<usize>();
    if total > MAX_TOTAL_DATA { return Err("Compatibility data exceeds the aggregate 8 MiB limit".into()); }
    for name in DATA_FILES { let text = files.get(name).ok_or_else(|| format!("Missing {name}"))?; if text.len() > MAX_FILE { return Err(format!("{name} exceeds 2 MiB")); } }
    let dark_sites = files[DATA_FILES[0]].lines().map(str::trim).filter(|line| !line.is_empty()).map(str::to_owned).collect::<Vec<_>>();
    for p in &dark_sites { validate_pattern(p)?; }
    let detector = parse_site_fixes(&files[DATA_FILES[1]], &["TARGET","MATCH","NO DARK THEME","SYSTEM THEME","IFRAME"])?;
    let dynamic = parse_site_fixes(&files[DATA_FILES[2]], &["INVERT","CSS","IGNORE INLINE STYLE","IGNORE IMAGE ANALYSIS","IGNORE CSS URL"])?;
    let inversion = parse_site_fixes(&files[DATA_FILES[3]], &["INVERT","NO INVERT","REMOVE BG","CSS"])?;
    let static_theme = parse_site_fixes(&files[DATA_FILES[4]], &["NEUTRAL BG","NEUTRAL BG ACTIVE","NEUTRAL TEXT","NEUTRAL TEXT ACTIVE","NEUTRAL BORDER","RED BG","RED BG ACTIVE","RED TEXT","RED TEXT ACTIVE","RED BORDER","GREEN BG","GREEN BG ACTIVE","GREEN TEXT","GREEN TEXT ACTIVE","GREEN BORDER","BLUE BG","BLUE BG ACTIVE","BLUE TEXT","BLUE TEXT ACTIVE","BLUE BORDER","FADE BG","FADE TEXT","TRANSPARENT BG","NO IMAGE","NO COMMON"])?;
    let schemes = parse_color_schemes(&files[DATA_FILES[5]])?;
    let counts = json!({"darkSites":dark_sites.len(),"detectorHints":detector.len(),"dynamicFixes":dynamic.len(),"inversionFixes":inversion.len(),"staticThemes":static_theme.len()});
    let (indices,wildcard_indices,nonstandard_indices) = build_indices(&detector,&dynamic,&inversion,&static_theme)?;
    let id = data_fingerprint(&files);
    let mut cached = cache().lock().unwrap_or_else(|e| e.into_inner());
    if let Some(existing) = cached.iter().find(|data| data.id == id && data.source_files == files) { return Ok((**existing).clone()); }
    drop(cached);
    // Fixed-size suffix index; avoid retaining a second copy of the 900 KiB corpus in the compiled index.
    let compiled = CompiledData { id, source_files: files, dark_sites, detector, dynamic, inversion, static_theme, schemes, counts, indices, wildcard_indices, nonstandard_indices };
    cached = cache().lock().unwrap_or_else(|e| e.into_inner());
    cached.push_front(Arc::new(compiled.clone()));
    while cached.len() > 2 { cached.pop_back(); }
    Ok(compiled)
}

fn candidate_indices(data: &CompiledData, url: &str, fix_count: usize) -> Vec<usize> {
    let Some((_, host, _, _)) = url_parts(url) else { return Vec::new() };
    let labels = host.split('.').collect::<Vec<_>>();
    let mut found = data.wildcard_indices.clone();
    found.extend(data.nonstandard_indices.iter().copied());
    for i in 0..labels.len() {
        let suffix = labels[i..].join(".");
        if let Some(indices) = data.indices.get(&suffix) { found.extend(indices.iter().copied()); }
    }
    found.sort_unstable(); found.dedup(); found.retain(|i| *i < fix_count); found
}

fn matching_fixes(data: &CompiledData, list: &[SiteFix], url: &str) -> Vec<SiteFix> {
    let indices = candidate_indices(data, url, data.detector.len()+data.dynamic.len()+data.inversion.len()+data.static_theme.len());
    let mut all = Vec::new(); all.extend(data.detector.iter()); all.extend(data.dynamic.iter()); all.extend(data.inversion.iter()); all.extend(data.static_theme.iter());
    indices.into_iter().filter_map(|i| all.get(i).copied()).filter(|fix| list.iter().any(|candidate| std::ptr::eq(candidate, *fix)) && fix.patterns.iter().any(|p| pattern_match(url,p))).cloned().collect()
}

fn list_matches(url: &str, patterns: &[String]) -> bool { patterns.iter().any(|p| pattern_match(url,p)) }

fn apply_clock(data: &CompiledData, automation: &Value, time: &Value, location: &Value, system_dark: bool, local_minutes: u64, utc_millis: u64, timezone_offset: i64, enabled: &mut bool, theme: &mut Value, diagnostics: &mut Vec<Value>) -> Result<(), String> {
    if !automation["enabled"].as_bool().unwrap_or(false) { return Ok(()); }
    let mode = automation["mode"].as_str().unwrap_or("none");
    let behavior = automation["behavior"].as_str().unwrap_or("OnOff");
    let active = match mode {
        "system" => Some(system_dark),
        "time" => {
            let start = parse_minutes(time["activation"].as_str().unwrap_or("18:00")).ok_or("Invalid activation time")? as u64;
            let end = parse_minutes(time["deactivation"].as_str().unwrap_or("09:00")).ok_or("Invalid deactivation time")? as u64;
            Some(if start <= end { local_minutes >= start && local_minutes < end } else { local_minutes >= start || local_minutes < end })
        }
        "location" => {
            let lat = location["latitude"].as_f64();
            let lon = location["longitude"].as_f64();
            match (lat, lon) {
                (Some(lat), Some(lon)) => Some(is_solar_dark(utc_millis, timezone_offset, lat, lon)),
                _ => { diagnostics.push(json!({"field":"automation.location","message":"Location automation is enabled but coordinates are unavailable; no automatic change was applied."})); None }
            }
        }
        _ => None,
    };
    if let Some(active) = active {
        if behavior == "OnOff" { *enabled &= active; }
        else { theme["mode"] = json!(if active {1} else {0}); }
    }
    let _ = data;
    Ok(())
}

fn is_solar_dark(utc_millis: u64, timezone_offset_minutes: i64, latitude: f64, longitude: f64) -> bool {
    // NOAA's compact sunrise/sunset approximation. Results are local wall-clock
    // minutes so the caller can use the native timezone without network data.
    let days = (utc_millis / 86_400_000) as i64;
    let (year, month, day) = civil_from_days(days);
    let leap = (year % 4 == 0 && year % 100 != 0) || year % 400 == 0;
    let month_days = [31, if leap {29} else {28},31,30,31,30,31,31,30,31,30,31];
    let day_of_year = month_days[..month.saturating_sub(1) as usize].iter().sum::<i32>() + day as i32;
    let sunrise = solar_event_utc(day_of_year as f64, latitude, longitude, true);
    let sunset = solar_event_utc(day_of_year as f64, latitude, longitude, false);
    match (sunrise, sunset) {
        (Err(is_night), _) | (_, Err(is_night)) => is_night,
        (Ok(sunrise), Ok(sunset)) => {
            let local_now = ((utc_millis / 60_000) as i64 + timezone_offset_minutes).rem_euclid(1440) as f64;
            let sunrise = (sunrise * 60.0 + timezone_offset_minutes as f64).rem_euclid(1440.0);
            let sunset = (sunset * 60.0 + timezone_offset_minutes as f64).rem_euclid(1440.0);
            if sunrise < sunset { local_now < sunrise || local_now >= sunset } else { local_now >= sunset && local_now < sunrise }
        }
    }
}

fn solar_event_utc(day: f64, latitude: f64, longitude: f64, sunrise: bool) -> Result<f64, bool> {
    let lng_hour = longitude / 15.0;
    let t = day + (if sunrise {6.0} else {18.0} - lng_hour) / 24.0;
    let m = 0.9856 * t - 3.289;
    let mut l = m + 1.916 * (m.to_radians().sin()) + 0.020 * (2.0*m.to_radians()).sin() + 282.634;
    l = l.rem_euclid(360.0);
    let mut ra = (0.91764 * l.to_radians().tan()).atan().to_degrees().rem_euclid(360.0);
    ra += (l / 90.0).floor() * 90.0 - (ra / 90.0).floor() * 90.0;
    ra /= 15.0;
    let sin_dec = 0.39782 * l.to_radians().sin();
    let cos_dec = (1.0 - sin_dec * sin_dec).sqrt();
    let cos_h = (90.833_f64.to_radians().cos() - sin_dec * latitude.to_radians().sin()) / (cos_dec * latitude.to_radians().cos());
    if cos_h > 1.0 { return Err(true); }
    if cos_h < -1.0 { return Err(false); }
    let h = (if sunrise {360.0 - cos_h.acos().to_degrees()} else {cos_h.acos().to_degrees()}) / 15.0;
    let local_mean = h + ra - 0.06571 * t - 6.622;
    Ok((local_mean - lng_hour).rem_euclid(24.0))
}

fn civil_from_days(days_since_epoch: i64) -> (i64, u32, u32) {
    let z = days_since_epoch + 719_468;
    let era = if z >= 0 { z } else { z - 146_096 } / 146_097;
    let doe = (z - era * 146_097) as u32;
    let yoe = (doe - doe/1460 + doe/36524 - doe/146096) / 365;
    let mut year = yoe as i64 + era * 400;
    let doy = doe - (365*yoe + yoe/4 - yoe/100);
    let mp = (5*doy + 2) / 153;
    let day = doy - (153*mp+2)/5 + 1;
    let month = (mp as i32 + if mp < 10 {3} else {-9}) as u32;
    year += i64::from(month <= 2);
    (year,month,day)
}

fn apply_named_color_schemes(data: &CompiledData, theme: &mut Value, diagnostics: &mut Vec<Value>) {
    for (name_field, palette, background, text) in [
        ("darkColorScheme", "dark", "darkSchemeBackgroundColor", "darkSchemeTextColor"),
        ("lightColorScheme", "light", "lightSchemeBackgroundColor", "lightSchemeTextColor"),
    ] {
        let name = theme[name_field].as_str().unwrap_or("Default");
        if name == "Default" { continue; }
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
        ("--darkreader-neutral-background", "--gribble-appearance-neutral-background"),
        ("--darkreader--neutral-background", "--gribble-appearance-neutral-background"),
        ("--darkreader-neutral-text", "--gribble-appearance-neutral-text"),
        ("--darkreader-neutral-text-color", "--gribble-appearance-neutral-text"),
        ("--darkreader-neutral-color", "--gribble-appearance-foreground"),
        ("--darkreader-selection-background", "--gribble-appearance-selection-background"),
        ("--darkreader-selection-text", "--gribble-appearance-selection-text"),
    ] { result = result.replace(from,to); }
    // Dark Reader-generated per-site variables refer to an authored variable
    // that the native paint resolver already transforms.
    for prefix in ["--darkreader-bg--", "--darkreader-text--", "--darkreader-border--"] {
        let mut offset = 0;
        while let Some(found) = result[offset..].find(prefix) {
            let start = offset + found;
            let name_start = start + prefix.len();
            let end = result[name_start..].find(|c: char| !(c.is_ascii_alphanumeric() || c == '-' || c == '_')).map(|n| name_start+n).unwrap_or(result.len());
            if end == name_start { offset = name_start; continue; }
            result.replace_range(start..end, &format!("--{}", &result[name_start..end]));
            offset = start + result[start..].find(|c: char| !(c.is_ascii_alphanumeric() || c == '-' || c == '_')).unwrap_or(result.len()-start);
            if offset >= result.len() { break; }
        }
    }
    result
}

fn evaluate(request: &Value) -> Result<Value,String> {
    let (options, mut diagnostics) = normalize_options(request.get("options").ok_or("evaluate requires options")?)?;
    let data_id = field_string(request,"dataId").ok_or("evaluate requires dataId")?;
    let data = {
        let cache = cache().lock().unwrap_or_else(|e| e.into_inner());
        cache.iter().find(|data| data.id == data_id).cloned().ok_or("Compatibility data revision is not loaded")?
    };
    let local_data = local_fix_data(&options["localFixes"])?;
    let url = field_string(request,"url").ok_or("evaluate requires url")?;
    if url.len() > 8192 { return Err("Evaluation URL exceeds 8192 bytes".into()); }
    let is_top_frame = request.get("isTopFrame").and_then(Value::as_bool).ok_or("evaluate requires isTopFrame")?;
    let parsed = basic_parse(url, BasicParseOptions::new()).ok_or("Evaluation URL is invalid")?;
    let scheme = parsed.scheme();
    if !["http","https","file","about"].contains(&scheme) { return Err("Evaluation URL scheme is unsupported".into()); }
    let url = parsed.serialize(ExcludeFragment::Yes).to_owned();
    let site_url = field_string(request,"topURL").unwrap_or(&url);
    if site_url.len() > 8192 { return Err("topURL exceeds 8192 bytes".into()); }
    let site_url_parsed = basic_parse(site_url, BasicParseOptions::new()).ok_or("topURL is invalid")?;
    let site_url = site_url_parsed.serialize(ExcludeFragment::Yes).to_owned();
    let mut theme = options["theme"].clone();
    apply_named_color_schemes(&data, &mut theme, &mut diagnostics);
    for custom in options["customThemes"].as_array().into_iter().flatten() {
        if normalize_patterns(custom.get("url"),"customThemes.url")?.iter().any(|p| pattern_match(&site_url,p)) {
            theme = custom["theme"].clone();
            break;
        }
    }
    let enabled_by_default = options["enabledByDefault"].as_bool().unwrap_or(true);
    let explicit = match request.get("hostOverride") { None | Some(Value::Null) => None, Some(Value::Bool(value)) => Some(*value), Some(_) => return Err("hostOverride must be boolean".into()) };
    let requested_enabled = request.get("enabled").and_then(Value::as_bool).ok_or("evaluate requires enabled")?;
    let mut enabled = explicit.unwrap_or(requested_enabled && enabled_by_default);
    let mut reason = if explicit.is_some() {"explicit-host-choice"} else {"default"};
    if explicit.is_none() {
        if list_matches(&site_url, &normalize_patterns(options.get("disabledFor"),"disabledFor")?) { enabled = false; reason = "disabled-for-site"; }
        else if list_matches(&site_url, &normalize_patterns(options.get("enabledFor"),"enabledFor")?) { enabled = true; reason = "enabled-for-site"; }
    }
    let dark_site = data.dark_sites.iter().chain(local_data.iter().flat_map(|local| local.dark_sites.iter())).any(|p| pattern_match(&site_url,p));
    if explicit.is_none() && enabled && dark_site { enabled = false; reason = "site-already-dark"; }
    if explicit.is_none() && options["detectDarkTheme"].as_bool().unwrap_or(true) && request.get("detectedDarkTheme").and_then(Value::as_bool).unwrap_or(false) { enabled = false; reason = "native-dark-theme-detected"; }
    if request.get("isPDF").and_then(Value::as_bool).unwrap_or(false) && !options["enableForPDF"].as_bool().unwrap_or(true) { enabled = false; reason = "pdf-disabled"; }
    if scheme == "file" && !options["enableForFilePages"].as_bool().unwrap_or(false) { enabled = false; reason = "file-pages-disabled"; }
    if explicit.is_none() {
        let local_minutes = request.get("localMinutes").and_then(Value::as_u64).ok_or("evaluate requires localMinutes")?;
        if local_minutes > 1439 { return Err("localMinutes must be 0 through 1439".into()); }
        let timezone_offset = request.get("timezoneOffsetMinutes").and_then(Value::as_i64).ok_or("evaluate requires timezoneOffsetMinutes")?;
        if !(-840..=840).contains(&timezone_offset) { return Err("timezoneOffsetMinutes is out of range".into()); }
        apply_clock(&data, &options["automation"], &options["time"], &options["location"], request.get("systemDark").and_then(Value::as_bool).unwrap_or(false), local_minutes, request.get("utcMillis").and_then(Value::as_u64).ok_or("evaluate requires utcMillis")?, timezone_offset, &mut enabled, &mut theme, &mut diagnostics)?;
        if options["automation"]["enabled"].as_bool().unwrap_or(false) { reason = "automation"; }
    }
    let mut dynamic_matches = matching_fixes(&data,&data.dynamic,&url);
    let mut inversion_matches = matching_fixes(&data,&data.inversion,&url);
    let mut static_matches = matching_fixes(&data,&data.static_theme,&url);
    let mut detector_matches = matching_fixes(&data,&data.detector,&url);
    if let Some(local) = &local_data {
        dynamic_matches.extend(matching_fixes(local,&local.dynamic,&url));
        inversion_matches.extend(matching_fixes(local,&local.inversion,&url));
        static_matches.extend(matching_fixes(local,&local.static_theme,&url));
        detector_matches.extend(matching_fixes(local,&local.detector,&url));
    }
    let mut css = String::new();
    let user_stylesheet = theme.get("stylesheet").and_then(Value::as_str).unwrap_or("");
    if css.len().saturating_add(user_stylesheet.len()) > MAX_CSS { return Err("User stylesheet exceeds 128 KiB".into()); }
    css.push_str(user_stylesheet);
    if !user_stylesheet.is_empty() { css.push('\n'); }
    for fix in dynamic_matches.iter().chain(inversion_matches.iter()).chain(static_matches.iter()) {
        if let Some(text) = fix.commands.get("CSS") {
            if css.len().saturating_add(text.len()) > MAX_CSS { return Err("Matched compatibility CSS exceeds 128 KiB".into()); }
            css.push_str(text); css.push('\n');
        }
    }
    // Native paint transforms authored colors; strip the extension interpolation wrapper.
    css = strip_color_wrappers(&css);
    css = rewrite_compatibility_variables(&css);
    if !css.is_empty() && !css.ends_with('\n') { css.push('\n'); }
    let (invert,no_invert,ignore_inline,ignore_images,ignore_css_url) = collect_selector_lists(&dynamic_matches,&inversion_matches);
    let detector_hints = detector_matches.iter().map(|fix| {
        let mut hint = Map::new();
        hint.insert("url".into(),json!(fix.patterns));
        for (command,key) in [("TARGET","target"),("MATCH","match"),("NO DARK THEME","noDarkTheme"),("SYSTEM THEME","systemTheme"),("IFRAME","iframe")] {
            if let Some(value) = fix.commands.get(command) {
                if key == "target" { hint.insert(key.into(),json!(value)); }
                else if key == "noDarkTheme" || key == "systemTheme" { hint.insert(key.into(),json!(true)); }
                else { hint.insert(key.into(),json!(parse_array(value))); }
            }
        }
        Value::Object(hint)
    }).collect::<Vec<_>>();
    if !enabled { css.clear(); }
    diagnostics.extend(Vec::<Value>::new());
    // This policy checkpoint supplies matched compatibility CSS and complete
    // effective theme/options. Engine-generated root transforms are emitted by
    // the follow-up stylesheet implementation artifact.
    if enabled && theme["engine"] != "dynamicTheme" {
        diagnostics.push(json!({"field":"theme.engine","message":"Engine stylesheet generation is pending the next policy artifact; native dynamic paint remains available."}));
    }
    Ok(json!({"ok":true,"enabled":enabled,"reason":reason,"engine":theme["engine"],"theme":theme,"stylesheet":css,"invert":invert,"noInvert":no_invert,"ignoreInlineStyle":ignore_inline,"ignoreImageAnalysis":ignore_images,"ignoreCSSURL":ignore_css_url,"detectorHints":detector_hints,"diagnostics":diagnostics,"dataId":data.id,"isTopFrame":is_top_frame}))
}

fn collect_selector_lists(dynamic: &[SiteFix], inversion: &[SiteFix]) -> (Vec<String>,Vec<String>,Vec<String>,Vec<String>,Vec<String>) {
    let mut invert = Vec::new(); let mut no_invert = Vec::new(); let mut inline = Vec::new(); let mut images = Vec::new(); let mut css_urls = Vec::new();
    for fix in dynamic { for (command,out) in [("INVERT",&mut invert),("IGNORE INLINE STYLE",&mut inline),("IGNORE IMAGE ANALYSIS",&mut images),("IGNORE CSS URL",&mut css_urls)] { if let Some(value)=fix.commands.get(command) { out.extend(parse_array(value)); } } }
    for fix in inversion { for (command,out) in [("INVERT",&mut invert),("NO INVERT",&mut no_invert)] { if let Some(value)=fix.commands.get(command) { out.extend(parse_array(value)); } } }
    (dedup(invert),dedup(no_invert),dedup(inline),dedup(images),dedup(css_urls))
}

fn dedup(values: Vec<String>) -> Vec<String> { let mut seen = std::collections::HashSet::new(); values.into_iter().filter(|value| seen.insert(value.clone())).collect() }

fn strip_color_wrappers(css: &str) -> String {
    let mut out = String::with_capacity(css.len());
    let mut rest = css;
    while let Some(start) = rest.find("${") {
        out.push_str(&rest[..start]);
        if let Some(end) = rest[start+2..].find('}') {
            out.push_str(&rest[start+2..start+2+end]);
            rest = &rest[start+3+end..];
        } else { out.push_str(&rest[start..]); return out; }
    }
    out.push_str(rest);
    out
}

fn load_data(request: &Value) -> Result<Value,String> {
    let files = request.get("files").and_then(Value::as_object).ok_or("loadData requires a files object")?;
    if files.len() != DATA_FILES.len() { return Err("loadData requires exactly the six supported files".into()); }
    let mut owned = HashMap::new();
    for name in DATA_FILES {
        let text = files.get(name).and_then(Value::as_str).ok_or_else(|| format!("{name} must be text"))?;
        if text.len() > MAX_FILE { return Err(format!("{name} exceeds 2 MiB")); }
        owned.insert(name.to_owned(), text.to_owned());
    }
    let data = compile_data(owned)?;
    Ok(json!({"ok":true,"dataId":data.id,"schemes":data.schemes,"counts":data.counts,"diagnostics":[]}))
}

pub fn process(input: &[u8]) -> Vec<u8> {
    if input.len() > MAX_REQUEST { return err("Appearance request exceeds 8 MiB").to_string().into_bytes(); }
    let parsed = match serde_json::from_slice::<Value>(input) { Ok(value) => value, Err(_) => return err("Appearance request is not valid JSON").to_string().into_bytes() };
    let result = match field_string(&parsed,"operation") {
        Some("defaults") => success(Map::from_iter([("options".into(),defaults())])),
        Some("normalize") => match normalize_options(parsed.get("options").unwrap_or(&Value::Null)) {
            Ok((options,diagnostics)) => success(Map::from_iter([("options".into(),options),("diagnostics".into(),json!(diagnostics))])),
            Err(message) => err(message),
        },
        Some("loadData") => load_data(&parsed).unwrap_or_else(err),
        Some("evaluate") => evaluate(&parsed).unwrap_or_else(err),
        Some("import") => err("Import support is provided by the policy-v2 operation"),
        Some("export") => err("Export support is provided by the policy-v2 operation"),
        _ => err("Unknown appearance operation"),
    };
    let output = result.to_string();
    if output.len() > MAX_REQUEST { return err("Appearance response exceeds 8 MiB").to_string().into_bytes(); }
    output.into_bytes()
}

#[cfg(test)]
mod tests {
    use super::*;

    fn sample_files() -> HashMap<String,String> {
        HashMap::from([
            ("dark-sites.config".into(),"dark.example".into()),
            ("detector-hints.config".into(),"example.com\n\nNO DARK THEME\n".into()),
            ("dynamic-theme-fixes.config".into(),"*\n\nCSS\nbody { color: ${#fff}; }\n\nINVERT\nimg.logo".into()),
            ("inversion-fixes.config".into(),"example.com\n\nNO INVERT\nimg.keep".into()),
            ("static-themes.config".into(),"*\n\nNO COMMON\n".into()),
            ("color-schemes.drconf".into(),"Default\n\nDARK\nbackground: #000000\ntext: #ffffff\n\nLIGHT\nbackground: #ffffff\ntext: #000000\n".into()),
        ])
    }

    #[test]
    fn normalizes_defaults_and_rejects_nonfinite_or_invalid_ranges() {
        let (normalized, diagnostics) = normalize_options(&json!({"theme":{"brightness":125.5}})).unwrap();
        assert_eq!(normalized["theme"]["brightness"], json!(125.5));
        assert_eq!(normalized["theme"]["lightSchemeBackgroundColor"], json!("#dcdad7"));
        assert!(diagnostics.is_empty());
        assert!(normalize_options(&json!({"theme":{"brightness":201}})).is_err());
        assert!(normalize_options(&json!({"theme":{"contrast":"NaN"}})).is_err());
    }

    #[test]
    fn data_load_is_atomic_and_reuses_identical_revision() {
        let files = sample_files();
        let data = compile_data(files.clone()).unwrap();
        let repeated = compile_data(files).unwrap();
        assert_eq!(data.id, repeated.id);
        let mut invalid = sample_files(); invalid.remove("static-themes.config");
        assert!(compile_data(invalid).is_err());
        assert_eq!(data.counts["dynamicFixes"], json!(1));
    }

    #[test]
    fn matching_supports_domain_path_scheme_port_and_star_rules() {
        assert!(pattern_match("https://www.example.com/path/one", "example.com/path"));
        assert!(!pattern_match("https://docs.example.com/path/one", "example.com/path"));
        assert!(pattern_match("http://example.com:8080/a", "http://example.com:8080/a"));
        assert!(!pattern_match("https://example.com/a", "http://example.com/a"));
        assert!(pattern_match("https://example.com/a/b", "example.com/a/*"));
        assert!(pattern_match("https://x.example.com/a", "*.example.com"));
        assert!(pattern_match("https://www.example.com/a", "example.com"));
        assert!(!pattern_match("https://x.example.com/a", "example.com"));
        assert!(pattern_match("http://[::1]/a", "http://[::1]/a"));
        assert!(!pattern_match("https://badexample.com/a", "example.com"));
        assert!(pattern_match("https://example.com/report/42", r#"/example\.com\/report\/\d+$/"#));
        assert!(!pattern_match("https://example.com/report/42/extra", r#"/example\.com\/report\/\d+$/"#));
        assert!(validate_pattern("/example\\.com(?=\\/report)/").is_err());
    }

    #[test]
    fn evaluation_returns_native_enabled_reason_effective_theme_and_exceptions() {
        let data = compile_data(sample_files()).unwrap();
        cache().lock().unwrap().push_front(Arc::new(data.clone()));
        let options = defaults();
        let result = evaluate(&json!({"dataId":data.id,"options":options,"url":"https://www.example.com/","isTopFrame":true,"enabled":true,"systemDark":false,"localMinutes":600,"utcMillis":0,"timezoneOffsetMinutes":0})).unwrap();
        assert_eq!(result["enabled"], json!(true));
        assert_eq!(result["engine"], json!("dynamicTheme"));
        assert_eq!(result["noInvert"][0], json!("img.keep"));
        assert!(result["stylesheet"].as_str().unwrap().contains("color: #fff"));
    }

    #[test]
    fn local_fixes_are_validated_cached_and_applied_without_rebuilding_remote_data() {
        let local = json!({"darkSites":"local-dark.example","dynamic":"local.example\n\nINVERT\nimg.logo"});
        validate_local_fixes(&local).unwrap();
        let first = local_fix_data(&local).unwrap().unwrap();
        let second = local_fix_data(&local).unwrap().unwrap();
        assert_eq!(first.id, second.id);
        assert!(first.dark_sites.contains(&"local-dark.example".to_owned()));
        assert_eq!(matching_fixes(&first, &first.dynamic, "https://www.local.example/").len(), 1);
        let invalid = json!({"dynamic":"local.example\n\nUNKNOWN COMMAND\nimg"});
        assert!(validate_local_fixes(&invalid).is_err());

        let unknown_after_valid = json!({"dynamic":"local.example\n\nINVERT\nimg.logo\n\nUNKNOWN COMMAND\nother"});
        assert!(validate_local_fixes(&unknown_after_valid).unwrap_err().contains("Unsupported site-fix command"));
        let empty_selector = json!({"dynamic":"local.example\n\nINVERT\n, .logo"});
        assert!(validate_local_fixes(&empty_selector).unwrap_err().contains("empty entry"));
        let unbalanced_selector = json!({"dynamic":"local.example\n\nIGNORE CSS URL\nhttps://cdn.example/[("});
        assert!(validate_local_fixes(&unbalanced_selector).is_err());
        let invalid_css = json!({"dynamic":"local.example\n\nCSS\n.logo { color: red;"});
        let invalid_css_error = validate_local_fixes(&invalid_css).unwrap_err();
        assert!(invalid_css_error.contains("block"), "{invalid_css_error}");
        let valid_css = json!({"dynamic":"local.example\n\nCSS\n.LOGO { color: red; }"});
        validate_local_fixes(&valid_css).unwrap();
    }

    #[test]
    fn pinned_full_corpus_parses_and_exposes_all_directive_families() {
        let files = HashMap::from([
            ("dark-sites.config".into(), include_str!("../../../../Base/res/ladybird/dark-appearance/dark-sites.config").to_owned()),
            ("detector-hints.config".into(), include_str!("../../../../Base/res/ladybird/dark-appearance/detector-hints.config").to_owned()),
            ("dynamic-theme-fixes.config".into(), include_str!("../../../../Base/res/ladybird/dark-appearance/dynamic-theme-fixes.config").to_owned()),
            ("inversion-fixes.config".into(), include_str!("../../../../Base/res/ladybird/dark-appearance/inversion-fixes.config").to_owned()),
            ("static-themes.config".into(), include_str!("../../../../Base/res/ladybird/dark-appearance/static-themes.config").to_owned()),
            ("color-schemes.drconf".into(), include_str!("../../../../Base/res/ladybird/dark-appearance/color-schemes.drconf").to_owned()),
        ]);
        let data = compile_data(files).expect("pinned complete Dark Reader corpus must parse");
        assert_eq!(data.dark_sites.len(), 1315);
        assert!(data.detector.len() > 100);
        assert!(data.dynamic.len() > 1000);
        assert!(data.inversion.len() > 100);
        assert_eq!(data.static_theme.len(), 8);
        assert_eq!(data.schemes["dark"]["Default"]["backgroundColor"], json!("#181a1b"));
        assert_eq!(data.schemes["light"]["Default"]["backgroundColor"], json!("#dcdad7"));
        assert!(data.indices.len() > 500);
    }

    #[test]
    fn dark_site_and_explicit_host_choice_precedence_are_distinct() {
        let mut files = sample_files(); files.insert("dark-sites.config".into(), "dark.example".into());
        let data = compile_data(files).unwrap(); cache().lock().unwrap().push_front(Arc::new(data.clone()));
        let options = defaults();
        let automatic = evaluate(&json!({"dataId":data.id,"options":options,"url":"https://dark.example/","isTopFrame":true,"enabled":true,"systemDark":false,"localMinutes":1,"utcMillis":0,"timezoneOffsetMinutes":0})).unwrap();
        assert_eq!(automatic["enabled"], json!(false));
        let explicit = evaluate(&json!({"dataId":data.id,"options":options,"url":"https://dark.example/","isTopFrame":true,"enabled":true,"hostOverride":true,"systemDark":false,"localMinutes":1,"utcMillis":0,"timezoneOffsetMinutes":0})).unwrap();
        assert_eq!(explicit["enabled"], json!(true));
        assert_eq!(explicit["reason"], json!("explicit-host-choice"));
    }
}
