/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#[cfg(feature = "allocator")]
extern crate ladybird_allocator;

#[path = "../../../../RustDemangle.rs"]
mod rust_demangle;

#[path = "../../../../RustPanic.rs"]
mod rust_panic;

use crate::rust_panic::abort_on_panic;
use adblock::resources::{InMemoryResourceStorage, MimeType, Resource, ResourceType};
use std::collections::HashMap;
use std::collections::HashSet;

const MAX_RESOURCE_PACK_BYTES: usize = 16 * 1024 * 1024;
const MAX_RESOURCES: usize = 2048;
const MAX_RESOURCE_BYTES: usize = 1024 * 1024;
const MAX_TOTAL_RESOURCE_BYTES: usize = 8 * 1024 * 1024;
const MAX_RESOURCE_NAME_BYTES: usize = 255;
const MAX_RESOURCE_ALIASES: usize = 64;

#[repr(C)]
pub struct ContentBlockerString {
    pub data: *mut u8,
    pub length: usize,
}

/// An owned result of a network request check. Release all returned strings together with
/// `rust_content_blocker_free_decision`; do not free individual fields or call it twice.
#[repr(C)]
pub struct ContentBlockerDecision {
    pub valid: u8,
    pub should_block: u8,
    pub important: u8,
    pub redirect: ContentBlockerString,
    pub rewritten_url: ContentBlockerString,
    pub filter: ContentBlockerString,
    pub exception: ContentBlockerString,
}

impl ContentBlockerDecision {
    fn invalid() -> Self {
        Self {
            valid: 0,
            should_block: 0,
            important: 0,
            redirect: string_to_ffi(String::new()),
            rewritten_url: string_to_ffi(String::new()),
            filter: string_to_ffi(String::new()),
            exception: string_to_ffi(String::new()),
        }
    }
}

pub struct ContentBlockerEngine {
    engine: adblock::engine::Engine,
    generic_selector_list_rules: GenericSelectorListRules,
    debug: bool,
}

#[derive(Default)]
struct GenericSelectorListRules {
    always_needed: HashSet<String>,
    by_class: HashMap<String, Vec<String>>,
    by_id: HashMap<String, Vec<String>>,
}

enum SelectorKey {
    Class(String),
    Id(String),
}

/// The bytes as a string, or none where they are not UTF-8.
fn as_str(bytes: ak::Span<'_, u8>) -> Option<&str> {
    std::str::from_utf8(bytes.as_slice()).ok()
}

fn standard_base64_decoded_length(encoded: &str) -> Option<usize> {
    let bytes = encoded.as_bytes();
    if bytes.len() % 4 != 0 {
        return None;
    }
    let padding = bytes.iter().rev().take_while(|byte| **byte == b'=').count();
    if padding > 2 {
        return None;
    }
    let data_length = bytes.len().checked_sub(padding)?;
    if bytes[..data_length]
        .iter()
        .any(|byte| !byte.is_ascii_alphanumeric() && !matches!(byte, b'+' | b'/'))
        || bytes[data_length..].iter().any(|byte| *byte != b'=')
    {
        return None;
    }
    if padding == 1 && (base64_value(bytes[data_length - 1])? & 0b11) != 0 {
        return None;
    }
    if padding == 2 && (base64_value(bytes[data_length - 1])? & 0b1111) != 0 {
        return None;
    }
    (bytes.len() / 4).checked_mul(3)?.checked_sub(padding)
}

fn base64_value(byte: u8) -> Option<u8> {
    match byte {
        b'A'..=b'Z' => Some(byte - b'A'),
        b'a'..=b'z' => Some(byte - b'a' + 26),
        b'0'..=b'9' => Some(byte - b'0' + 52),
        b'+' => Some(62),
        b'/' => Some(63),
        _ => None,
    }
}

fn is_safe_resource_name(name: &str) -> bool {
    !name.is_empty()
        && name.len() <= MAX_RESOURCE_NAME_BYTES
        && name
            .bytes()
            .all(|byte| byte.is_ascii_alphanumeric() || matches!(byte, b'.' | b'_' | b'-'))
}

fn validated_resource_storage(bytes: &[u8]) -> Option<InMemoryResourceStorage> {
    if bytes.len() > MAX_RESOURCE_PACK_BYTES {
        return None;
    }
    let pack: serde_json::Value = serde_json::from_slice(bytes).ok()?;
    let pack_object = pack.as_object()?;
    if pack_object.len() != 2 || pack_object.get("version")?.as_u64()? != 1 {
        return None;
    }
    let resources = pack_object.get("resources")?.as_array()?;
    if resources.len() > MAX_RESOURCES {
        return None;
    }

    let mut storage = InMemoryResourceStorage::default();
    let mut total_decoded_bytes = 0usize;
    for value in resources.iter().cloned() {
        let object = value.as_object()?;
        if object.keys().any(|key| {
            !matches!(
                key.as_str(),
                "name" | "aliases" | "kind" | "content" | "dependencies" | "permission"
            )
        }) {
            return None;
        }
        let resource: Resource = serde_json::from_value(value).ok()?;
        if !is_safe_resource_name(&resource.name)
            || resource.aliases.len() > MAX_RESOURCE_ALIASES
            || resource.aliases.iter().any(|alias| !is_safe_resource_name(alias))
            || !resource.dependencies.is_empty()
            || resource.permission.to_bits() != 0
            || !resource.kind.supports_redirect()
        {
            return None;
        }
        if let ResourceType::Mime(mime_type) = &resource.kind {
            if matches!(mime_type, MimeType::Unknown | MimeType::FnJavascript) {
                return None;
            }
        } else {
            // Template resources are scriptlets, not redirect payloads.
            return None;
        }
        let decoded_length = standard_base64_decoded_length(&resource.content)?;
        if decoded_length > MAX_RESOURCE_BYTES {
            return None;
        }
        total_decoded_bytes = total_decoded_bytes.checked_add(decoded_length)?;
        if total_decoded_bytes > MAX_TOTAL_RESOURCE_BYTES {
            return None;
        }
        storage.add_resource(resource).ok()?;
    }
    Some(storage)
}

fn string_to_ffi(string: String) -> ContentBlockerString {
    if string.is_empty() {
        return ContentBlockerString {
            data: std::ptr::null_mut(),
            length: 0,
        };
    }

    let bytes = Box::leak(string.into_bytes().into_boxed_slice());
    let data = bytes.as_mut_ptr();
    let length = bytes.len();

    ContentBlockerString { data, length }
}

fn for_each_selector_list_item(selector: &str, mut callback: impl FnMut(&str)) {
    let mut start = 0;
    let mut parenthesis_depth: u32 = 0;
    let mut bracket_depth: u32 = 0;
    let mut quote = None;
    let mut escaped = false;

    for (index, character) in selector.char_indices() {
        if escaped {
            escaped = false;
            continue;
        }

        if character == '\\' {
            escaped = true;
            continue;
        }

        if let Some(quote_character) = quote {
            if character == quote_character {
                quote = None;
            }
            continue;
        }

        match character {
            '"' | '\'' => quote = Some(character),
            '(' => parenthesis_depth += 1,
            ')' => parenthesis_depth = parenthesis_depth.saturating_sub(1),
            '[' => bracket_depth += 1,
            ']' => bracket_depth = bracket_depth.saturating_sub(1),
            ',' if parenthesis_depth == 0 && bracket_depth == 0 => {
                callback(&selector[start..index]);
                start = index + character.len_utf8();
            }
            _ => {}
        }
    }

    callback(&selector[start..]);
}

fn selector_key_from_start(selector: &str) -> Option<SelectorKey> {
    let selector = selector.trim_start();
    let marker = selector.chars().next()?;
    if marker != '.' && marker != '#' {
        return None;
    }

    let mut end = marker.len_utf8();
    for (offset, character) in selector[end..].char_indices() {
        if character == '\\' {
            return None;
        }
        if !character.is_alphanumeric() && character != '_' && character != '-' {
            break;
        }
        end = marker.len_utf8() + offset + character.len_utf8();
    }

    if end == marker.len_utf8() {
        return None;
    }

    let key = selector[marker.len_utf8()..end].to_string();
    match marker {
        '.' => Some(SelectorKey::Class(key)),
        '#' => Some(SelectorKey::Id(key)),
        _ => None,
    }
}

impl GenericSelectorListRules {
    fn from_rules(rules: &str) -> Self {
        let mut selector_list_rules = Self::default();

        for line in rules.lines() {
            let trimmed_line = line.trim();
            if trimmed_line.is_empty() || trimmed_line.starts_with('!') || trimmed_line.starts_with('[') {
                continue;
            }

            let Ok(filter) = adblock::filters::cosmetic::CosmeticFilter::parse(
                trimmed_line,
                false,
                adblock::resources::PermissionMask::default(),
            ) else {
                continue;
            };

            let generic_filter = if filter.has_hostname_constraint() {
                filter.hidden_generic_rule()
            } else {
                Some(filter)
            };

            let Some(generic_filter) = generic_filter else {
                continue;
            };
            let Some(selector) = generic_filter.plain_css_selector() else {
                continue;
            };
            selector_list_rules.add_selector(selector);
        }

        selector_list_rules
    }

    fn add_selector(&mut self, selector: &str) {
        let mut selector_list_item_count = 0;
        let mut has_unkeyable_item = false;
        let mut class_keys = HashSet::new();
        let mut id_keys = HashSet::new();
        for_each_selector_list_item(selector, |selector_list_item| {
            selector_list_item_count += 1;

            match selector_key_from_start(selector_list_item) {
                Some(SelectorKey::Class(class)) => {
                    class_keys.insert(class);
                }
                Some(SelectorKey::Id(id)) => {
                    id_keys.insert(id);
                }
                None => has_unkeyable_item = true,
            }
        });

        if selector_list_item_count < 2 {
            return;
        }

        let selector = selector.to_string();
        if has_unkeyable_item {
            self.always_needed.insert(selector);
            return;
        }

        for class in class_keys {
            self.by_class.entry(class).or_default().push(selector.clone());
        }
        for id in id_keys {
            self.by_id.entry(id).or_default().push(selector.clone());
        }
    }

    fn hidden_selectors(
        &self,
        classes: impl IntoIterator<Item = impl AsRef<str>>,
        ids: impl IntoIterator<Item = impl AsRef<str>>,
        exceptions: &HashSet<String>,
    ) -> Vec<String> {
        let mut selectors: Vec<_> = self
            .always_needed
            .iter()
            .filter(|selector| !exceptions.contains(*selector))
            .cloned()
            .collect();

        for class in classes {
            if let Some(class_selectors) = self.by_class.get(class.as_ref()) {
                selectors.extend(
                    class_selectors
                        .iter()
                        .filter(|selector| !exceptions.contains(*selector))
                        .cloned(),
                );
            }
        }

        for id in ids {
            if let Some(id_selectors) = self.by_id.get(id.as_ref()) {
                selectors.extend(
                    id_selectors
                        .iter()
                        .filter(|selector| !exceptions.contains(*selector))
                        .cloned(),
                );
            }
        }

        selectors
    }

    fn has_hidden_selectors_for_class_or_id(
        &self,
        classes: impl IntoIterator<Item = impl AsRef<str>>,
        ids: impl IntoIterator<Item = impl AsRef<str>>,
        exceptions: &HashSet<String>,
    ) -> bool {
        for class in classes {
            if let Some(class_selectors) = self.by_class.get(class.as_ref())
                && class_selectors.iter().any(|selector| !exceptions.contains(selector))
            {
                return true;
            }
        }

        for id in ids {
            if let Some(id_selectors) = self.by_id.get(id.as_ref())
                && id_selectors.iter().any(|selector| !exceptions.contains(selector))
            {
                return true;
            }
        }

        false
    }
}

fn cosmetic_css_for_url(engine: &ContentBlockerEngine, url: &str, classes: &[&str], ids: &[&str]) -> String {
    let resources = engine.engine.url_cosmetic_resources(url);
    let mut selectors = resources.hide_selectors;

    if !resources.generichide {
        selectors.extend(engine.engine.hidden_class_id_selectors(
            classes.iter().copied(),
            ids.iter().copied(),
            &resources.exceptions,
        ));
        selectors.extend(engine.generic_selector_list_rules.hidden_selectors(
            classes.iter().copied(),
            ids.iter().copied(),
            &resources.exceptions,
        ));
    }

    let mut selector_styles: Vec<_> = selectors
        .into_iter()
        .map(|selector| (selector, "display: none !important".to_string()))
        .collect();

    for action in resources.procedural_actions {
        let Ok(filter) = serde_json::from_str::<adblock::cosmetic_filter_cache::ProceduralOrActionFilter>(&action)
        else {
            continue;
        };
        if let Some((selector, style)) = filter.as_css() {
            selector_styles.push((selector, style));
        }
    }

    selector_styles.sort_unstable();
    selector_styles.dedup();

    let mut css = String::new();
    for (selector, style) in selector_styles {
        css.push_str(&selector);
        css.push_str(" { ");
        css.push_str(&style);
        if !style.trim_end().ends_with(';') {
            css.push(';');
        }
        css.push_str(" }\n");
    }
    css
}

fn has_generic_cosmetic_selectors_for_url(
    engine: &ContentBlockerEngine,
    url: &str,
    classes: &[&str],
    ids: &[&str],
) -> bool {
    let resources = engine.engine.url_cosmetic_resources(url);
    if resources.generichide {
        return false;
    }

    !engine
        .engine
        .hidden_class_id_selectors(classes.iter().copied(), ids.iter().copied(), &resources.exceptions)
        .is_empty()
        || engine.generic_selector_list_rules.has_hidden_selectors_for_class_or_id(
            classes.iter().copied(),
            ids.iter().copied(),
            &resources.exceptions,
        )
}

/// An engine for `rules`, which C++ frees with `rust_content_blocker_free`, or null where the rules are not UTF-8.
#[unsafe(no_mangle)]
pub extern "C" fn rust_content_blocker_create(rules: ak::Span<'_, u8>) -> *mut ContentBlockerEngine {
    rust_content_blocker_create_with_debug(rules, false)
}

/// Like `rust_content_blocker_create`, with optional rule-attribution storage. Debug storage
/// increases engine memory use and is disabled by default.
#[unsafe(no_mangle)]
pub extern "C" fn rust_content_blocker_create_with_debug(
    rules: ak::Span<'_, u8>,
    debug: bool,
) -> *mut ContentBlockerEngine {
    abort_on_panic(|| {
        let Some(rules) = as_str(rules) else {
            return std::ptr::null_mut();
        };

        let mut filter_set = adblock::lists::FilterSet::new(debug);
        filter_set.add_filter_list(rules.to_string(), adblock::lists::ParseOptions::default());
        let engine = adblock::engine::Engine::new_with_filter_set(filter_set);
        let generic_selector_list_rules = GenericSelectorListRules::from_rules(rules);
        let engine = ContentBlockerEngine {
            engine,
            generic_selector_list_rules,
            debug,
        };
        Box::into_raw(Box::new(engine))
    })
}

/// Create an engine with a bounded, validated redirect-resource pack. Returns null without
/// exposing a partially initialized engine if either input is invalid.
#[unsafe(no_mangle)]
pub extern "C" fn rust_content_blocker_create_with_resource_pack(
    rules: ak::Span<'_, u8>,
    resource_pack: ak::Span<'_, u8>,
) -> *mut ContentBlockerEngine {
    abort_on_panic(|| {
        let Some(rules) = as_str(rules) else {
            return std::ptr::null_mut();
        };
        let Some(storage) = validated_resource_storage(resource_pack.as_slice()) else {
            return std::ptr::null_mut();
        };

        let mut filter_set = adblock::lists::FilterSet::new(false);
        filter_set.add_filter_list(rules.to_string(), adblock::lists::ParseOptions::default());
        let mut engine = adblock::engine::Engine::new_with_filter_set(filter_set);
        engine.use_resource_storage(storage);
        Box::into_raw(Box::new(ContentBlockerEngine {
            engine,
            generic_selector_list_rules: GenericSelectorListRules::from_rules(rules),
            debug: false,
        }))
    })
}

/// Replace only the resource storage after validating the full candidate pack.
#[unsafe(no_mangle)]
pub extern "C" fn rust_content_blocker_replace_resource_pack(
    engine: Option<&mut ContentBlockerEngine>,
    resource_pack: ak::Span<'_, u8>,
) -> bool {
    abort_on_panic(|| {
        let (Some(engine), Some(storage)) = (engine, validated_resource_storage(resource_pack.as_slice())) else {
            return false;
        };
        engine.engine.use_resource_storage(storage);
        true
    })
}

fn make_request(
    url: ak::Span<'_, u8>,
    source_url: ak::Span<'_, u8>,
    request_type: ak::Span<'_, u8>,
    method: ak::Span<'_, u8>,
) -> Option<adblock::request::Request> {
    let (Some(url), Some(source_url), Some(request_type), Some(method)) =
        (as_str(url), as_str(source_url), as_str(request_type), as_str(method))
    else {
        return None;
    };
    adblock::request::Request::new(url, source_url, request_type, method).ok()
}

fn check_network_request(
    engine: Option<&ContentBlockerEngine>,
    url: ak::Span<'_, u8>,
    source_url: ak::Span<'_, u8>,
    request_type: ak::Span<'_, u8>,
    method: ak::Span<'_, u8>,
) -> Option<adblock::blocker::BlockerResult> {
    let engine = engine?;
    let request = make_request(url, source_url, request_type, method)?;
    Some(engine.engine.check_network_request(&request))
}

fn check_request(
    engine: Option<&ContentBlockerEngine>,
    url: ak::Span<'_, u8>,
    source_url: ak::Span<'_, u8>,
    request_type: ak::Span<'_, u8>,
    method: ak::Span<'_, u8>,
) -> ContentBlockerDecision {
    let Some(result) = check_network_request(engine, url, source_url, request_type, method) else {
        return ContentBlockerDecision::invalid();
    };
    let engine = engine.expect("successful request check requires an engine");

    let should_block = result.should_block();
    ContentBlockerDecision {
        valid: 1,
        should_block: u8::from(should_block),
        important: u8::from(result.important),
        redirect: string_to_ffi(result.redirect.unwrap_or_default()),
        // Rewrites are applicable only when the request remains allowed.
        rewritten_url: string_to_ffi(if should_block {
            String::new()
        } else {
            result.rewritten_url.unwrap_or_default()
        }),
        filter: string_to_ffi(if engine.debug {
            result.filter.map(|filter| filter.to_string()).unwrap_or_default()
        } else {
            String::new()
        }),
        exception: string_to_ffi(if engine.debug {
            result
                .exception
                .map(|exception| exception.to_string())
                .unwrap_or_default()
        } else {
            String::new()
        }),
    }
}

/// Check a request with its actual method. Rule diagnostics are populated only when the engine
/// was created with `rust_content_blocker_create_with_debug(..., true)`.
#[unsafe(no_mangle)]
pub extern "C" fn rust_content_blocker_check(
    engine: Option<&ContentBlockerEngine>,
    url: ak::Span<'_, u8>,
    source_url: ak::Span<'_, u8>,
    request_type: ak::Span<'_, u8>,
    method: ak::Span<'_, u8>,
) -> ContentBlockerDecision {
    abort_on_panic(|| check_request(engine, url, source_url, request_type, method))
}

/// Return CSP directives for document and subdocument requests only. C++ owns the returned
/// UTF-8 string and releases it with `rust_content_blocker_free_string`.
#[unsafe(no_mangle)]
pub extern "C" fn rust_content_blocker_get_csp_directives(
    engine: Option<&ContentBlockerEngine>,
    url: ak::Span<'_, u8>,
    source_url: ak::Span<'_, u8>,
    request_type: ak::Span<'_, u8>,
    method: ak::Span<'_, u8>,
) -> ContentBlockerString {
    abort_on_panic(|| {
        let Some(engine) = engine else {
            return string_to_ffi(String::new());
        };
        let Some(request_type_text) = as_str(request_type) else {
            return string_to_ffi(String::new());
        };
        if request_type_text != "document" && request_type_text != "subdocument" {
            return string_to_ffi(String::new());
        }
        let Some(request) = make_request(url, source_url, request_type, method) else {
            return string_to_ffi(String::new());
        };
        string_to_ffi(engine.engine.get_csp_directives(&request).unwrap_or_default())
    })
}

/// # Safety
/// The decision must be a value returned by `rust_content_blocker_check` and must be freed once.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rust_content_blocker_free_decision(decision: ContentBlockerDecision) {
    abort_on_panic(|| {
        for string in [
            decision.redirect,
            decision.rewritten_url,
            decision.filter,
            decision.exception,
        ] {
            if !string.data.is_null() {
                drop(unsafe { Box::from_raw(std::ptr::slice_from_raw_parts_mut(string.data, string.length)) });
            }
        }
    });
}

/// # Safety
/// - `engine` must be null or a valid pointer returned by `rust_content_blocker_create`
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rust_content_blocker_free(engine: *mut ContentBlockerEngine) {
    abort_on_panic(|| {
        if !engine.is_null() {
            drop(unsafe { Box::from_raw(engine) });
        }
    });
}

#[unsafe(no_mangle)]
pub extern "C" fn rust_content_blocker_matches(
    engine: Option<&ContentBlockerEngine>,
    url: ak::Span<'_, u8>,
    source_url: ak::Span<'_, u8>,
    request_type: ak::Span<'_, u8>,
) -> bool {
    rust_content_blocker_matches_with_method(engine, url, source_url, request_type, ak::Span::default())
}

#[unsafe(no_mangle)]
pub extern "C" fn rust_content_blocker_matches_with_method(
    engine: Option<&ContentBlockerEngine>,
    url: ak::Span<'_, u8>,
    source_url: ak::Span<'_, u8>,
    request_type: ak::Span<'_, u8>,
    method: ak::Span<'_, u8>,
) -> bool {
    abort_on_panic(|| {
        check_network_request(engine, url, source_url, request_type, method).is_some_and(|result| result.should_block())
    })
}

/// C++ frees the returned string with `rust_content_blocker_free_string`.
#[unsafe(no_mangle)]
pub extern "C" fn rust_content_blocker_cosmetic_css(
    engine: Option<&ContentBlockerEngine>,
    url: ak::Span<'_, u8>,
    classes: ak::Span<'_, u8>,
    ids: ak::Span<'_, u8>,
) -> ContentBlockerString {
    abort_on_panic(|| {
        let Some(engine) = engine else {
            return string_to_ffi(String::new());
        };
        let Some(url) = as_str(url) else {
            return string_to_ffi(String::new());
        };
        let Some(classes) = as_str(classes) else {
            return string_to_ffi(String::new());
        };
        let Some(ids) = as_str(ids) else {
            return string_to_ffi(String::new());
        };

        let classes: Vec<_> = classes.lines().collect();
        let ids: Vec<_> = ids.lines().collect();
        string_to_ffi(cosmetic_css_for_url(engine, url, &classes, &ids))
    })
}

#[unsafe(no_mangle)]
pub extern "C" fn rust_content_blocker_has_generic_cosmetic_selectors(
    engine: Option<&ContentBlockerEngine>,
    url: ak::Span<'_, u8>,
    classes: ak::Span<'_, u8>,
    ids: ak::Span<'_, u8>,
) -> bool {
    abort_on_panic(|| {
        let Some(engine) = engine else {
            return false;
        };
        let Some(url) = as_str(url) else {
            return false;
        };
        let Some(classes) = as_str(classes) else {
            return false;
        };
        let Some(ids) = as_str(ids) else {
            return false;
        };

        let classes: Vec<_> = classes.lines().collect();
        let ids: Vec<_> = ids.lines().collect();
        has_generic_cosmetic_selectors_for_url(engine, url, &classes, &ids)
    })
}

/// # Safety
/// - `data` and `length` must match a string returned by `rust_content_blocker_cosmetic_css`
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rust_content_blocker_free_string(data: *mut u8, length: usize) {
    abort_on_panic(|| {
        if !data.is_null() {
            drop(unsafe { Box::from_raw(std::ptr::slice_from_raw_parts_mut(data, length)) });
        }
    });
}

#[cfg(test)]
mod tests {
    use super::*;

    fn engine(rules: &str, debug: bool) -> ContentBlockerEngine {
        let mut filter_set = adblock::lists::FilterSet::new(debug);
        filter_set.add_filter_list(rules.to_string(), Default::default());
        ContentBlockerEngine {
            engine: adblock::engine::Engine::new_with_filter_set(filter_set),
            generic_selector_list_rules: GenericSelectorListRules::from_rules(rules),
            debug,
        }
    }

    fn bytes(value: &[u8]) -> ak::Span<'_, u8> {
        ak::Span::new(value)
    }

    fn redirect_resource(name: &str, aliases: Vec<String>, encoded_content: &str) -> Resource {
        Resource {
            name: name.to_string(),
            aliases,
            kind: ResourceType::Mime(MimeType::ImagePng),
            content: encoded_content.to_string(),
            dependencies: vec![],
            permission: Default::default(),
        }
    }

    fn resource_pack(resources: Vec<Resource>) -> Vec<u8> {
        serde_json::to_vec(&serde_json::json!({ "version": 1, "resources": resources })).unwrap()
    }

    fn engine_with_resource_pack(rules: &str, pack: &[u8]) -> ContentBlockerEngine {
        let storage = validated_resource_storage(pack).expect("valid resource pack");
        let mut filter_set = adblock::lists::FilterSet::new(false);
        filter_set.add_filter_list(rules.to_string(), Default::default());
        let mut engine = adblock::engine::Engine::new_with_filter_set(filter_set);
        engine.use_resource_storage(storage);
        ContentBlockerEngine {
            engine,
            generic_selector_list_rules: GenericSelectorListRules::from_rules(rules),
            debug: false,
        }
    }

    fn check(
        engine: &ContentBlockerEngine,
        url: &str,
        source: &str,
        kind: &str,
        method: &str,
    ) -> ContentBlockerDecision {
        check_request(
            Some(engine),
            bytes(url.as_bytes()),
            bytes(source.as_bytes()),
            bytes(kind.as_bytes()),
            bytes(method.as_bytes()),
        )
    }

    fn ffi_string(value: &ContentBlockerString) -> String {
        if value.data.is_null() || value.length == 0 {
            return String::new();
        }
        let bytes = unsafe { std::slice::from_raw_parts(value.data, value.length) };
        String::from_utf8(bytes.to_vec()).unwrap()
    }

    #[test]
    fn ordinary_exception_and_important_precedence() {
        let ordinary = engine("||ads.example^$script\n@@||ads.example^$script", false);
        let decision = check(
            &ordinary,
            "https://ads.example/ad.js",
            "https://page.example/",
            "script",
            "GET",
        );
        assert_eq!(decision.valid, 1);
        assert_eq!(decision.should_block, 0);
        assert!(ffi_string(&decision.filter).is_empty());
        assert!(ffi_string(&decision.exception).is_empty());
        unsafe { rust_content_blocker_free_decision(decision) };

        assert!(!rust_content_blocker_matches(
            Some(&ordinary),
            bytes(b"https://ads.example/ad.js"),
            bytes(b"https://page.example/"),
            bytes(b"script"),
        ));

        let important = engine("||ads.example^$script,important\n@@||ads.example^$script", false);
        let decision = check(
            &important,
            "https://ads.example/ad.js",
            "https://page.example/",
            "script",
            "GET",
        );
        assert_eq!(decision.should_block, 1);
        assert_eq!(decision.important, 1);
        unsafe { rust_content_blocker_free_decision(decision) };
        assert!(rust_content_blocker_matches(
            Some(&important),
            bytes(b"https://ads.example/ad.js"),
            bytes(b"https://page.example/"),
            bytes(b"script"),
        ));
    }

    #[test]
    fn method_type_and_domain_constraints_are_applied() {
        let method_engine = engine("||ads.example^$script,method=post", false);
        let blocked = check(
            &method_engine,
            "https://ads.example/ad.js",
            "https://site.example/",
            "script",
            "POST",
        );
        assert_eq!(blocked.should_block, 1);
        unsafe { rust_content_blocker_free_decision(blocked) };
        let url = bytes(b"https://ads.example/ad.js");
        let source = bytes(b"https://site.example/");
        let kind = bytes(b"script");
        assert!(rust_content_blocker_matches_with_method(
            Some(&method_engine),
            url,
            source,
            kind,
            bytes(b"POST"),
        ));
        assert!(!rust_content_blocker_matches_with_method(
            Some(&method_engine),
            url,
            source,
            kind,
            bytes(b"GET"),
        ));
        assert!(!rust_content_blocker_matches(Some(&method_engine), url, source, kind));
        for (source, kind, method) in [
            ("https://site.example/", "image", "POST"),
            ("https://site.example/", "script", "GET"),
        ] {
            let allowed = check(&method_engine, "https://ads.example/ad.js", source, kind, method);
            assert_eq!(allowed.should_block, 0);
            unsafe { rust_content_blocker_free_decision(allowed) };
        }

        let domain_engine = engine("||ads.example^$script,domain=site.example", false);
        let in_scope = check(
            &domain_engine,
            "https://ads.example/ad.js",
            "https://site.example/",
            "script",
            "GET",
        );
        assert_eq!(in_scope.should_block, 1);
        unsafe { rust_content_blocker_free_decision(in_scope) };
        let out_of_scope = check(
            &domain_engine,
            "https://ads.example/ad.js",
            "https://other.example/",
            "script",
            "GET",
        );
        assert_eq!(out_of_scope.should_block, 0);
        unsafe { rust_content_blocker_free_decision(out_of_scope) };
    }

    #[test]
    fn rewrite_applies_to_allowed_requests_and_redirect_rule_does_not_block() {
        let rewrite = engine("||track.example^$removeparam=utm_source", false);
        let decision = check(
            &rewrite,
            "https://track.example/p?utm_source=x&id=1",
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(decision.should_block, 0);
        assert_eq!(ffi_string(&decision.rewritten_url), "https://track.example/p?id=1");
        unsafe { rust_content_blocker_free_decision(decision) };

        let blocked_rewrite = engine(
            "||track.example^$removeparam=utm_source\n||track.example^$xmlhttprequest",
            false,
        );
        let decision = check(
            &blocked_rewrite,
            "https://track.example/p?utm_source=x&id=1",
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(decision.should_block, 1);
        assert!(ffi_string(&decision.rewritten_url).is_empty());
        unsafe { rust_content_blocker_free_decision(decision) };

        let resource = || adblock::resources::Resource {
            name: "1x1.gif".to_string(),
            aliases: vec![],
            kind: adblock::resources::ResourceType::Mime(adblock::resources::MimeType::ImageGif),
            content: "cmVkaXJlY3QtYm9keQ==".to_string(),
            dependencies: vec![],
            permission: Default::default(),
        };
        let mut redirect_rule = engine("||ads.example^$script,redirect-rule=1x1.gif", false);
        redirect_rule.engine.use_resources([resource()]);
        let decision = check(
            &redirect_rule,
            "https://ads.example/ad.js",
            "https://site.example/",
            "script",
            "GET",
        );
        assert_eq!(decision.should_block, 0);
        assert_eq!(
            ffi_string(&decision.redirect),
            "data:image/gif;base64,cmVkaXJlY3QtYm9keQ=="
        );
        unsafe { rust_content_blocker_free_decision(decision) };

        let mut redirect = engine("||ads.example^$script,redirect=1x1.gif", false);
        redirect.engine.use_resources([resource()]);
        let decision = check(
            &redirect,
            "https://ads.example/ad.js",
            "https://site.example/",
            "script",
            "GET",
        );
        assert_eq!(decision.should_block, 1);
        assert_eq!(
            ffi_string(&decision.redirect),
            "data:image/gif;base64,cmVkaXJlY3QtYm9keQ=="
        );
        unsafe { rust_content_blocker_free_decision(decision) };
    }

    #[test]
    fn redirect_pack_resource_and_alias_are_available() {
        let pack = resource_pack(vec![redirect_resource(
            "pixel.png",
            vec!["tracking-pixel".to_string()],
            "aGVsbG8=",
        )]);
        let rules = b"||ads.example^$image,redirect=tracking-pixel";
        let engine_ptr = rust_content_blocker_create_with_resource_pack(bytes(rules), bytes(&pack));
        assert!(!engine_ptr.is_null());
        let engine = unsafe { &*engine_ptr };
        let decision = check(
            engine,
            "https://ads.example/pixel",
            "https://page.example/",
            "image",
            "GET",
        );
        assert_eq!(decision.should_block, 1);
        assert_eq!(ffi_string(&decision.redirect), "data:image/png;base64,aGVsbG8=");
        unsafe {
            rust_content_blocker_free_decision(decision);
            rust_content_blocker_free(engine_ptr);
        }
    }

    #[test]
    fn invalid_resource_packs_reject_without_replacing_previous_resources() {
        let good_pack = resource_pack(vec![redirect_resource(
            "pixel.png",
            vec!["tracking-pixel".to_string()],
            "aGVsbG8=",
        )]);
        let mut engine = engine_with_resource_pack("||ads.example^$image,redirect=tracking-pixel", &good_pack);

        let duplicate = resource_pack(vec![
            redirect_resource("pixel.png", vec!["collision".to_string()], "aGVsbG8="),
            redirect_resource("collision", vec![], "aGVsbG8="),
        ]);
        let invalid_base64 = resource_pack(vec![redirect_resource("pixel.png", vec![], "!!!!")]);
        let too_large = resource_pack(vec![redirect_resource("pixel.png", vec![], &"A".repeat(1_400_004))]);
        let oversized_total = resource_pack(
            (0..9)
                .map(|index| redirect_resource(&format!("pixel-{index}.png"), vec![], &"A".repeat(1_333_336)))
                .collect(),
        );
        let too_many = resource_pack(
            (0..=MAX_RESOURCES)
                .map(|index| redirect_resource(&format!("resource-{index}"), vec![], ""))
                .collect(),
        );
        let permissioned = resource_pack(vec![Resource {
            permission: adblock::resources::PermissionMask::from_bits(1),
            ..redirect_resource("pixel.png", vec![], "aGVsbG8=")
        }]);
        let function_resource = resource_pack(vec![Resource {
            kind: ResourceType::Mime(MimeType::FnJavascript),
            ..redirect_resource("functions.js", vec![], "Y29uc3QgZm9vID0gMSA=")
        }]);
        let template_resource = resource_pack(vec![Resource {
            kind: ResourceType::Template,
            ..redirect_resource("template.js", vec![], "dGVtcGxhdGU=")
        }]);

        for invalid_pack in [
            duplicate,
            invalid_base64,
            too_large,
            oversized_total,
            too_many,
            permissioned,
            function_resource,
            template_resource,
        ] {
            assert!(validated_resource_storage(&invalid_pack).is_none());
            assert!(!rust_content_blocker_replace_resource_pack(
                Some(&mut engine),
                bytes(&invalid_pack),
            ));
            let decision = check(
                &engine,
                "https://ads.example/pixel",
                "https://page.example/",
                "image",
                "GET",
            );
            assert_eq!(ffi_string(&decision.redirect), "data:image/png;base64,aGVsbG8=");
            unsafe { rust_content_blocker_free_decision(decision) };
        }
    }

    #[test]
    fn csp_accessor_is_owned_and_document_scoped_with_exceptions() {
        let engine = engine("||csp.example^$csp=script-src 'none'\n@@||safe.csp.example^$csp", false);
        let request = |url: &[u8], kind: &[u8]| {
            rust_content_blocker_get_csp_directives(
                Some(&engine),
                bytes(url),
                bytes(b"https://page.example/"),
                bytes(kind),
                bytes(b"GET"),
            )
        };
        let directives = request(b"https://csp.example/page", b"document");
        assert!(!ffi_string(&directives).is_empty());
        unsafe { rust_content_blocker_free_string(directives.data, directives.length) };

        let exception = request(b"https://safe.csp.example/page", b"document");
        assert!(ffi_string(&exception).is_empty());
        unsafe { rust_content_blocker_free_string(exception.data, exception.length) };

        let non_document = request(b"https://csp.example/script.js", b"script");
        assert!(ffi_string(&non_document).is_empty());
        unsafe { rust_content_blocker_free_string(non_document.data, non_document.length) };
    }

    #[test]
    fn invalid_inputs_return_empty_safe_results_and_debug_is_opt_in() {
        let plain_engine = engine("||ads.example^", false);
        let invalid_utf8 = bytes(&[0xff]);
        let invalid = check_request(
            Some(&plain_engine),
            invalid_utf8,
            bytes(b"https://site.example/"),
            bytes(b"script"),
            bytes(b"GET"),
        );
        assert_eq!(invalid.valid, 0);
        assert!(invalid.redirect.data.is_null());
        unsafe { rust_content_blocker_free_decision(invalid) };

        let missing = check_request(
            None,
            bytes(b"https://ads.example/"),
            bytes(b"https://site.example/"),
            bytes(b"script"),
            bytes(b"GET"),
        );
        assert_eq!(missing.valid, 0);
        unsafe { rust_content_blocker_free_decision(missing) };

        let debug_engine = engine("||ads.example^", true);
        let debug = check(
            &debug_engine,
            "https://ads.example/ad.js",
            "https://site.example/",
            "script",
            "GET",
        );
        assert_eq!(debug.should_block, 1);
        assert!(ffi_string(&debug.filter).contains("||ads.example^"));
        unsafe { rust_content_blocker_free_decision(debug) };
    }
}
