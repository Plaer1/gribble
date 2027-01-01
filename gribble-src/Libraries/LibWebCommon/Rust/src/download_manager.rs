/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

//! Bounded, side-effect-free download planning shared by the native UI and service.
//! Behavior is informed by DownThemAll! 4.16.1 (MIT); see DOWNLOAD_MANAGER_NOTICE.txt in this crate.

use std::collections::{HashMap, HashSet};
use std::sync::OnceLock;

use liburl_rust::origin::Host;
use liburl_rust::url::{BasicParseOptions, ExcludeFragment, HostKind, basic_parse};
use regex::{Regex, RegexBuilder};
use serde_json::{Map, Value, json};

const MAX_INPUT_BYTES: usize = 8 * 1024 * 1024;
const MAX_TEXT_BYTES: usize = 64 * 1024;
const MAX_STRING_BYTES: usize = 8 * 1024;
const MAX_CANDIDATES: usize = 10_000;
const MAX_REGEX_WORK: usize = 64 * 1024 * 1024;
const MAX_GLOB_WORK: usize = 64 * 1024 * 1024;
const MAX_OUTPUT_BYTES: usize = 8 * 1024 * 1024;
const MAX_BATCH_ITEMS: usize = 10_000;
const MAX_PRESETS: usize = 128;

// Keep the first range anchored at zero. The existing transfer already owns the
// prefix through next_offset, and the ranges partition the remaining bytes.
pub fn plan_download_segments(
    total_size: u64,
    next_offset: u64,
    maximum_connections: u32,
    minimum_size_to_split: u64,
    minimum_segment_size: u64,
) -> impl Iterator<Item = (u64, u64)> {
    let remaining = total_size.saturating_sub(next_offset);
    let count = if total_size < minimum_size_to_split {
        0
    } else {
        remaining
            .checked_div(minimum_segment_size)
            .unwrap_or(0)
            .min(u64::from(maximum_connections))
    };
    let count = if count < 2 { 0 } else { count };
    let segment_size = remaining.checked_div(count).unwrap_or(0);
    (0..count).map(move |index| {
        let start = if index == 0 {
            0
        } else {
            next_offset + index * segment_size
        };
        let end = if index == count - 1 {
            total_size - 1
        } else {
            next_offset + (index + 1) * segment_size - 1
        };
        (start, end)
    })
}

pub fn retry_backoff_ms(base_delay_ms: u32, retries: u8) -> u32 {
    let delay = u64::from(base_delay_ms) << retries.min(5);
    delay.min(60_000) as u32
}

#[derive(Clone, Debug)]
struct Candidate {
    url: String,
    kind: String,
    filename: String,
    source_filename: String,
    title: String,
    description: String,
    page_title: String,
    referrer: String,
    mime: String,
    view_id: Option<u64>,
    source_url: String,
}

fn error(message: &str) -> Value {
    json!({ "ok": false, "error": message })
}

fn string_field<'a>(value: &'a Value, key: &str) -> Option<&'a str> {
    value.get(key).and_then(Value::as_str)
}

fn bounded_string(value: Option<&str>, max: usize, field: &str) -> Result<String, String> {
    let value = value.unwrap_or_default();
    if value.len() > max {
        return Err(format!("{field} exceeds the {max}-byte limit"));
    }
    if value
        .chars()
        .any(|character| character.is_control() && character != '\t' && character != '\n')
    {
        return Err(format!("{field} contains a control character"));
    }
    Ok(value.to_owned())
}

fn normalize_url(input: &str) -> Result<String, String> {
    if input.is_empty() || input.len() > MAX_STRING_BYTES {
        return Err("URL is empty or exceeds the size limit".to_owned());
    }
    if input.chars().any(char::is_control) || input.chars().any(char::is_whitespace) {
        return Err("URL contains whitespace or control characters".to_owned());
    }
    let url =
        basic_parse(input, BasicParseOptions::new()).ok_or_else(|| "URL is invalid".to_owned())?;
    if !matches!(url.scheme(), "http" | "https") || url.serialized_host().is_none_or(str::is_empty)
    {
        return Err("Only absolute HTTP and HTTPS URLs are supported".to_owned());
    }
    if url.includes_credentials() {
        return Err("URLs containing credentials are not supported".to_owned());
    }
    Ok(url.serialize(ExcludeFragment::Yes).to_owned())
}

fn normalize_source_url(input: &str) -> Result<String, String> {
    if input.is_empty()
        || input.len() > MAX_STRING_BYTES
        || input
            .chars()
            .any(|character| character.is_control() || character.is_whitespace())
    {
        return Err(
            "Source URL is empty, too long, or contains whitespace/control characters".to_owned(),
        );
    }
    let url = basic_parse(input, BasicParseOptions::new())
        .ok_or_else(|| "Source URL is invalid".to_owned())?;
    if !matches!(url.scheme(), "http" | "https" | "about") || url.includes_credentials() {
        return Err(
            "Source URL must use HTTP, HTTPS, or a browser about: URL without credentials"
                .to_owned(),
        );
    }
    Ok(url.serialize(ExcludeFragment::Yes).to_owned())
}

fn candidate_from_value(value: &Value) -> Result<Candidate, String> {
    parse_candidate(value, normalize_url, normalize_source_url)
}

fn parse_candidate<'a>(
    value: &'a Value,
    mut normalize_referrer: impl FnMut(&'a str) -> Result<String, String>,
    mut normalize_source: impl FnMut(&'a str) -> Result<String, String>,
) -> Result<Candidate, String> {
    let url = normalize_url(
        string_field(value, "url").ok_or_else(|| "Candidate is missing its URL".to_owned())?,
    )?;
    let kind = string_field(value, "kind").unwrap_or("link");
    if !matches!(kind, "link" | "media" | "text") {
        return Err("Candidate kind must be link, media, or text".to_owned());
    }
    let filename = bounded_string(
        string_field(value, "filename").or_else(|| string_field(value, "fileName")),
        1024,
        "filename",
    )?;
    let source_filename = match string_field(value, "sourceFilename") {
        Some(value) if !value.is_empty() => bounded_string(Some(value), 1024, "sourceFilename")?,
        _ => filename.clone(),
    };
    Ok(Candidate {
        url,
        kind: kind.to_owned(),
        filename,
        source_filename,
        title: bounded_string(string_field(value, "title"), 1024, "title")?,
        description: bounded_string(string_field(value, "description"), 2048, "description")?,
        page_title: bounded_string(string_field(value, "pageTitle"), 1024, "pageTitle")?,
        referrer: match string_field(value, "referrer").or_else(|| string_field(value, "referer")) {
            Some(value) if !value.is_empty() => normalize_referrer(value)?,
            _ => String::new(),
        },
        mime: bounded_string(string_field(value, "mime"), 256, "mime")?
            .split(';')
            .next()
            .unwrap_or_default()
            .trim()
            .to_ascii_lowercase(),
        view_id: match value.get("viewId") {
            None | Some(Value::Null) => None,
            Some(value) => Some(
                value
                    .as_u64()
                    .ok_or_else(|| "viewId must be an unsigned 64-bit integer".to_owned())?,
            ),
        },
        source_url: match string_field(value, "sourceUrl") {
            Some(value) if !value.is_empty() => normalize_source(value)?,
            _ => String::new(),
        },
    })
}

fn candidate_json(candidate: &Candidate) -> Value {
    let mut object = Map::new();
    object.insert("url".to_owned(), json!(candidate.url));
    object.insert("kind".to_owned(), json!(candidate.kind));
    if !candidate.source_filename.is_empty() {
        object.insert("sourceFilename".to_owned(), json!(candidate.source_filename));
    }
    for (key, value) in [
        ("filename", &candidate.filename),
        ("title", &candidate.title),
        ("description", &candidate.description),
        ("pageTitle", &candidate.page_title),
        ("referrer", &candidate.referrer),
        ("mime", &candidate.mime),
        ("sourceUrl", &candidate.source_url),
    ] {
        if !value.is_empty() {
            object.insert(key.to_owned(), json!(value));
        }
    }
    if let Some(view_id) = candidate.view_id {
        object.insert("viewId".to_owned(), json!(view_id));
    }
    Value::Object(object)
}

fn optional_u32_field(value: &Value, key: &str) -> Result<Option<u64>, String> {
    match value.get(key) {
        None => Ok(None),
        Some(value) => value
            .as_u64()
            .filter(|number| *number <= u32::MAX as u64)
            .map(Some)
            .ok_or_else(|| format!("{key} must be an unsigned 32-bit integer")),
    }
}

fn valid_date_parts(value: &Value) -> Option<Value> {
    let object = value.as_object()?;
    let bounds = [
        ("y", 1, 9999),
        ("m", 1, 12),
        ("d", 1, 31),
        ("hh", 0, 23),
        ("mm", 0, 59),
        ("ss", 0, 59),
    ];
    let mut normalized = Map::from_iter([
        ("y".to_owned(), json!(1970)),
        ("m".to_owned(), json!(1)),
        ("d".to_owned(), json!(1)),
        ("hh".to_owned(), json!(0)),
        ("mm".to_owned(), json!(0)),
        ("ss".to_owned(), json!(0)),
    ]);
    for (key, minimum, maximum) in bounds {
        if let Some(value) = object.get(key) {
            let number = value.as_u64()?;
            if number < minimum || number > maximum {
                return None;
            }
            normalized.insert(key.to_owned(), json!(number));
        }
    }
    Some(Value::Object(normalized))
}

fn safe_records(records: &[Value]) -> (Vec<Value>, Vec<Value>) {
    let mut items = Vec::new();
    let mut warnings = Vec::new();
    if records.len() > MAX_CANDIDATES {
        return (
            items,
            vec![json!({"index": 0, "error": "Record count exceeds the 10000-item limit"})],
        );
    }
    for (index, record) in records.iter().enumerate() {
        match candidate_from_value(record) {
            Ok(candidate) => {
                let mut normalized = candidate_json(&candidate);
                if let Some(object) = normalized.as_object_mut() {
                    for (input_key, output_key) in [
                        ("mask", "mask"),
                        ("subfolder", "subfolder"),
                        ("name", "name"),
                    ] {
                        if let Some(value) = record.get(input_key) {
                            let Some(text) = value.as_str() else {
                                warnings.push(json!({"index": index, "warning": format!("{input_key} must be text and was omitted")}));
                                continue;
                            };
                            let max = if input_key == "mask" { 2048 } else { 1024 };
                            if text.len() > max || text.chars().any(char::is_control) {
                                warnings.push(json!({"index": index, "warning": format!("{input_key} was invalid and was omitted")}));
                                continue;
                            }
                            object.insert(output_key.to_owned(), json!(text));
                        }
                    }
                    for key in ["batch", "idx"] {
                        if let Some(value) = record.get(key) {
                            match value.as_u64().filter(|number| *number <= u32::MAX as u64) {
                                Some(number) => { object.insert(key.to_owned(), json!(number)); }
                                None => warnings.push(json!({"index": index, "warning": format!("{key} must be an unsigned 32-bit integer and was omitted")})),
                            }
                        }
                    }
                    if let Some(value) = record.get("startDate") {
                        match value.as_u64().filter(|number| *number > 0) {
                            Some(number) => { object.insert("startDate".to_owned(), json!(number)); }
                            None => warnings.push(json!({"index": index, "warning": "startDate must be a positive millisecond timestamp and was omitted"})),
                        }
                    }
                    if let Some(value) = record.get("dateParts") {
                        match valid_date_parts(value) {
                            Some(parts) => { object.insert("dateParts".to_owned(), parts); }
                            None => warnings.push(json!({"index": index, "warning": "dateParts was invalid and was omitted"})),
                        }
                    }
                }
                items.push(normalized);
            }
            Err(reason) => warnings.push(json!({"index": index, "error": reason})),
        }
    }
    (items, warnings)
}

struct PatternMatcher {
    expressions: Vec<Regex>,
    extensions: Vec<String>,
    mime_types: Vec<String>,
    types: Vec<String>,
}

fn parse_regex(source: &str) -> Result<Regex, String> {
    if source.len() > 256 {
        return Err("Filter expression exceeds the 256-byte limit".to_owned());
    }
    let (pattern, ignore_case) = if source.starts_with('/') {
        let end = source
            .rfind('/')
            .filter(|end| *end > 0)
            .ok_or_else(|| "Malformed /expression/flags filter".to_owned())?;
        let trailing = &source[end + 1..];
        if trailing.chars().any(|flag| flag != 'i') || trailing.matches('i').count() > 1 {
            return Err("Only one i regular-expression flag is supported".to_owned());
        }
        (&source[1..end], trailing.contains('i'))
    } else {
        (source, true)
    };
    RegexBuilder::new(pattern)
        .case_insensitive(ignore_case)
        .size_limit(1024 * 1024)
        .dfa_size_limit(2 * 1024 * 1024)
        .build()
        .map_err(|_| "Filter expression is invalid or exceeds the compiled-size limit".to_owned())
}

fn parse_filter_expressions(source: &str) -> Result<Vec<Regex>, String> {
    if source.len() > 256 {
        return Err("Filter expression exceeds the 256-byte limit".to_owned());
    }
    let expressions = if source.starts_with('/') {
        vec![parse_regex(source)?]
    } else {
        let parts = source.split(',').collect::<Vec<_>>();
        if parts.len() > 32 {
            return Err("Filter expression has too many alternatives".to_owned());
        }
        let mut expressions = Vec::new();
        for part in parts {
            let part = part.trim();
            if part.is_empty() {
                continue;
            }
            let is_glob = part.contains('*') || part.contains('?');
            let mut pattern = String::new();
            if is_glob {
                pattern.push('^');
            }
            for character in part.chars() {
                match character {
                    '*' if is_glob => pattern.push_str(".*"),
                    '?' if is_glob => pattern.push('.'),
                    '\\' | '.' | '+' | '?' | '^' | '$' | '(' | ')' | '[' | ']' | '{' | '}'
                    | '|' | '*' => {
                        pattern.push('\\');
                        pattern.push(character);
                    }
                    _ => pattern.push(character),
                }
            }
            if is_glob {
                pattern.push('$');
            }
            expressions.push(compile_regex_pattern(&pattern, true)?);
        }
        expressions
    };
    if expressions.is_empty() {
        return Err("Filter expression is empty".to_owned());
    }
    Ok(expressions)
}

fn compile_regex_pattern(pattern: &str, ignore_case: bool) -> Result<Regex, String> {
    RegexBuilder::new(pattern)
        .case_insensitive(ignore_case)
        .size_limit(1024 * 1024)
        .dfa_size_limit(2 * 1024 * 1024)
        .build()
        .map_err(|_| "Filter expression is invalid or exceeds the compiled-size limit".to_owned())
}

fn build_pattern(value: &Value) -> Result<PatternMatcher, String> {
    let mut extensions = Vec::new();
    let ext_values = value.get("extensions").and_then(Value::as_array);
    if value.get("extensions").is_some() && ext_values.is_none() {
        return Err("Filter extensions must be an array".to_owned());
    }
    if let Some(values) = ext_values {
        if values.len() > 256 {
            return Err("Filter has too many extensions".to_owned());
        }
        for extension in values {
            let Some(extension) = extension.as_str() else {
                return Err("Filter extension must be text".to_owned());
            };
            let extension = extension.trim();
            let extension = extension.strip_prefix("*.").unwrap_or(extension);
            let extension = extension.trim_start_matches('.').to_ascii_lowercase();
            if extension.is_empty()
                || extension.len() > 32
                || !extension.split('.').all(|part| {
                    !part.is_empty()
                        && part.bytes().all(|byte| {
                            byte.is_ascii_alphanumeric() || byte == b'-' || byte == b'_'
                        })
                })
            {
                return Err("Filter extension is invalid".to_owned());
            }
            if !extensions.contains(&extension) {
                extensions.push(extension);
            }
        }
    }
    let mut mime_types = Vec::new();
    let mime_values = value.get("mimeTypes").and_then(Value::as_array);
    if value.get("mimeTypes").is_some() && mime_values.is_none() {
        return Err("Filter MIME types must be an array".to_owned());
    }
    if let Some(values) = mime_values {
        if values.len() > 128 {
            return Err("Filter has too many MIME types".to_owned());
        }
        for mime in values {
            let Some(mime) = mime.as_str() else {
                return Err("MIME type must be text".to_owned());
            };
            let mime = mime.trim().to_ascii_lowercase();
            let Some((major, minor)) = mime.split_once('/') else {
                return Err("MIME type is invalid".to_owned());
            };
            if mime.len() > 128
                || major.is_empty()
                || minor.is_empty()
                || minor.contains('/')
                || !mime.bytes().all(|byte| {
                    byte.is_ascii_alphanumeric() || matches!(byte, b'/' | b'-' | b'+' | b'.' | b'*')
                })
            {
                return Err("MIME type is invalid".to_owned());
            }
            if !mime_types.contains(&mime) {
                mime_types.push(mime);
            }
        }
    }
    let type_values = value.get("types").and_then(Value::as_array);
    if value.get("types").is_some() && type_values.is_none() {
        return Err("Filter types must be an array".to_owned());
    }
    if type_values.is_some_and(|values| values.len() > 3) {
        return Err("Filter has more than three candidate types".to_owned());
    }
    let types = type_values
        .map(|values| {
            values
                .iter()
                .map(|value| {
                    value
                        .as_str()
                        .map(str::to_owned)
                        .ok_or_else(|| "Filter candidate types must be text".to_owned())
                })
                .collect::<Result<Vec<_>, _>>()
        })
        .transpose()?
        .unwrap_or_else(|| vec!["link".to_owned(), "media".to_owned(), "text".to_owned()]);
    let mut seen_types = HashSet::new();
    if types.is_empty()
        || types
            .iter()
            .any(|kind| {
                !matches!(kind.as_str(), "link" | "media" | "text")
                    || !seen_types.insert(kind.as_str())
            })
    {
        return Err("Filter must contain at least one known candidate type".to_owned());
    }
    if value.get("expression").is_some() && string_field(value, "expression").is_none() {
        return Err("Filter expression must be text".to_owned());
    }
    let expressions = string_field(value, "expression")
        .map(str::trim)
        .filter(|expression| !expression.is_empty())
        .map(parse_filter_expressions)
        .transpose()?
        .unwrap_or_default();
    if expressions.is_empty() && extensions.is_empty() && mime_types.is_empty() {
        return Err("Filter needs an expression, extensions, or MIME types".to_owned());
    }
    Ok(PatternMatcher {
        expressions,
        extensions,
        mime_types,
        types,
    })
}

fn normalize_presets(value: &Value) -> Result<(Vec<Value>, Vec<Value>), String> {
    let presets = value
        .as_array()
        .ok_or_else(|| "presets must be an array".to_owned())?;
    if presets.len() > MAX_PRESETS {
        return Err("Preset count exceeds the 128-item limit".to_owned());
    }
    let mut normalized = Vec::new();
    let mut errors = Vec::new();
    let mut seen = HashSet::new();
    for (index, preset) in presets.iter().enumerate() {
        let result = (|| {
            let id =
                string_field(preset, "id").ok_or_else(|| "Preset ID must be text".to_owned())?;
            if id.is_empty()
                || id.len() > 64
                || !id
                    .bytes()
                    .all(|byte| byte.is_ascii_alphanumeric() || matches!(byte, b'_' | b'-'))
                || !seen.insert(id.to_owned())
            {
                return Err("Preset ID is invalid or duplicated".to_owned());
            }
            let label = bounded_string(string_field(preset, "label"), 128, "preset label")?;
            if label.trim().is_empty() || label.chars().any(char::is_control) {
                return Err("Preset label must be nonempty single-line text".to_owned());
            }
            let matcher = build_pattern(preset)?;
            let extensions = matcher.extensions;
            let mime_types = matcher.mime_types;
            let types = matcher.types;
            if preset.get("active").is_some()
                && preset.get("active").and_then(Value::as_bool).is_none()
            {
                return Err("Preset active flag must be boolean".to_owned());
            }
            let expression = string_field(preset, "expression")
                .unwrap_or_default()
                .trim();
            let mut result = json!({
                "id": id,
                "label": label,
                "extensions": extensions,
                "mimeTypes": mime_types,
                "types": types
            });
            if !expression.is_empty() {
                result["expression"] = json!(expression);
            }
            if let Some(active) = preset.get("active").and_then(Value::as_bool) {
                result["active"] = json!(active);
            }
            Ok(result)
        })();
        match result {
            Ok(preset) => normalized.push(preset),
            Err(reason) => errors.push(json!({"index": index, "error": reason})),
        }
    }
    Ok((normalized, errors))
}

fn validate_presets(request: &Value) -> Result<Value, String> {
    let presets = request
        .get("presets")
        .ok_or_else(|| "presets must be an array".to_owned())?;
    let (presets, errors) = normalize_presets(presets)?;
    Ok(json!({"presets":presets,"count":presets.len(),"errors":errors}))
}

fn candidate_matches_pattern(
    candidate: &Candidate,
    matcher: &PatternMatcher,
) -> Result<bool, String> {
    if !matcher.types.iter().any(|kind| kind == &candidate.kind) {
        return Ok(false);
    }
    let lower_url = candidate.url.to_ascii_lowercase();
    let url_path = lower_url.split(['?', '#']).next().unwrap_or(&lower_url);
    let lower_filename = candidate.filename.to_ascii_lowercase();
    let extension_match = matcher.extensions.iter().any(|extension| {
        let boundary = format!(".{extension}");
        url_path.ends_with(&boundary) || lower_filename.ends_with(&boundary)
    });
    let mime_match = matcher.mime_types.iter().any(|mime| {
        mime == "*/*"
            || (mime.ends_with("/*")
                && candidate
                    .mime
                    .to_ascii_lowercase()
                    .starts_with(&mime[..mime.len() - 1]))
            || mime.eq_ignore_ascii_case(&candidate.mime)
    });
    let mut expression_match = false;
    for regex in &matcher.expressions {
        for text in [
            candidate.url.as_str(),
            candidate.filename.as_str(),
            candidate.title.as_str(),
            candidate.description.as_str(),
        ] {
            if regex_matches(regex, text) {
                expression_match = true;
                break;
            }
        }
        if expression_match {
            break;
        }
    }
    Ok(extension_match || mime_match || expression_match)
}

fn is_unconditional_matcher(matcher: &PatternMatcher) -> bool {
    ["link", "media", "text"]
        .iter()
        .all(|kind| matcher.types.iter().any(|candidate_kind| candidate_kind == kind))
        && matcher.mime_types.iter().any(|mime| mime == "*/*")
}

fn regex_matches(regex: &Regex, input: &str) -> bool {
    regex.is_match(input)
}

fn glob_matches(pattern: &[char], input: &str, work_remaining: &mut usize) -> Result<bool, String> {
    let s = input.to_lowercase().chars().collect::<Vec<_>>();
    let cost = pattern.len().saturating_mul(s.len().max(1));
    if cost > *work_remaining {
        return Err("Glob search exceeded its bounded comparison budget".to_owned());
    }
    *work_remaining -= cost;
    let mut previous = vec![false; s.len() + 1];
    previous[0] = true;
    let mut current = vec![false; s.len() + 1];
    for &token in pattern {
        if token == '*' {
            current[0] = previous[0];
            for index in 1..=s.len() {
                current[index] = previous[index] || current[index - 1];
            }
        } else {
            current[0] = false;
            for index in 1..=s.len() {
                current[index] = previous[index - 1] && (token == '?' || token == s[index - 1]);
            }
        }
        std::mem::swap(&mut previous, &mut current);
    }
    Ok(previous[s.len()])
}

// Collection emits groups of candidates from the same page. Keep just the last
// validated context URL for each field and scope the cache to one planner call.
fn reuse_last_url<'a>(
    normalize: fn(&str) -> Result<String, String>,
) -> impl FnMut(&'a str) -> Result<String, String> {
    let mut last: Option<(&str, String)> = None;
    move |input| {
        if let Some((previous, normalized)) = &last
            && *previous == input
        {
            return Ok(normalized.clone());
        }
        let normalized = normalize(input)?;
        last = Some((input, normalized.clone()));
        Ok(normalized)
    }
}

fn filter(request: &Value) -> Result<Value, String> {
    let candidates = request
        .get("candidates")
        .and_then(Value::as_array)
        .ok_or_else(|| "Filter request needs a candidates array".to_owned())?;
    if candidates.len() > MAX_CANDIDATES {
        return Err("Candidate count exceeds the 10000-item limit".to_owned());
    }
    let query = bounded_string(string_field(request, "query"), 512, "query")?;
    let query_mode = string_field(request, "queryMode").unwrap_or("text");
    if !matches!(query_mode, "text" | "glob" | "regex") {
        return Err("Query mode must be text, glob, or regex".to_owned());
    }
    let query_regex = if !query.is_empty() && query_mode == "regex" {
        Some(parse_regex(&query)?)
    } else {
        None
    };
    let query_glob = query_mode == "glob" && !query.is_empty();
    let presets_value = request.get("presets").cloned().unwrap_or_else(|| json!([]));
    let (presets, preset_errors) = normalize_presets(&presets_value)?;
    if !preset_errors.is_empty() {
        return Err("One or more filter presets are invalid".to_owned());
    }
    let enabled_value = request.get("enabledPresetIds");
    if enabled_value.is_some() && enabled_value.and_then(Value::as_array).is_none() {
        return Err("enabledPresetIds must be an array".to_owned());
    }
    let enabled = enabled_value
        .and_then(Value::as_array)
        .cloned()
        .unwrap_or_default();
    if enabled.len() > MAX_PRESETS {
        return Err("Enabled preset count exceeds the 128-item limit".to_owned());
    }
    let mut enabled_ids = HashSet::new();
    for value in &enabled {
        let Some(id) = value.as_str() else {
            return Err("Enabled preset IDs must be text".to_owned());
        };
        if id.is_empty()
            || id.len() > 64
            || !id
                .bytes()
                .all(|byte| byte.is_ascii_alphanumeric() || matches!(byte, b'_' | b'-'))
            || !enabled_ids.insert(id.to_owned())
        {
            return Err("Enabled preset ID is invalid or duplicated".to_owned());
        }
    }
    let mut all_files_enabled = false;
    let mut matchers = Vec::new();
    for preset in &presets {
        let id = string_field(preset, "id").ok_or_else(|| "Preset is missing an ID".to_owned())?;
        if enabled_ids.contains(id) {
            let matcher = build_pattern(preset)?;
            if is_unconditional_matcher(&matcher) {
                all_files_enabled = true;
            } else {
                matchers.push(matcher);
            }
        }
    }
    if all_files_enabled {
        // Any enabled unconditional matcher makes all other enabled matchers
        // redundant, but only after their presets have been validated above.
        matchers.clear();
    }
    let known_ids = presets
        .iter()
        .filter_map(|preset| string_field(preset, "id"))
        .collect::<HashSet<_>>();
    if enabled_ids
        .iter()
        .any(|id| !known_ids.contains(id.as_str()))
    {
        return Err("Enabled preset ID was not found in the supplied preset list".to_owned());
    }
    let text_bytes = candidates
        .iter()
        .map(|value| {
            ["url", "filename", "fileName", "title", "description"]
                .iter()
                .map(|key| string_field(value, key).map_or(0, str::len))
                .sum::<usize>()
        })
        .sum::<usize>();
    let preset_pattern_bytes = matchers
        .iter()
        .flat_map(|matcher| matcher.expressions.iter())
        .map(|regex| regex.as_str().len())
        .sum::<usize>();
    let query_pattern_bytes = query_regex.as_ref().map_or(0, |regex| regex.as_str().len());
    if text_bytes.saturating_mul(preset_pattern_bytes.saturating_add(query_pattern_bytes))
        > MAX_REGEX_WORK
    {
        return Err("Regex filtering exceeds the bounded pattern-by-input work budget".to_owned());
    }
    let mut selected = Vec::new();
    let mut indices = Vec::new();
    let mut glob_work_remaining = MAX_GLOB_WORK;
    let mut seen = HashSet::new();
    let query_lowercase = query.to_lowercase();
    let glob_pattern = if query_glob {
        query_lowercase.chars().collect::<Vec<_>>()
    } else {
        Vec::new()
    };
    let mut normalize_referrer = reuse_last_url(normalize_url);
    let mut normalize_source = reuse_last_url(normalize_source_url);
    for (index, value) in candidates.iter().enumerate() {
        let candidate = parse_candidate(value, &mut normalize_referrer, &mut normalize_source)?;
        if !seen.insert((
            candidate.view_id,
            candidate.kind.clone(),
            candidate.source_url.clone(),
            candidate.referrer.clone(),
            candidate.url.clone(),
        )) {
            continue;
        }
        let mut preset_match = enabled_ids.is_empty() || all_files_enabled;
        if !preset_match {
            for matcher in &matchers {
                if candidate_matches_pattern(&candidate, matcher)? {
                    preset_match = true;
                    break;
                }
            }
        }
        let query_match = if query.is_empty() {
            true
        } else if query_glob {
            let mut matched = false;
            for field in [
                &candidate.url,
                &candidate.filename,
                &candidate.title,
                &candidate.description,
            ] {
                if glob_matches(&glob_pattern, field, &mut glob_work_remaining)? {
                    matched = true;
                    break;
                }
            }
            matched
        } else if let Some(regex) = &query_regex {
            [
                &candidate.url,
                &candidate.filename,
                &candidate.title,
                &candidate.description,
            ]
            .iter()
            .any(|field| regex_matches(regex, field))
        } else {
            format!(
                "{}\n{}\n{}\n{}",
                candidate.url, candidate.filename, candidate.title, candidate.description
            )
            .to_lowercase()
            .contains(&query_lowercase)
        };
        let mut keep = preset_match && query_match;
        if request
            .get("inverted")
            .and_then(Value::as_bool)
            .unwrap_or(false)
        {
            keep = !keep;
        }
        if keep {
            indices.push(index);
            selected.push(candidate_json(&candidate));
        }
    }
    Ok(json!({"candidates":selected,"indices":indices,"count":selected.len()}))
}

#[derive(Clone, Debug)]
enum Segment {
    Literal(String),
    Choices(RangeSpec),
}

#[derive(Clone, Debug)]
struct RangeSpec {
    first: i64,
    last: i64,
    step: i64,
    width: usize,
    letters: bool,
    count: usize,
}

impl RangeSpec {
    fn max_choice_len(&self) -> usize {
        if self.letters {
            1
        } else {
            self.width + usize::from(self.first < 0 || self.last < 0)
        }
    }

    fn values(&self) -> Vec<String> {
        (0..self.count)
            .map(|index| {
                let number = self.first as i128 + index as i128 * self.step as i128;
                if self.letters {
                    char::from_u32(number as u32).unwrap_or('a').to_string()
                } else if number < 0 {
                    format!("-{:0width$}", number.unsigned_abs(), width = self.width)
                } else {
                    format!("{:0width$}", number, width = self.width)
                }
            })
            .collect()
    }
}

fn parse_range(text: &str) -> Result<RangeSpec, String> {
    let parts = text.split(':').collect::<Vec<_>>();
    if !(2..=3).contains(&parts.len()) {
        return Err("Batch ranges use [start:end] or [start:end:step]".to_owned());
    }
    if parts[0].is_empty() || parts[1].is_empty() {
        return Err("Batch range endpoints cannot be empty".to_owned());
    }
    if let (Ok(start), Ok(end)) = (parts[0].parse::<i64>(), parts[1].parse::<i64>()) {
        let step = if parts.len() == 3 {
            parts[2]
                .parse::<i64>()
                .map_err(|_| "Batch step must be an integer".to_owned())?
        } else if start <= end {
            1
        } else {
            -1
        };
        if step == 0 || (start < end && step < 0) || (start > end && step > 0) {
            return Err("Batch step does not move toward the end value".to_owned());
        }
        let count = ((end as i128 - start as i128).abs() / (step as i128).abs()) + 1;
        if count > MAX_BATCH_ITEMS as i128 {
            return Err("Batch range exceeds the 10000-item limit".to_owned());
        }
        let width = parts[0]
            .trim_start_matches('-')
            .len()
            .max(parts[1].trim_start_matches('-').len());
        return Ok(RangeSpec {
            first: start,
            last: end,
            step,
            width,
            letters: false,
            count: count as usize,
        });
    }
    let start = parse_letter_endpoint(parts[0])?;
    let end = parse_letter_endpoint(parts[1])?;
    if start.is_ascii_lowercase() != end.is_ascii_lowercase() {
        return Err("Batch letter endpoints must use the same case".to_owned());
    }
    let first = start as i64;
    let last = end as i64;
    let step = if parts.len() == 3 {
        parts[2]
            .parse::<i64>()
            .map_err(|_| "Batch step must be an integer".to_owned())?
    } else if first <= last {
        1
    } else {
        -1
    };
    if step == 0 || (first < last && step < 0) || (first > last && step > 0) {
        return Err("Batch step does not move toward the end value".to_owned());
    }
    let count = ((last as i128 - first as i128).abs() / (step as i128).abs()) + 1;
    if count > MAX_BATCH_ITEMS as i128 {
        return Err("Batch range exceeds the 10000-item limit".to_owned());
    }
    Ok(RangeSpec {
        first,
        last,
        step,
        width: 1,
        letters: true,
        count: count as usize,
    })
}

fn parse_letter_endpoint(value: &str) -> Result<char, String> {
    let mut chars = value.chars();
    let character = chars
        .next()
        .filter(char::is_ascii_alphabetic)
        .ok_or_else(|| {
            "Batch endpoints must both be integers or single ASCII letters".to_owned()
        })?;
    if chars.next().is_some() {
        return Err("Batch endpoints must both be integers or single ASCII letters".to_owned());
    }
    Ok(character)
}

fn ipv6_literal_close(text: &str, open: usize) -> Option<usize> {
    let scheme = text.find("://")?;
    let authority_start = scheme + 3;
    let authority_end = text[authority_start..]
        .find(['/', '?', '#'])
        .map(|offset| authority_start + offset)
        .unwrap_or(text.len());
    if open != authority_start || open >= authority_end {
        return None;
    }
    let close = text[open + 1..authority_end].find(']')? + open + 1;
    let literal = &text[open + 1..close];
    if literal.contains(':')
        && literal
            .bytes()
            .all(|byte| byte.is_ascii_hexdigit() || byte == b':' || byte == b'.')
    {
        Some(close)
    } else {
        None
    }
}

fn expand_template(
    text: &str,
    max_items: usize,
    max_output_bytes: usize,
) -> Result<Vec<String>, String> {
    if text.len() > MAX_TEXT_BYTES {
        return Err("Batch text exceeds the 64 KiB limit".to_owned());
    }
    let mut segments = Vec::new();
    let mut literal_start = 0;
    let mut search_cursor = 0;
    let mut total = 1usize;
    let mut max_result_len = 0usize;
    while let Some(offset) = text[search_cursor..].find('[') {
        let open = search_cursor + offset;
        if let Some(close) = ipv6_literal_close(text, open) {
            search_cursor = close + 1;
            continue;
        }
        if open > literal_start {
            let literal = &text[literal_start..open];
            max_result_len = max_result_len.saturating_add(literal.len());
            segments.push(Segment::Literal(literal.to_owned()));
        }
        let close = text[open + 1..]
            .find(']')
            .map(|offset| open + 1 + offset)
            .ok_or_else(|| "Batch range is missing a closing bracket".to_owned())?;
        if text[open + 1..close].contains('[') {
            return Err("Nested batch ranges are not supported".to_owned());
        }
        let range = parse_range(&text[open + 1..close])?;
        total = total
            .checked_mul(range.count)
            .filter(|count| *count <= max_items)
            .ok_or_else(|| "Expanded batch exceeds the requested item limit".to_owned())?;
        max_result_len = max_result_len.saturating_add(range.max_choice_len());
        segments.push(Segment::Choices(range));
        literal_start = close + 1;
        search_cursor = literal_start;
    }
    if literal_start < text.len() {
        max_result_len = max_result_len.saturating_add(text[literal_start..].len());
        segments.push(Segment::Literal(text[literal_start..].to_owned()));
    }
    if segments.is_empty() {
        segments.push(Segment::Literal(text.to_owned()));
        max_result_len = text.len();
    }
    if max_result_len > MAX_STRING_BYTES {
        return Err("Expanded URL exceeds the size limit".to_owned());
    }
    let estimated_json_bytes = max_result_len.saturating_add(32).saturating_mul(total);
    if estimated_json_bytes > max_output_bytes {
        return Err("Expanded batch exceeds the 8 MiB output-work limit".to_owned());
    }
    let mut outputs = vec![String::new()];
    for segment in segments {
        match segment {
            Segment::Literal(literal) => {
                for output in &mut outputs {
                    output.push_str(&literal);
                }
            }
            Segment::Choices(range) => {
                let choices = range.values();
                let mut next = Vec::with_capacity(outputs.len() * choices.len());
                for prefix in &outputs {
                    for choice in &choices {
                        next.push(format!("{prefix}{choice}"));
                    }
                }
                outputs = next;
            }
        }
    }
    Ok(outputs)
}

fn expand(request: &Value) -> Result<Value, String> {
    let text = bounded_string(string_field(request, "text"), MAX_TEXT_BYTES, "text")?;
    let max_items = request
        .get("maxItems")
        .and_then(Value::as_u64)
        .unwrap_or(MAX_BATCH_ITEMS as u64)
        .min(MAX_BATCH_ITEMS as u64) as usize;
    if max_items == 0 {
        return Err("maxItems must be at least one".to_owned());
    }
    let lines = text
        .lines()
        .filter(|line| !line.trim().is_empty())
        .collect::<Vec<_>>();
    if lines.len() > MAX_BATCH_ITEMS {
        return Err("Input has more than 10000 lines".to_owned());
    }
    let mut urls = Vec::new();
    let mut estimated_bytes = 0usize;
    for line in lines {
        if urls.len() >= max_items {
            return Err("Expanded batch exceeds the requested item limit".to_owned());
        }
        let expanded = expand_template(
            line.trim(),
            max_items - urls.len(),
            MAX_OUTPUT_BYTES - estimated_bytes,
        )?;
        for url in expanded {
            let normalized = normalize_url(&url)?;
            estimated_bytes = estimated_bytes.saturating_add(normalized.len().saturating_add(32));
            if estimated_bytes > MAX_OUTPUT_BYTES {
                return Err("Expanded batch exceeds the 8 MiB output-work limit".to_owned());
            }
            urls.push(normalized);
        }
    }
    Ok(json!({"urls":urls,"count":urls.len(),"batch":urls.len()>1}))
}

fn path_component(input: &str) -> String {
    let mut output = String::new();
    for character in input.chars() {
        if character.is_control()
            || matches!(
                character,
                '/' | '\\' | ':' | '*' | '?' | '"' | '<' | '>' | '|'
            )
        {
            output.push('_');
        } else {
            output.push(character);
        }
    }
    output.trim().trim_matches('.').to_owned()
}

fn date_values(item: &Value, request: &Value) -> HashMap<&'static str, String> {
    let mut result = HashMap::new();
    let date_parts = request.get("dateParts").or_else(|| item.get("dateParts"));
    let parts = date_parts.and_then(valid_date_parts);
    let timestamp = item.get("startDate").and_then(Value::as_u64);
    let fallback = parts
        .or_else(|| timestamp.map(epoch_date_parts))
        .unwrap_or_else(|| json!({"y":1970,"m":1,"d":1,"hh":0,"mm":0,"ss":0}));
    let get = |key: &str| fallback.get(key).and_then(Value::as_u64).unwrap_or(0);
    let year = get("y");
    let month = get("m");
    let day = get("d");
    let hour = get("hh");
    let minute = get("mm");
    let second = get("ss");
    result.insert("y", format!("{year:04}"));
    for (key, number) in [
        ("m", month),
        ("d", day),
        ("hh", hour),
        ("mm", minute),
        ("ss", second),
    ] {
        result.insert(key, format!("{number:02}"));
    }
    result
}

fn epoch_date_parts(timestamp_ms: u64) -> Value {
    let seconds = timestamp_ms / 1000;
    let days = (seconds / 86_400) as i64;
    let second_of_day = seconds % 86_400;
    let shifted = days + 719_468;
    let era = if shifted >= 0 {
        shifted
    } else {
        shifted - 146_096
    } / 146_097;
    let day_of_era = shifted - era * 146_097;
    let year_of_era =
        (day_of_era - day_of_era / 1_460 + day_of_era / 36_524 - day_of_era / 146_096) / 365;
    let mut year = year_of_era + era * 400;
    let day_of_year = day_of_era - (365 * year_of_era + year_of_era / 4 - year_of_era / 100);
    let month_prime = (5 * day_of_year + 2) / 153;
    let day = day_of_year - (153 * month_prime + 2) / 5 + 1;
    let month = month_prime + if month_prime < 10 { 3 } else { -9 };
    if month <= 2 {
        year += 1;
    }
    json!({"y":year,"m":month,"d":day,"hh":second_of_day/3600,"mm":(second_of_day%3600)/60,"ss":second_of_day%60})
}

fn filename_parts(candidate: &Candidate, mime: &str) -> (String, String) {
    let filename = if candidate.filename.is_empty() {
        candidate
            .url
            .split(['?', '#'])
            .next()
            .unwrap_or(&candidate.url)
            .rsplit('/')
            .next()
            .unwrap_or("")
    } else {
        candidate.filename.as_str()
    };
    let filename = percent_decode_lossy(filename);
    let filename = filename.rsplit(['/', '\\']).next().unwrap_or(&filename);
    let (mut name, mut extension) = filename
        .rsplit_once('.')
        .filter(|(name, ext)| !name.is_empty() && !ext.is_empty())
        .map(|(name, ext)| (name.to_owned(), ext.to_owned()))
        .unwrap_or((filename.to_owned(), String::new()));
    if extension.is_empty() {
        if let Some(mapped) = mime_extension(mime) {
            extension = mapped.to_owned();
        }
    } else if mime.starts_with("image/") || mime.starts_with("video/") {
        let compatible = mime_extensions(mime)
            .iter()
            .any(|known| extension.eq_ignore_ascii_case(known));
        if !compatible {
            if let Some(mapped) = mime_extension(mime) {
                extension = mapped.to_owned();
            }
        }
    }
    if name.is_empty() {
        name = "download".to_owned();
    }
    (name, extension)
}

fn percent_decode_lossy(value: &str) -> String {
    let bytes = value.as_bytes();
    let mut output = Vec::with_capacity(bytes.len());
    let mut index = 0;
    while index < bytes.len() {
        if bytes[index] == b'%' && index + 2 < bytes.len() {
            if let (Some(high), Some(low)) = (hex(bytes[index + 1]), hex(bytes[index + 2])) {
                output.push(high * 16 + low);
                index += 3;
                continue;
            }
        }
        output.push(bytes[index]);
        index += 1;
    }
    String::from_utf8_lossy(&output).into_owned()
}

fn hex(value: u8) -> Option<u8> {
    match value {
        b'0'..=b'9' => Some(value - b'0'),
        b'a'..=b'f' => Some(value - b'a' + 10),
        b'A'..=b'F' => Some(value - b'A' + 10),
        _ => None,
    }
}

#[derive(Default)]
struct MimeDatabase {
    primary_by_type: HashMap<String, String>,
    extensions_by_type: HashMap<String, Vec<String>>,
}

fn mime_database() -> &'static MimeDatabase {
    static DATABASE: OnceLock<MimeDatabase> = OnceLock::new();
    DATABASE.get_or_init(|| {
        let data: Value = serde_json::from_str(include_str!("download_mime_map.json"))
            .expect("bundled DTA MIME map must be valid JSON");
        let extension_aliases = data["e"].as_object().expect("MIME aliases object");
        let mime_to_primary = data["m"].as_object().expect("MIME map object");
        let mut database = MimeDatabase::default();
        for (mime, primary_value) in mime_to_primary {
            let Some(primary) = primary_value.as_str() else {
                continue;
            };
            let mime = mime.to_ascii_lowercase();
            let primary = primary.to_ascii_lowercase();
            let mut extensions = vec![primary.clone()];
            if let Some(aliases) = extension_aliases.get(&primary) {
                let aliases = aliases
                    .as_array()
                    .map(|values| values.iter().filter_map(Value::as_str).collect::<Vec<_>>())
                    .unwrap_or_else(|| aliases.as_str().into_iter().collect());
                for alias in aliases {
                    let alias = alias.to_ascii_lowercase();
                    if !extensions.contains(&alias) {
                        extensions.push(alias);
                    }
                }
            }
            database.primary_by_type.insert(mime.clone(), primary);
            database.extensions_by_type.insert(mime, extensions);
        }

        // Common modern MIME aliases not present in DTA's pinned historical map.
        for (mime, primary, aliases) in [
            ("audio/flac", "flac", &[][..]),
            ("audio/x-flac", "flac", &[][..]),
            ("audio/wav", "wav", &[][..]),
            ("audio/x-wav", "wav", &[][..]),
            ("application/vnd.openxmlformats-officedocument.wordprocessingml.document", "docx", &[][..]),
            ("application/vnd.openxmlformats-officedocument.spreadsheetml.sheet", "xlsx", &[][..]),
            ("application/vnd.openxmlformats-officedocument.presentationml.presentation", "pptx", &[][..]),
            ("video/mp4", "mp4", &["m4v"][..]),
            ("video/quicktime", "mov", &["qt"][..]),
            ("video/x-matroska", "mkv", &["mka"][..]),
            ("audio/mpeg", "mp3", &["mp2", "m2a", "mpega"][..]),
            ("audio/ogg", "ogg", &["oga", "opus"][..]),
            ("image/jpeg", "jpg", &["jp2"][..]),
        ] {
            let extensions = database
                .extensions_by_type
                .entry(mime.to_owned())
                .or_insert_with(|| vec![primary.to_owned()]);
            for alias in aliases {
                if !extensions.iter().any(|known| known == alias) {
                    extensions.push((*alias).to_owned());
                }
            }
            database
                .primary_by_type
                .entry(mime.to_owned())
                .or_insert_with(|| primary.to_owned());
        }
        database
    })
}

fn mime_extensions(mime: &str) -> &'static [String] {
    mime_database()
        .extensions_by_type
        .get(&mime.trim().to_ascii_lowercase())
        .map(Vec::as_slice)
        .unwrap_or(&[])
}

fn mime_extension(mime: &str) -> Option<&'static str> {
    mime_database()
        .primary_by_type
        .get(&mime.trim().to_ascii_lowercase())
        .map(String::as_str)
}

fn candidate_domain(host: &str, kind: HostKind) -> String {
    Host {
        kind,
        serialization: host.to_owned(),
    }
    .registrable_domain()
    .unwrap_or_else(|| host.to_owned())
}

fn rename(request: &Value) -> Result<Value, String> {
    let values = request
        .get("candidates")
        .and_then(Value::as_array)
        .ok_or_else(|| "Rename request needs a candidates array".to_owned())?;
    if values.len() > MAX_CANDIDATES {
        return Err("Candidate count exceeds the 10000-item limit".to_owned());
    }
    let global_mask = request
        .get("mask")
        .map(|_| bounded_string(string_field(request, "mask"), 2048, "mask"))
        .transpose()?;
    let global_subfolder = request
        .get("subfolder")
        .map(|_| bounded_string(string_field(request, "subfolder"), 1024, "subfolder"))
        .transpose()?;
    let global_start_index = optional_u32_field(request, "startIndex")?;
    let global_batch_number = optional_u32_field(request, "batch")?;
    let mut files = Vec::new();
    let mut seen_paths = HashSet::new();
    let mut collision_count = 0usize;
    for (offset, value) in values.iter().enumerate() {
        let candidate = candidate_from_value(value)?;
        let mask = match &global_mask {
            Some(mask) => mask.clone(),
            None => bounded_string(
                string_field(value, "mask").or(Some("*name*.*ext*")),
                2048,
                "mask",
            )?,
        };
        let subfolder = match &global_subfolder {
            Some(subfolder) => subfolder.clone(),
            None => bounded_string(string_field(value, "subfolder"), 1024, "subfolder")?,
        };
        if mask.is_empty() {
            return Err("Filename mask cannot be empty".to_owned());
        }
        let per_item_index = optional_u32_field(value, "idx")?;
        let batch_number = global_batch_number
            .or(optional_u32_field(value, "batch")?)
            .unwrap_or(0);
        if request
            .get("dateParts")
            .is_some_and(|parts| valid_date_parts(parts).is_none())
            || value
                .get("dateParts")
                .is_some_and(|parts| valid_date_parts(parts).is_none())
        {
            return Err("dateParts is outside the supported calendar bounds".to_owned());
        }
        if value.get("startDate").is_some()
            && !value
                .get("startDate")
                .and_then(Value::as_u64)
                .is_some_and(|timestamp| timestamp > 0)
        {
            return Err("startDate must be a positive millisecond timestamp".to_owned());
        }
        let date_values = date_values(value, request);
        let mime = string_field(value, "mime").unwrap_or(&candidate.mime);
        let mut source_candidate = candidate.clone();
        source_candidate.filename = candidate.source_filename.clone();
        let (name, extension) = filename_parts(&source_candidate, mime);
        let url = basic_parse(candidate.url.as_str(), BasicParseOptions::new())
            .ok_or_else(|| "URL is invalid".to_owned())?;
        let host = url.serialized_host().unwrap_or_default();
        let domain = candidate_domain(host, url.host_kind());
        let path = url.serialize_path();
        let mut directories = path
            .split('/')
            .filter(|part| !part.is_empty())
            .collect::<Vec<_>>();
        directories.pop();
        let subdirs = directories.join("/");
        let ref_parts = if candidate.referrer.is_empty() {
            None
        } else {
            basic_parse(candidate.referrer.as_str(), BasicParseOptions::new())
        };
        let ref_host = ref_parts
            .as_ref()
            .and_then(|ref_url| ref_url.serialized_host())
            .unwrap_or_default();
        let ref_domain = ref_parts
            .as_ref()
            .map(|ref_url| candidate_domain(ref_host, ref_url.host_kind()))
            .unwrap_or_default();
        let ref_path = ref_parts
            .as_ref()
            .map(|ref_url| ref_url.serialize_path())
            .unwrap_or_default();
        let mut ref_directories = ref_path
            .split('/')
            .filter(|part| !part.is_empty())
            .collect::<Vec<_>>();
        ref_directories.pop();
        let ref_subdirs = ref_directories.join("/");
        let query = candidate
            .url
            .split_once('?')
            .map(|(_, query)| query.split('#').next().unwrap_or(query).replace('/', "-"))
            .unwrap_or_default();
        let ref_query = candidate
            .referrer
            .split_once('?')
            .map(|(_, query)| query.split('#').next().unwrap_or(query).replace('/', "-"))
            .unwrap_or_default();
        let usable = candidate
            .url
            .split_once("://")
            .map(|(_, rest)| rest.to_owned())
            .unwrap_or_else(|| candidate.url.clone());
        let ref_usable = candidate
            .referrer
            .split_once("://")
            .map(|(_, rest)| rest.to_owned())
            .unwrap_or_default();
        let (ref_name, ref_extension) = ref_parts
            .as_ref()
            .map(|_| {
                filename_parts(
                    &Candidate {
                        url: candidate.referrer.clone(),
                        filename: String::new(),
                        ..candidate.clone()
                    },
                    "",
                )
            })
            .unwrap_or_default();
        let index = if let Some(global_start_index) = global_start_index {
            (global_start_index as u64).checked_add(offset as u64)
        } else if let Some(per_item_index) = per_item_index {
            Some(per_item_index as u64)
        } else {
            1u64.checked_add(offset as u64)
        }
            .filter(|index| *index <= u32::MAX as u64)
            .ok_or_else(|| "Rename index exceeds the unsigned 32-bit limit".to_owned())?;
        let mut values = HashMap::<String, String>::new();
        for (key, val) in [
            ("name", name.clone()),
            ("ext", extension.clone()),
            ("text", candidate.description.clone()),
            ("title", candidate.title.clone()),
            ("pagetitle", candidate.page_title.clone()),
            ("host", host.to_owned()),
            ("domain", domain),
            ("subdirs", subdirs),
            ("qstring", query),
            ("url", usable),
            ("batch", format!("{batch_number:03}")),
            ("num", format!("{batch_number:03}")),
            ("idx", format!("{index:03}")),
            ("refname", ref_name),
            ("refext", ref_extension),
            ("refhost", ref_host.to_owned()),
            ("refdomain", ref_domain),
            ("refsubdirs", ref_subdirs),
            ("refqstring", ref_query),
            ("refurl", ref_usable),
        ] {
            values.insert(key.to_owned(), val);
        }
        for (key, val) in &date_values {
            values.insert((*key).to_owned(), val.clone());
        }
        values.insert(
            "date".to_owned(),
            format!(
                "{}{}{}T{}{}{}",
                date_values["y"],
                date_values["m"],
                date_values["d"],
                date_values["hh"],
                date_values["mm"],
                date_values["ss"]
            ),
        );
        let path_template = if subfolder.is_empty() {
            mask.clone()
        } else {
            format!("{subfolder}/{mask}")
        };
        let mut renamed = String::with_capacity(path_template.len() + 32);
        let chars = path_template.char_indices().collect::<Vec<_>>();
        let mut position = 0;
        while position < chars.len() {
            if chars[position].1 == '*' {
                let Some(end) = (position + 1..chars.len()).find(|index| chars[*index].1 == '*')
                else {
                    return Err("Filename mask contains an unmatched '*' tag delimiter".to_owned());
                };
                let raw = &path_template[chars[position].0..chars[end].0 + 1];
                let token = &raw[1..raw.len() - 1];
                let flat = token.to_ascii_lowercase().starts_with("flat");
                let name = if flat { &token[4..] } else { token };
                if name.is_empty()
                    || !name
                        .chars()
                        .all(|ch| ch.is_ascii_alphanumeric() || ch == '_')
                {
                    return Err("Filename mask contains an invalid tag".to_owned());
                }
                let Some(value) = values.get(&name.to_ascii_lowercase()) else {
                    return Err(format!("Filename mask contains an unknown tag: {token}"));
                };
                let cleaned = if flat {
                    value.replace(['/', '\\'], "-")
                } else {
                    value.clone()
                };
                renamed.push_str(&cleaned);
                position = end + 1;
                continue;
            }
            renamed.push(chars[position].1);
            position += 1;
        }
        let safe_path = sanitize_relative_path(&renamed)?;
        let collision_key = safe_path.to_lowercase();
        if !seen_paths.insert(collision_key) {
            collision_count += 1;
        }
        let (mut normalized_records, _) = safe_records(&[value.clone()]);
        let mut planned = normalized_records
            .pop()
            .unwrap_or_else(|| candidate_json(&candidate));
        if let Some(object) = planned.as_object_mut() {
            object.insert("relativePath".to_owned(), json!(safe_path));
            object.insert("filename".to_owned(), json!(path_basename(&safe_path)));
            if candidate.source_filename.is_empty() {
                let unmasked_filename = if extension.is_empty() {
                    name.clone()
                } else {
                    format!("{name}.{extension}")
                };
                object.insert("sourceFilename".to_owned(), json!(unmasked_filename));
            }
            if let Some(global_date_parts) = request.get("dateParts").and_then(valid_date_parts) {
                object.insert("dateParts".to_owned(), global_date_parts);
            }
            object.insert("index".to_owned(), json!(index));
            object.insert("batch".to_owned(), json!(batch_number));
            if global_mask.is_some() {
                object.insert("mask".to_owned(), json!(mask));
            }
            if global_subfolder.is_some() {
                object.insert("subfolder".to_owned(), json!(subfolder));
            }
            if global_start_index.is_some() {
                object.insert("idx".to_owned(), json!(index));
            }
            if global_batch_number.is_some() {
                object.insert("batch".to_owned(), json!(batch_number));
            }
        }
        files.push(planned);
    }
    Ok(json!({"files":files,"count":files.len(),"collisionCount":collision_count}))
}

fn sanitize_relative_path(input: &str) -> Result<String, String> {
    if input.is_empty()
        || input.len() > 2048
        || input.starts_with('/')
        || input.starts_with('\\')
        || input.contains('\0')
        || input.as_bytes().get(1) == Some(&b':')
    {
        return Err("Planned path must be a bounded relative path".to_owned());
    }
    let mut components = Vec::new();
    for raw in input.split(['/', '\\']) {
        if raw.is_empty() || raw == "." || raw == ".." {
            return Err("Planned path contains an unsafe component".to_owned());
        }
        let component = path_component(raw);
        if component.is_empty()
            || component == "."
            || component == ".."
            || component.ends_with([' ', '.'])
        {
            return Err("Planned path contains an empty or reserved component".to_owned());
        }
        let stem = component
            .split('.')
            .next()
            .unwrap_or("")
            .to_ascii_uppercase();
        if matches!(
            stem.as_str(),
            "CON"
                | "PRN"
                | "AUX"
                | "NUL"
                | "COM1"
                | "COM2"
                | "COM3"
                | "COM4"
                | "COM5"
                | "COM6"
                | "COM7"
                | "COM8"
                | "COM9"
                | "LPT1"
                | "LPT2"
                | "LPT3"
                | "LPT4"
                | "LPT5"
                | "LPT6"
                | "LPT7"
                | "LPT8"
                | "LPT9"
        ) {
            return Err("Planned path contains a reserved filename".to_owned());
        }
        components.push(component);
    }
    Ok(components.join("/"))
}

fn path_basename(path: &str) -> &str {
    path.rsplit('/').next().unwrap_or(path)
}

fn import_metadata(request: &Value) -> Result<Value, String> {
    let format =
        string_field(request, "format").ok_or_else(|| "Import format is required".to_owned())?;
    let data = string_field(request, "data").ok_or_else(|| "Import data is required".to_owned())?;
    if data.len() > MAX_INPUT_BYTES {
        return Err("Import exceeds the 8 MiB limit".to_owned());
    }
    let mut records = Vec::<Value>::new();
    match format {
        "json" => {
            let parsed: Value =
                serde_json::from_str(data).map_err(|_| "Import JSON is malformed".to_owned())?;
            records = parsed
                .as_array()
                .cloned()
                .ok_or_else(|| "DTA JSON import must be an array".to_owned())?;
        }
        "text" => {
            let trimmed = data.trim_start();
            if trimmed.starts_with('[') {
                let parsed: Value = serde_json::from_str(data)
                    .map_err(|_| "Import JSON is malformed".to_owned())?;
                records = parsed
                    .as_array()
                    .cloned()
                    .ok_or_else(|| "DTA JSON import must be an array".to_owned())?;
            } else {
                for line in data.lines() {
                    let line = line.trim();
                    if line.is_empty() || line.starts_with('#') {
                        continue;
                    }
                    if line.starts_with('[') && line.ends_with(']') {
                        return Err(
                            "Text import does not accept batch ranges; expand them first"
                                .to_owned(),
                        );
                    }
                    let urls = extract_text_urls(line);
                    if urls.is_empty() {
                        records.push(json!({"url":line,"kind":"link"}));
                    } else {
                        records
                            .extend(urls.into_iter().map(|url| json!({"url":url,"kind":"link"})));
                    }
                    if records.len() > MAX_CANDIDATES {
                        return Err("Import record count exceeds the 10000-item limit".to_owned());
                    }
                }
            }
        }
        "aria2" => {
            let mut current: Option<Value> = None;
            for line in data.lines().chain(std::iter::once("")) {
                if line.trim().is_empty() {
                    if let Some(record) = current.take() {
                        records.push(record);
                    }
                    continue;
                }
                if line.starts_with('#') {
                    continue;
                }
                if line.chars().next().is_some_and(char::is_whitespace) {
                    if let Some(record) = current.as_mut() {
                        let (key, value) = line
                            .trim()
                            .split_once('=')
                            .ok_or_else(|| "Aria2 option line must be key=value".to_owned())?;
                        match key {
                            "referer" | "referrer" => {
                                record["referrer"] = json!(value);
                            }
                            "out" => {
                                record["filename"] = json!(value);
                            }
                            _ => return Err(format!("Unsupported Aria2 option: {key}")),
                        }
                    }
                    continue;
                }
                if let Some(record) = current.take() {
                    records.push(record);
                }
                current = Some(json!({"url":line.trim(),"kind":"link"}));
                if records.len() + 1 > MAX_CANDIDATES {
                    return Err("Import record count exceeds the 10000-item limit".to_owned());
                }
            }
        }
        _ => return Err("Import format must be json, aria2, or text".to_owned()),
    }
    let (items, warnings) = safe_records(&records);
    Ok(json!({"items":items,"count":items.len(),"warnings":warnings}))
}

fn extract_text_urls(line: &str) -> Vec<String> {
    let lower = line.to_ascii_lowercase();
    let mut cursor = 0;
    let mut urls = Vec::new();
    while cursor < line.len() {
        let next = ["https://", "http://"]
            .into_iter()
            .filter_map(|scheme| lower[cursor..].find(scheme).map(|offset| cursor + offset))
            .min();
        let Some(start) = next else { break };
        let rest = &line[start..];
        let mut end = rest.find(char::is_whitespace).unwrap_or(rest.len());
        let first_scheme_length = if rest.starts_with("https://") { 8 } else { 7 };
        for scheme in ["https://", "http://"] {
            if let Some(offset) = lower[start + first_scheme_length..]
                .find(scheme)
                .map(|offset| start + first_scheme_length + offset)
            {
                if offset > start
                    && matches!(line.as_bytes()[offset - 1], b',' | b';' | b'<' | b'>')
                {
                    end = end.min(offset - start);
                }
            }
        }
        let raw = rest[..end].trim_end_matches(|character: char| {
            matches!(character, '<' | '>' | '"' | '\'' | ',' | ';' | ')' | ']')
        });
        if !raw.is_empty() {
            urls.push(raw.to_owned());
        }
        cursor = start + end.max(1);
    }
    urls
}

fn normalize_imported_records(request: &Value) -> Result<Value, String> {
    let records = request
        .get("records")
        .and_then(Value::as_array)
        .ok_or_else(|| "records must be an array".to_owned())?;
    let (items, warnings) = safe_records(records);
    Ok(json!({"items":items,"count":items.len(),"warnings":warnings}))
}

fn export_metadata(request: &Value) -> Result<Value, String> {
    let format =
        string_field(request, "format").ok_or_else(|| "Export format is required".to_owned())?;
    let records = request
        .get("items")
        .and_then(Value::as_array)
        .ok_or_else(|| "items must be an array".to_owned())?;
    if records.len() > MAX_CANDIDATES {
        return Err("Export record count exceeds the 10000-item limit".to_owned());
    }
    let mut output = Vec::new();
    let mut warnings = Vec::new();
    for (index, record) in records.iter().enumerate() {
        match candidate_from_value(record) {
            Ok(candidate) => {
                let mut item = json!({"url":candidate.url});
                for (key, value) in [
                    ("kind", &candidate.kind),
                    ("sourceUrl", &candidate.source_url),
                ] {
                    if !value.is_empty() {
                        item[key] = json!(value);
                    }
                }
                if let Some(view_id) = candidate.view_id {
                    item["viewId"] = json!(view_id);
                }
                if !candidate.filename.is_empty() {
                    item["fileName"] = json!(candidate.filename);
                    if format == "aria2" && candidate.filename.chars().any(char::is_control) {
                        warnings.push(json!({"index": index, "warning": "Aria2 export omitted a filename containing line/control characters"}));
                    }
                }
                if format == "json" && !candidate.source_filename.is_empty() {
                    item["sourceFilename"] = json!(candidate.source_filename);
                }
                if !candidate.referrer.is_empty() {
                    item["referrer"] = json!(candidate.referrer);
                }
                if !candidate.title.is_empty() {
                    item["title"] = json!(candidate.title);
                }
                if !candidate.description.is_empty() {
                    item["description"] = json!(candidate.description);
                }
                if !candidate.page_title.is_empty() {
                    item["pageTitle"] = json!(candidate.page_title);
                }
                if !candidate.mime.is_empty() {
                    item["mime"] = json!(candidate.mime);
                }
                if let Some(object) = item.as_object_mut() {
                    for key in [
                        "name",
                        "mask",
                        "subfolder",
                        "batch",
                        "idx",
                        "startDate",
                        "dateParts",
                        "mime",
                        "sourceFilename",
                    ] {
                        if let Some(value) = record.get(key) {
                            object.insert(key.to_owned(), value.clone());
                        }
                    }
                }
                let optional_metadata_is_absent = [
                    "name",
                    "mask",
                    "subfolder",
                    "batch",
                    "idx",
                    "startDate",
                    "dateParts",
                    "mime",
                    "sourceFilename",
                    "title",
                    "description",
                    "pageTitle",
                    "viewId",
                    "sourceUrl",
                    "kind",
                ]
                .iter()
                .all(|key| record.get(*key).is_none_or(Value::is_null));
                let preserved = match format {
                    "json" => true,
                    "aria2" => optional_metadata_is_absent,
                    "text" => {
                        optional_metadata_is_absent
                            && string_field(record, "filename")
                                .or_else(|| string_field(record, "fileName"))
                                .is_none()
                            && string_field(record, "referrer")
                                .or_else(|| string_field(record, "referer"))
                                .is_none()
                    }
                    _ => false,
                };
                if !preserved {
                    warnings.push(json!({"index": index, "warning": format!("{format} export omits metadata not represented by that format")}));
                }
                output.push(item);
            }
            Err(reason) => warnings.push(json!({"index":index,"error":reason})),
        }
    }
    let data = match format {
        "json" => serde_json::to_string_pretty(&output)
            .map_err(|_| "Could not serialize JSON export".to_owned())?,
        "text" => output
            .iter()
            .filter_map(|item| string_field(item, "url"))
            .collect::<Vec<_>>()
            .join("\n"),
        "aria2" => {
            let mut lines = Vec::new();
            for item in &output {
                if let Some(url) = string_field(item, "url") {
                    lines.push(url.to_owned());
                }
                if let Some(referrer) = string_field(item, "referrer") {
                    lines.push(format!("  referer={referrer}"));
                }
                if let Some(filename) = string_field(item, "fileName") {
                    if !filename.chars().any(char::is_control) {
                        lines.push(format!("  out={filename}"));
                    }
                }
            }
            lines.join("\n")
        }
        _ => return Err("Export format must be json, aria2, or text".to_owned()),
    };
    if data.len() > MAX_OUTPUT_BYTES {
        return Err("Export exceeds the 8 MiB output limit".to_owned());
    }
    Ok(json!({"data":data,"count":output.len(),"warnings":warnings}))
}

fn schedule(request: &Value) -> Result<Value, String> {
    let jobs = request
        .get("jobs")
        .and_then(Value::as_array)
        .ok_or_else(|| "Schedule request needs jobs".to_owned())?;
    if jobs.len() > MAX_CANDIDATES {
        return Err("Job count exceeds the 10000-item limit".to_owned());
    }
    let global_limit = request
        .get("globalLimit")
        .and_then(Value::as_u64)
        .unwrap_or(4);
    let per_host_limit = request
        .get("perHostLimit")
        .and_then(Value::as_u64)
        .unwrap_or(2);
    let torrent_limit = request
        .get("torrentLimit")
        .and_then(Value::as_u64)
        .unwrap_or(global_limit);
    if global_limit > 64 || per_host_limit > 32 || torrent_limit > 64 {
        return Err("Concurrency limits are outside their supported bounds".to_owned());
    }
    let global_limit = global_limit as usize;
    let per_host_limit = per_host_limit as usize;
    let mut host_limits = HashMap::<String, usize>::new();
    if let Some(limits) = request.get("hostLimits").and_then(Value::as_object) {
        if limits.len() > 128 {
            return Err("Too many per-host limits".to_owned());
        }
        for (host, value) in limits {
            let limit = value
                .as_u64()
                .filter(|limit| *limit <= 32)
                .ok_or_else(|| "Per-host limit must be an integer from 0 to 32".to_owned())?;
            host_limits.insert(host.to_ascii_lowercase(), limit as usize);
        }
    }
    let mut running = 0usize;
    let mut active_torrents = 0u64;
    let mut running_by_host = HashMap::<String, usize>::new();
    let mut queued = Vec::new();
    for (index, job) in jobs.iter().enumerate() {
        let state = string_field(job, "state").unwrap_or("queued");
        let torrent = string_field(job, "kind") == Some("torrent");
        if torrent && state == "seeding" {
            continue;
        }
        if !matches!(
            state,
            "queued" | "running" | "paused" | "complete" | "failed" | "canceled"
        ) {
            return Err("Job has an unknown state".to_owned());
        }
        let host = string_field(job, "host")
            .unwrap_or_default()
            .to_ascii_lowercase();
        if host.len() > 256 {
            return Err("Job host exceeds the size limit".to_owned());
        }
        if state == "running" {
            running += 1;
            if torrent {
                active_torrents += 1;
            } else {
                *running_by_host.entry(host.clone()).or_default() += 1;
            }
        }
        if state == "queued" {
            queued.push((
                job.get("order")
                    .and_then(Value::as_u64)
                    .unwrap_or(index as u64),
                index,
                string_field(job, "id").unwrap_or_default().to_owned(),
                host,
                torrent,
            ));
        }
    }
    queued.sort_by_key(|(order, index, ..)| (*order, *index));
    let mut ready = Vec::new();
    let mut seen_ids = HashSet::new();
    for (_, _, id, host, torrent) in queued {
        if id.is_empty() || id.len() > 128 || !seen_ids.insert(id.clone()) {
            continue;
        }
        if running >= global_limit {
            break;
        }
        if torrent {
            if active_torrents >= torrent_limit {
                continue;
            }
            active_torrents += 1;
        } else {
            let limit = host_limits.get(&host).copied().unwrap_or(per_host_limit);
            let count = running_by_host.entry(host).or_default();
            if *count >= limit {
                continue;
            }
            *count += 1;
        }
        ready.push(id);
        running += 1;
    }
    Ok(json!({"readyIds":ready,"count":ready.len()}))
}

fn catalog() -> Value {
    let definitions = [
        (
            "deffilter-all",
            "All files",
            "",
            "*/*",
            "/.*/i",
            vec!["link", "media", "text"],
            false,
        ),
        (
            "deffilter-arch",
            "Archives",
            "zip,rar,jar,bz2,gz,tar,rpm,7z,lzma,xz",
            "application/zip,application/gzip",
            r#"/\.(?:z(?:ip|[0-9]{2,})|r(?:ar|[0-9]{2,})|jar|bz2|gz|tar|rpm|7z(?:ip)?|lzma|xz)$/i"#,
            vec!["link"],
            false,
        ),
        (
            "deffilter-aud",
            "Audio",
            "mp3,wav,ogg,oga,flac,midi,rm,aac,wma,mka,ape,opus",
            "audio/*",
            r#"/\.(?:mp3|wav|og(?:g|a)|flac|midi?|rm|aac|wma|mka|ape|opus)$/i"#,
            vec!["link", "media", "text"],
            false,
        ),
        (
            "deffilter-bin",
            "Software",
            "exe,msi,dmg,bin,xpi,iso",
            "application/octet-stream",
            r#"/\.(?:exe|msi|dmg|bin|xpi|iso)$/i"#,
            vec!["link"],
            false,
        ),
        (
            "deffilter-doc",
            "Documents",
            "pdf,xls,xlsx,doc,docx,odf,odt,rtf,txt,nfo",
            "application/pdf,text/plain",
            r#"\.(?:pdf|xlsx?|docx?|odf|odt|rtf|txt|nfo)$/i"#,
            vec!["link"],
            false,
        ),
        (
            "deffilter-img",
            "Images",
            "jpg,jpeg,jpe,jp2,gif,png,tif,tiff,bmp,ico,heic,heif,webp,avif,jxr,wdp,dng,cr2,arw",
            "image/*",
            r#"/\.(?:jp(?:e?g|e|2)|gif|png|tiff?|bmp|ico|heic|heif|webp|avif|jxr|wdp|dng|cr2|arw)$/i"#,
            vec!["link", "media", "text"],
            false,
        ),
        (
            "deffilter-imggif",
            "GIF",
            "gif",
            "image/gif",
            r#"/\.gif$/i"#,
            vec!["media"],
            false,
        ),
        (
            "deffilter-imgjpg",
            "JPEG",
            "jpg,jpeg,jpe,jp2",
            "image/jpeg",
            r#"/\.jp(e?g|e|2)$/i"#,
            vec!["link", "media", "text"],
            true,
        ),
        (
            "deffilter-imgpng",
            "PNG",
            "png",
            "image/png",
            r#"/\.png$/i"#,
            vec!["media"],
            false,
        ),
        (
            "deffilter-vid",
            "Videos",
            "mpeg,ram,rm,avi,av1,mpg,mp4,mov,divx,asf,qt,wmv,mkv,ogm,ogv,webm,flv,f4v,m4v,swf",
            "video/*",
            r#"/\.(?:mpeg|ra?m|avi|av1|mp(?:g|e|4)|mov|divx|asf|qt|wmv|m\dv|rv|vob|asx|ogm|ogv|webm|flv|mkv|f4v|m4v|swf)$/i"#,
            vec!["link", "media", "text"],
            true,
        ),
    ];
    let presets = definitions.iter().map(|(id, label, extensions, mime, expression, types, active)| {
        json!({
            "id":id,
            "label":label,
            "extensions":if extensions.is_empty(){Vec::<String>::new()}else{extensions.split(',').map(str::to_owned).collect()},
            "mimeTypes":mime.split(',').map(str::to_owned).collect::<Vec<_>>(),
            "expression":expression,
            "types":types,
            "active":active
        })
    }).collect::<Vec<_>>();
    let base_masks = [
        "name",
        "ext",
        "text",
        "title",
        "pagetitle",
        "host",
        "domain",
        "subdirs",
        "qstring",
        "url",
        "batch",
        "num",
        "idx",
        "date",
        "refname",
        "refext",
        "refhost",
        "refdomain",
        "refsubdirs",
        "refqstring",
        "refurl",
        "hh",
        "mm",
        "ss",
        "d",
        "m",
        "y",
    ];
    let mut masks = base_masks
        .iter()
        .map(|mask| (*mask).to_owned())
        .collect::<Vec<_>>();
    masks.extend(base_masks.iter().map(|mask| format!("flat{mask}")));
    json!({"presets":presets,"masks":masks})
}

pub fn plan_json(input: &[u8]) -> Vec<u8> {
    if input.len() > MAX_INPUT_BYTES {
        return serde_json::to_vec(&error("Planner request exceeds the 8 MiB limit"))
            .unwrap_or_default();
    }
    let response = match serde_json::from_slice::<Value>(input) {
        Err(_) => error("Planner request is not valid JSON"),
        Ok(request) => match string_field(&request, "operation").unwrap_or_default() {
            "catalog" => {
                let mut result = catalog();
                result["ok"] = json!(true);
                result
            }
            "filter" => filter(&request)
                .map(|mut result| {
                    result["ok"] = json!(true);
                    result
                })
                .unwrap_or_else(|message| error(&message)),
            "validatePresets" => validate_presets(&request)
                .map(|mut result| {
                    result["ok"] = json!(true);
                    result
                })
                .unwrap_or_else(|message| error(&message)),
            "expand" => expand(&request)
                .map(|mut result| {
                    result["ok"] = json!(true);
                    result
                })
                .unwrap_or_else(|message| error(&message)),
            "rename" => rename(&request)
                .map(|mut result| {
                    result["ok"] = json!(true);
                    result
                })
                .unwrap_or_else(|message| error(&message)),
            "schedule" => schedule(&request)
                .map(|mut result| {
                    result["ok"] = json!(true);
                    result
                })
                .unwrap_or_else(|message| error(&message)),
            "importMetadata" => import_metadata(&request)
                .map(|mut result| {
                    result["ok"] = json!(true);
                    result
                })
                .unwrap_or_else(|message| error(&message)),
            "normalizeImportedRecords" => normalize_imported_records(&request)
                .map(|mut result| {
                    result["ok"] = json!(true);
                    result
                })
                .unwrap_or_else(|message| error(&message)),
            "exportMetadata" => export_metadata(&request)
                .map(|mut result| {
                    result["ok"] = json!(true);
                    result
                })
                .unwrap_or_else(|message| error(&message)),
            _ => error("Unknown planner operation"),
        },
    };
    let output = serde_json::to_vec(&response).unwrap_or_else(|_| {
        br#"{"ok":false,"error":"Could not encode planner response"}"#.to_vec()
    });
    if output.len() > MAX_OUTPUT_BYTES {
        serde_json::to_vec(&error("Planner response exceeds the 8 MiB limit")).unwrap_or_default()
    } else {
        output
    }
}

#[cfg(test)]
mod tests {
    use super::*;
    use serde_json::json;

    fn call(value: Value) -> Value {
        serde_json::from_slice(&plan_json(&serde_json::to_vec(&value).unwrap())).unwrap()
    }
    fn candidate(url: &str) -> Value {
        json!({"url":url,"kind":"link","title":"Example"})
    }

    #[test]
    fn catalog_contains_stable_dta_filters_and_masks() {
        let response = call(json!({"operation":"catalog"}));
        assert_eq!(response["ok"], true);
        assert_eq!(response["presets"].as_array().unwrap().len(), 10);
        for mask in [
            "name", "ext", "flatname", "flatext", "flaturl", "date", "refurl", "idx",
        ] {
            assert!(
                response["masks"]
                    .as_array()
                    .unwrap()
                    .iter()
                    .any(|value| value == mask)
            );
        }
        let mask = response["masks"]
            .as_array()
            .unwrap()
            .iter()
            .map(|value| format!("*{}*", value.as_str().unwrap()))
            .collect::<Vec<_>>()
            .join("_");
        let all_tags = call(
            json!({"operation":"rename","candidates":[{"url":"https://e.test/path/file.bin?x=1","filename":"file.bin","title":"title","description":"desc","pageTitle":"page","referrer":"https://ref.test/r/ref.html","dateParts":{"y":2024,"m":2,"d":3,"hh":4,"mm":5,"ss":6}}],"mask":mask}),
        );
        assert_eq!(all_tags["ok"], true);
        assert!(
            !all_tags["files"][0]["relativePath"]
                .as_str()
                .unwrap()
                .contains('*')
        );
    }

    #[test]
    fn filter_deduplicates_only_within_the_same_source_context() {
        let candidates = json!([
            {"url":"https://cdn.test/file.bin","kind":"link","viewId":17,"sourceUrl":"https://site.test/a","referrer":"https://site.test/a"},
            {"url":"https://cdn.test/file.bin","kind":"link","viewId":17,"sourceUrl":"https://site.test/a","referrer":"https://site.test/a"},
            {"url":"https://cdn.test/file.bin","kind":"link","viewId":17,"sourceUrl":"https://site.test/b","referrer":"https://site.test/b"},
            {"url":"https://cdn.test/file.bin","kind":"media","mime":"video/mp4; codecs=avc1.4d401f","viewId":17,"sourceUrl":"https://site.test/a","referrer":"https://site.test/a"}
        ]);
        let filtered = call(json!({"operation":"filter","candidates":candidates.clone()}));
        assert_eq!(filtered["count"], 3);
        assert_eq!(filtered["indices"], json!([0, 2, 3]));

        let media_only = call(json!({"operation":"filter","candidates":candidates,"presets":[{"id":"video","label":"Video","mimeTypes":["video/mp4"],"types":["media"]}],"enabledPresetIds":["video"]}));
        assert_eq!(media_only["count"], 1);
        assert_eq!(media_only["indices"], json!([3]));

        let parameterized_mime = call(json!({"operation":"filter","candidates":[{"url":"https://cdn.test/movie","kind":"media","mime":"video/mp4; codecs=avc1.4d401f"}],"presets":[{"id":"video","label":"Video","mimeTypes":["video/mp4"],"types":["media"]}],"enabledPresetIds":["video"]}));
        assert_eq!(parameterized_mime["count"], 1);
    }

    #[test]
    fn filter_handles_multipart_extensions_mime_queries_and_duplicates() {
        let candidate_list = json!([
            {"url":"https://e.test/a.tar.gz?x=1#frag","kind":"link","mime":"application/gzip"},
            {"url":"https://e.test/a.png","kind":"media","mime":"image/png"},
            {"url":"https://e.test/a.tar.gz?x=1#other","kind":"link","mime":"application/gzip"}
        ]);
        let filtered = call(
            json!({"operation":"filter","candidates":candidate_list,"presets":[{"id":"gz","label":"Gzip archives","extensions":["tar.gz"],"types":["link"]}],"enabledPresetIds":["gz"],"query":"tar.gz","queryMode":"text"}),
        );
        assert_eq!(filtered["count"], 1);
        let dta_archives = call(json!({"operation":"filter","candidates":[
            {"url":"https://e.test/part.z01","kind":"link"},
            {"url":"https://e.test/part.r00","kind":"link"},
            {"url":"https://e.test/archive.tar.gz","kind":"link"}
        ],"presets":catalog()["presets"],"enabledPresetIds":["deffilter-arch"]}));
        assert_eq!(dta_archives["count"], 3);
        let per_view = call(json!({"operation":"filter","candidates":[
            {"url":"https://e.test/shared.bin","viewId":101,"sourceUrl":"about:newtab"},
            {"url":"https://e.test/shared.bin","viewId":102,"sourceUrl":"https://other.test/page"},
            {"url":"https://e.test/shared.bin","viewId":101,"sourceUrl":"about:newtab"}
        ]}));
        assert_eq!(per_view["count"], 2);
        assert_eq!(per_view["candidates"][0]["viewId"], 101);
        assert_eq!(per_view["candidates"][0]["sourceUrl"], "about:newtab");
        assert_eq!(per_view["candidates"][1]["viewId"], 102);
        assert_eq!(
            call(
                json!({"operation":"filter","candidates":[{"url":"https://e.test/a","viewId":"101"}]})
            )["ok"],
            false
        );
        let filename_extension = call(
            json!({"operation":"filter","candidates":[{"url":"https://e.test/download","filename":"local.JXL","kind":"link"}],"presets":[{"id":"custom","label":"JXL","extensions":["jxl"],"types":["link"]}],"enabledPresetIds":["custom"]}),
        );
        assert_eq!(filename_extension["count"], 1);
        let custom_glob = call(
            json!({"operation":"filter","candidates":[candidate("https://e.test/a.png")],"presets":[{"id":"custom","label":"PNG files","expression":"*.png","types":["link"]}],"enabledPresetIds":["custom"]}),
        );
        assert_eq!(custom_glob["count"], 1);
        let glob = call(
            json!({"operation":"filter","candidates":[candidate("https://e.test/a.png")],"query":"*.PNG","queryMode":"glob"}),
        );
        assert_eq!(glob["count"], 1);
        let regex = call(
            json!({"operation":"filter","candidates":[candidate("https://e.test/a.jpeg")],"query":"/\\.jpe?g$/i","queryMode":"regex"}),
        );
        assert_eq!(regex["count"], 1);
        let unsupported = call(
            json!({"operation":"filter","candidates":[candidate("https://e.test/a")],"query":"/(?=a)a/","queryMode":"regex"}),
        );
        assert_eq!(unsupported["ok"], false);
    }

    #[test]
    fn custom_preset_validation_is_bounded_and_returns_only_normalized_fields() {
        let valid = call(json!({"operation":"validatePresets","presets":[
            {"id":"custom_archive-1","label":"Archives","extensions":[".tar.gz","TAR.GZ"],"mimeTypes":["application/gzip"],"types":["link"],"unexpected":{"arbitrary":true}},
            {"id":"glob-notation","label":"Simple wildcard notation","extensions":["*.JXL"],"types":["media"]},
            {"id":"by-name","label":"Names","expression":"*.JXL,*.AVIF","types":["media"]}
        ]}));
        assert_eq!(valid["ok"], true);
        assert_eq!(valid["count"], 3);
        assert_eq!(valid["errors"].as_array().unwrap().len(), 0);
        assert_eq!(valid["presets"][1]["extensions"], json!(["jxl"]));
        assert_eq!(valid["presets"][0]["extensions"], json!(["tar.gz"]));
        assert!(valid["presets"][0].get("unexpected").is_none());
        let matching = call(json!({"operation":"filter","candidates":[
            {"url":"https://e.test/local.jxl","kind":"media"},
            {"url":"https://e.test/local.svg","kind":"media"}
        ],"presets":valid["presets"],"enabledPresetIds":["by-name"]}));
        assert_eq!(matching["count"], 1);
        let invalid = call(json!({"operation":"validatePresets","presets":[
            {"id":"bad id","label":"Invalid","extensions":["exe"],"types":["link"]},
            {"id":"duplicate","label":"Valid","extensions":["exe"],"types":["link"]},
            {"id":"duplicate","label":"Duplicate","extensions":["zip"],"types":["link"]},
            {"id":"empty","label":"Empty types","extensions":["zip"],"types":[]},
            {"id":"no-match","label":"No criteria","types":["link"]},
            {"id":"bad-mime","label":"Bad MIME","mimeTypes":["application//zip"],"types":["link"]},
            {"id":"too-many-types","label":"Too many types","extensions":["zip"],"types":["link","media","text","link"]},
            {"id":"duplicate-type","label":"Duplicate type","extensions":["zip"],"types":["link","link"]}
        ]}));
        assert_eq!(invalid["ok"], true);
        assert_eq!(invalid["count"], 1);
        assert_eq!(invalid["errors"].as_array().unwrap().len(), 7);
        let rejected_filter = call(
            json!({"operation":"filter","candidates":[candidate("https://e.test/a.zip")],"presets":[{"id":"p","label":"bad","extensions":["../zip"],"types":["link"]}],"enabledPresetIds":["p"]}),
        );
        assert_eq!(rejected_filter["ok"], false);
    }

    #[test]
    fn regex_and_range_limits_are_rejected_before_work() {
        let realistic = (0..10_000)
            .map(|index| json!({"url":format!("https://downloads.test/files/item-{index}.bin"),"title":"downloadable file"}))
            .collect::<Vec<_>>();
        let all_files = call(
            json!({"operation":"filter","candidates":realistic,"presets":catalog()["presets"],"enabledPresetIds":["deffilter-all","deffilter-arch","deffilter-img","deffilter-doc","deffilter-vid"]}),
        );
        assert_eq!(all_files["count"], 10_000);
        let expensive = (0..2_000)
            .map(|index| json!({"url":format!("https://e.test/{index}"),"description":"x".repeat(2048)}))
            .collect::<Vec<_>>();
        let error =
            filter(&json!({"candidates":expensive,"query":"x".repeat(256),"queryMode":"regex"}))
                .unwrap_err();
        assert!(error.contains("bounded pattern-by-input work budget"));
        for text in [
            "https://e.test/[1:0:1]",
            "https://e.test/[1:3:0]",
            "https://e.test/[1:1000000]",
            "https://e.test/[a:z:-2147483648]",
            &format!("https://e.test{}", "[0:9999]".repeat(9)),
            &format!("https://e.test{}", "x".repeat(8192) + "[0:9999]"),
        ] {
            assert_eq!(call(json!({"operation":"expand","text":text}))["ok"], false);
        }
        assert_eq!(
            call(json!({"operation":"expand","text":"https://e.test/[a:a:-9223372036854775808]"}))
                ["urls"],
            json!(["https://e.test/a"])
        );
        assert_eq!(
            call(json!({"operation":"expand","text":"http://[::1]/file"}))["urls"],
            json!(["http://[::1]/file"])
        );
        assert_eq!(
            call(json!({"operation":"expand","text":"https://e.test/[009:011][a:b]"}))["urls"],
            json!([
                "https://e.test/009a",
                "https://e.test/009b",
                "https://e.test/010a",
                "https://e.test/010b",
                "https://e.test/011a",
                "https://e.test/011b"
            ])
        );
    }

    #[test]
    fn edited_all_files_id_respects_its_restrictive_matcher() {
        let candidates = json!([
            {"url":"https://e.test/a.bin","kind":"link","mime":"application/octet-stream"},
            {"url":"https://e.test/b.special","kind":"link","mime":"application/x-special"}
        ]);
        let result = filter(&json!({
            "candidates": candidates,
            "presets": [{
                "id":"deffilter-all",
                "label":"All files",
                "mimeTypes":["application/x-special"],
                "types":["link"]
            }],
            "enabledPresetIds":["deffilter-all"]
        }))
        .unwrap();
        assert_eq!(result["count"], 1);
        assert_eq!(result["candidates"][0]["url"], "https://e.test/b.special");
    }

    #[test]
    fn rename_preserves_imported_item_indices_without_global_override() {
        let result = rename(&json!({
            "candidates":[
                {"url":"https://e.test/a.bin","filename":"a.bin","idx":4},
                {"url":"https://e.test/b.bin","filename":"b.bin","idx":5}
            ],
            "mask":"*idx*.*ext*"
        }))
        .unwrap();
        assert_eq!(result["files"][0]["relativePath"], "004.bin");
        assert_eq!(result["files"][1]["relativePath"], "005.bin");
    }

    #[test]
    fn rename_reuses_source_filename_and_json_roundtrips_it() {
        let first = call(json!({"operation":"rename","candidates":[
            {"url":"https://files.test/alpha.txt","filename":"alpha.txt"}
        ],"mask":"dl-*name*.*ext*"}));
        assert_eq!(first["files"][0]["relativePath"], "dl-alpha.txt");
        assert_eq!(first["files"][0]["sourceFilename"], "alpha.txt");

        let repeated = call(json!({"operation":"rename","candidates":first["files"].clone(),"mask":"dl-*name*.*ext*"}));
        assert_eq!(repeated["files"][0]["relativePath"], "dl-alpha.txt");
        assert_eq!(repeated["files"][0]["sourceFilename"], "alpha.txt");

        let updated_header = call(json!({"operation":"rename","candidates":[
            {"url":"https://files.test/alpha.txt","filename":"old-dl-alpha.txt","sourceFilename":"header-name.bin"}
        ],"mask":"dl-*name*.*ext*"}));
        assert_eq!(updated_header["files"][0]["relativePath"], "dl-header-name.bin");
        assert_eq!(updated_header["files"][0]["sourceFilename"], "header-name.bin");

        let exported = call(json!({"operation":"exportMetadata","format":"json","items":updated_header["files"].clone()}));
        let imported = call(json!({"operation":"importMetadata","format":"json","data":exported["data"]}));
        assert_eq!(imported["items"][0]["sourceFilename"], "header-name.bin");

        let url_only = call(json!({"operation":"rename","candidates":[
            {"url":"https://files.test/alpha.txt"}
        ],"mask":"dl-*name*.*ext*"}));
        assert_eq!(url_only["files"][0]["relativePath"], "dl-alpha.txt");
        assert_eq!(url_only["files"][0]["sourceFilename"], "alpha.txt");
        let url_only_again = call(json!({"operation":"rename","candidates":url_only["files"].clone(),"mask":"dl-*name*.*ext*"}));
        assert_eq!(url_only_again["files"][0]["relativePath"], "dl-alpha.txt");
        assert_eq!(url_only_again["files"][0]["sourceFilename"], "alpha.txt");
        let url_only_export = call(json!({"operation":"exportMetadata","format":"json","items":url_only["files"].clone()}));
        let url_only_import = call(json!({"operation":"importMetadata","format":"json","data":url_only_export["data"]}));
        assert_eq!(url_only_import["items"][0]["sourceFilename"], "alpha.txt");
    }

    #[test]
    fn rename_persists_explicit_global_date_parts_across_response_replan() {
        let initial = call(json!({
            "operation":"rename",
            "candidates":[{"url":"https://files.test/download","filename":"old.bin"}],
            "mask":"*y*-*m*-*d*_*hh*.*mm*.*ss*_*name*.*ext*",
            "dateParts":{"y":2025,"m":6,"d":7,"hh":8,"mm":9,"ss":10}
        }));
        assert_eq!(initial["files"][0]["dateParts"], json!({"y":2025,"m":6,"d":7,"hh":8,"mm":9,"ss":10}));
        let response_replan = call(json!({
            "operation":"rename",
            "candidates":[{
                "url":"https://files.test/download",
                "filename":"header.bin",
                "sourceFilename":"header.bin",
                "dateParts":initial["files"][0]["dateParts"].clone()
            }],
            "mask":"*y*-*m*-*d*_*hh*.*mm*.*ss*_*name*.*ext*"
        }));
        assert_eq!(response_replan["files"][0]["relativePath"], "2025-06-07_08.09.10_header.bin");
        assert_eq!(response_replan["files"][0]["dateParts"], initial["files"][0]["dateParts"]);
        let exported = call(json!({"operation":"exportMetadata","format":"json","items":initial["files"].clone()}));
        let imported = call(json!({"operation":"importMetadata","format":"json","data":exported["data"]}));
        assert_eq!(imported["items"][0]["dateParts"], initial["files"][0]["dateParts"]);
    }

    #[test]
    fn mime_database_covers_dta_and_common_modern_types_without_dropping_aliases() {
        let result = rename(&json!({
            "candidates":[
                {"url":"https://e.test/picture.bin","mime":"image/heif"},
                {"url":"https://e.test/audio","mime":"audio/flac"},
                {"url":"https://e.test/document","mime":"application/vnd.openxmlformats-officedocument.wordprocessingml.document"},
                {"url":"https://e.test/photo.jpeg","mime":"image/jpeg"}
            ],
            "mask":"*name*.*ext*"
        }))
        .unwrap();
        let files = result["files"].as_array().unwrap();
        assert_eq!(files[0]["relativePath"], "picture.heic");
        assert_eq!(files[1]["relativePath"], "audio.flac");
        assert_eq!(files[2]["relativePath"], "document.docx");
        assert_eq!(files[3]["relativePath"], "photo.jpeg");
    }

    #[test]
    fn rename_supports_reference_dates_flat_tags_and_safe_paths() {
        let records = json!([{"url":"https://cdn.test/a%20file.jpeg?x/y=2","filename":"a file.jpeg","mime":"image/png","title":"Title","referrer":"https://ref.test/dir/page.html","description":"caption"}]);
        let result = call(
            json!({"operation":"rename","candidates":records,"mask":"*flatname*_*ext*_*refhost*_*qstring*_*date*_*idx*","dateParts":{"y":2024,"m":3,"d":4,"hh":5,"mm":6,"ss":7},"startIndex":2}),
        );
        assert_eq!(
            result["files"][0]["relativePath"],
            "a file_png_ref.test_x-y=2_20240304T050607_002"
        );
        let referrer_names = call(
            json!({"operation":"rename","candidates":[{"url":"https://e.test/download","filename":"download","referrer":"https://ref.test/path/source.jpeg"}],"mask":"*refname*.*refext*"}),
        );
        assert_eq!(referrer_names["files"][0]["relativePath"], "source.jpeg");
        let per_item = call(
            json!({"operation":"rename","candidates":[{"url":"https://e.test/file.bin","filename":"file.bin","mask":"*name*.*ext*","subfolder":"*host*/item-*idx*","idx":7,"batch":3,"startDate":1700000000000u64,"dateParts":{"y":2024,"m":1,"d":2,"hh":3,"mm":4,"ss":5}}]}),
        );
        assert_eq!(
            per_item["files"][0]["relativePath"],
            "e.test/item-007/file.bin"
        );
        assert_eq!(per_item["files"][0]["idx"], 7);
        assert_eq!(per_item["files"][0]["batch"], 3);
        assert_eq!(per_item["files"][0]["startDate"], 1700000000000u64);
        assert_eq!(per_item["files"][0]["dateParts"]["y"], 2024);
        let duplicate_paths = call(
            json!({"operation":"rename","candidates":[candidate("https://e.test/a.bin"),candidate("https://e.test/b.bin")],"mask":"same.bin"}),
        );
        assert_eq!(duplicate_paths["ok"], true);
        assert_eq!(duplicate_paths["collisionCount"], 1);
        let compatible_alias = call(
            json!({"operation":"rename","candidates":[{"url":"https://e.test/photo.jpeg","filename":"photo.jpeg","mime":"image/jpeg"}],"mask":"*name*.*ext*"}),
        );
        assert_eq!(compatible_alias["files"][0]["relativePath"], "photo.jpeg");
        let provenance = call(
            json!({"operation":"rename","candidates":[{"url":"https://e.test/file.bin","filename":"file.bin","viewId":17,"sourceUrl":"https://page.test/collection","referrer":"https://page.test/"}],"mask":"*name*.*ext*"}),
        );
        assert_eq!(provenance["files"][0]["viewId"], 17);
        assert_eq!(
            provenance["files"][0]["sourceUrl"],
            "https://page.test/collection"
        );
        assert_eq!(provenance["files"][0]["referrer"], "https://page.test/");
        assert_eq!(
            call(
                json!({"operation":"rename","candidates":[candidate("https://e.test/file")],"mask":"../*name*"})
            )["ok"],
            false
        );
        assert_eq!(
            call(
                json!({"operation":"rename","candidates":[candidate("https://e.test/file")],"mask":"CON.txt"})
            )["ok"],
            false
        );
        assert_eq!(
            call(
                json!({"operation":"rename","candidates":[candidate("https://e.test/file")],"mask":"*unknown*"})
            )["ok"],
            false
        );
        assert_eq!(
            call(
                json!({"operation":"rename","candidates":[candidate("https://e.test/file")],"mask":"unmatched*"})
            )["ok"],
            false
        );
    }

    #[test]
    fn metadata_import_export_preserves_dta_fields_and_rejects_unsupported_schemes() {
        let imported = call(
            json!({"operation":"importMetadata","format":"json","data":"[{\"url\":\"https://e.test/a#fragment\",\"fileName\":\"a.bin\",\"referer\":\"https://ref.test/\",\"mask\":\"*name*.*ext*\",\"batch\":3,\"idx\":4}]"}),
        );
        assert_eq!(imported["count"], 1);
        assert_eq!(imported["items"][0]["filename"], "a.bin");
        assert_eq!(imported["items"][0]["referrer"], "https://ref.test/");
        assert_eq!(imported["items"][0]["batch"], 3);
        let duplicate_import = call(json!({"operation":"normalizeImportedRecords","records":[
            {"url":"https://e.test/same","filename":"first.bin","mask":"*name*"},
            {"url":"https://e.test/same","filename":"second.bin","mask":"*name*"}
        ]}));
        assert_eq!(duplicate_import["count"], 2);
        let exported =
            call(json!({"operation":"exportMetadata","format":"aria2","items":imported["items"]}));
        assert!(
            exported["data"]
                .as_str()
                .unwrap()
                .contains("referer=https://ref.test/")
        );
        let exported_json =
            call(json!({"operation":"exportMetadata","format":"json","items":imported["items"]}));
        let roundtrip = call(
            json!({"operation":"importMetadata","format":"json","data":exported_json["data"]}),
        );
        assert_eq!(roundtrip["items"][0]["filename"], "a.bin");
        let text = call(
            json!({"operation":"importMetadata","format":"text","data":"Links: https://a.test/one,https://b.test/two\nnot a URL"}),
        );
        assert_eq!(text["count"], 2);
        assert_eq!(text["items"][0]["url"], "https://a.test/one");
        assert_eq!(text["items"][1]["url"], "https://b.test/two");
        assert_eq!(text["warnings"].as_array().unwrap().len(), 1);
        let aria_safe = call(
            json!({"operation":"exportMetadata","format":"aria2","items":[{"url":"https://e.test/a","filename":"safe\nInjected: true"}]}),
        );
        assert_eq!(aria_safe["warnings"].as_array().unwrap().len(), 1);
        assert!(!aria_safe["data"].as_str().unwrap().contains("Injected"));
        let aria = call(
            json!({"operation":"importMetadata","format":"aria2","data":"https://e.test/a\n  referer=https://ref.test/\n  out=a.bin"}),
        );
        assert_eq!(aria["items"][0]["filename"], "a.bin");
        assert_eq!(
            call(
                json!({"operation":"normalizeImportedRecords","records":[{"url":"file:///tmp/a"}]})
            )["count"],
            0
        );
    }

    #[test]
    fn mixed_queue_releases_seeds_and_counts_adopted_and_forced_jobs() {
        let mut request = json!({"operation":"schedule","globalLimit":3,"torrentLimit":1,"jobs":[
            {"id":"legacy","state":"running","host":"@system"},
            {"id":"seed","kind":"torrent","state":"seeding"},
            {"id":"t1","kind":"torrent","state":"queued"},
            {"id":"t2","kind":"torrent","state":"queued"},
            {"id":"web","host":"a.test","state":"queued"},
            {"id":"later","host":"b.test","state":"queued"}
        ]});
        assert_eq!(call(request.clone())["readyIds"], json!(["t1", "web"]));
        // A forced start already owns a slot, even when last in the list.
        request["jobs"][3]["state"] = json!("running");
        assert_eq!(call(request.clone())["readyIds"], json!(["web"]));
        request["jobs"][3]["state"] = json!("seeding");
        assert_eq!(call(request)["readyIds"], json!(["t1", "web"]));
    }

    #[test]
    fn scheduler_respects_running_global_host_paused_and_order() {
        let result = call(
            json!({"operation":"schedule","globalLimit":3,"perHostLimit":1,"jobs":[
                {"id":"run","host":"a.test","state":"running"},{"id":"paused","host":"b.test","state":"paused","order":0},
                {"id":"b2","host":"b.test","state":"queued","order":2},{"id":"b1","host":"b.test","state":"queued","order":1},
                {"id":"a2","host":"a.test","state":"queued","order":3},{"id":"c1","host":"c.test","state":"queued","order":4}
            ]}),
        );
        assert_eq!(result["readyIds"], json!(["b1", "c1"]));
    }
}
