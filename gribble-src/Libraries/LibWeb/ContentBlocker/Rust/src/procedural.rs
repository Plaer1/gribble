/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

//! Hostname-specific procedural cosmetic filters (uBlock Origin `##` / `#?#` syntax).
//!
//! adblock-rust only parses procedural operators with its optional `css-validation` feature, which pulls in
//! additional third-party crates. This module parses the operator subset that Ladybird's in-page evaluator
//! implements and emits the same JSON shape as adblock-rust's `ProceduralOrActionFilter`, so both sources feed
//! one evaluator. Plain CSS selectors, `:remove()` and `:style()` on plain selectors stay with adblock-rust.

use serde_json::{Value, json};
use std::collections::{HashMap, HashSet};

const MAX_PROCEDURAL_ENTRIES: usize = 65536;
pub(crate) const MAX_PROCEDURAL_EXCEPTIONS: usize = 4096;
const MAX_PROCEDURAL_STORAGE_BYTES: usize = 4 * 1024 * 1024;
const MAX_SELECTOR_BYTES: usize = 4096;
const MAX_SCOPE_BYTES: usize = 4096;
const MAX_SCOPE_TERMS: usize = 64;
const MAX_RULE_LINE_BYTES: usize = MAX_SELECTOR_BYTES + MAX_SCOPE_BYTES + 8;
const MAX_NESTING: usize = 8;

#[derive(Default)]
struct HostnameScope {
    hostnames: Vec<String>,
    entities: Vec<String>,
    not_hostnames: Vec<String>,
    not_entities: Vec<String>,
}

impl HostnameScope {
    fn parse(text: &str) -> Option<Self> {
        let mut scope = Self::default();
        if text.trim().is_empty() {
            return Some(scope);
        }
        for item in text.split(',') {
            let item = item.trim().to_ascii_lowercase();
            let (negated, item) = match item.strip_prefix('~') {
                Some(rest) => (true, rest.to_string()),
                None => (false, item),
            };
            if item.is_empty()
                || !item
                    .bytes()
                    .all(|byte| byte.is_ascii_alphanumeric() || matches!(byte, b'.' | b'-' | b'_' | b'*'))
            {
                // Regex hostnames and other unusual forms are not supported.
                return None;
            }
            let (is_entity, name) = match item.strip_suffix(".*") {
                Some(entity) => (true, entity.to_string()),
                None => (false, item),
            };
            if name.contains('*') || name.is_empty() {
                return None;
            }
            match (negated, is_entity) {
                (false, false) => scope.hostnames.push(name),
                (false, true) => scope.entities.push(name),
                (true, false) => scope.not_hostnames.push(name),
                (true, true) => scope.not_entities.push(name),
            }
        }
        Some(scope)
    }

    fn is_generic(&self) -> bool {
        self.hostnames.is_empty() && self.entities.is_empty()
    }

    fn estimated_storage_bytes(&self) -> usize {
        let terms = self
            .hostnames
            .iter()
            .chain(&self.entities)
            .chain(&self.not_hostnames)
            .chain(&self.not_entities);
        std::mem::size_of::<Self>()
            + terms
                .map(|term| std::mem::size_of::<String>() + term.len())
                .sum::<usize>()
    }

    fn excludes(&self, host: &str, domain: &str) -> bool {
        self.not_hostnames.iter().any(|name| hostname_matches(host, name))
            || self.not_entities.iter().any(|name| entity_matches(host, domain, name))
    }

    fn includes(&self, host: &str, domain: &str) -> bool {
        if self.excludes(host, domain) {
            return false;
        }
        self.is_generic()
            || self.hostnames.iter().any(|name| hostname_matches(host, name))
            || self.entities.iter().any(|name| entity_matches(host, domain, name))
    }
}

fn hostname_matches(host: &str, name: &str) -> bool {
    host == name
        || (host.len() > name.len() && host.ends_with(name) && host.as_bytes()[host.len() - name.len() - 1] == b'.')
}

fn entity_anchor<'a>(host: &'a str, domain: &str) -> Option<&'a str> {
    let domain_start = host.len().checked_sub(domain.len())?;
    if host.get(domain_start..)? != domain {
        return None;
    }
    let first_domain_label_end = domain.find('.')?;
    host.get(..domain_start + first_domain_label_end)
}

// Entity matching follows the same PSL-derived entity anchor as adblock-rust:
// hostname prefix + first label of the registrable domain, then any
// dot-boundary parent of that anchor. This also honors private suffixes and
// wildcard exceptions because `domain` came from the shared resolver.
fn entity_matches(host: &str, domain: &str, entity: &str) -> bool {
    let Some(anchor) = entity_anchor(host, domain) else {
        return false;
    };
    anchor == entity
        || (anchor.len() > entity.len()
            && anchor.ends_with(entity)
            && anchor.as_bytes()[anchor.len() - entity.len() - 1] == b'.')
}

struct Rule {
    scope: HostnameScope,
    selector_text: String,
    filter: String,
}

#[derive(Default)]
pub struct ProceduralFilters {
    rules: Vec<Rule>,
    by_hostname: HashMap<String, Vec<usize>>,
    by_entity: HashMap<String, Vec<usize>>,
    exceptions: Vec<(HostnameScope, String)>,
    incomplete: bool,
    retained_bytes: usize,
}

impl ProceduralFilters {
    fn fail_closed() -> Self {
        Self {
            incomplete: true,
            ..Self::default()
        }
    }

    pub fn is_incomplete(&self) -> bool {
        self.incomplete
    }

    fn entry_count(&self) -> usize {
        self.rules.len() + self.exceptions.len()
    }

    fn can_retain_entry(&self, additional_bytes: usize, is_exception: bool) -> bool {
        self.entry_count() < MAX_PROCEDURAL_ENTRIES
            && (!is_exception || self.exceptions.len() < MAX_PROCEDURAL_EXCEPTIONS)
            && self
                .retained_bytes()
                .checked_add(additional_bytes)
                .is_some_and(|total| total <= MAX_PROCEDURAL_STORAGE_BYTES)
    }

    fn retained_bytes(&self) -> usize {
        self.retained_bytes
    }
}

/// Returns the index just past the parenthesized argument that starts at `open` (which must be `(`), honoring
/// backslash escapes and nested parentheses.
fn balanced_argument_end(text: &[u8], open: usize) -> Option<usize> {
    let mut depth = 0usize;
    let mut index = open;
    while index < text.len() {
        match text[index] {
            b'\\' => index += 1,
            b'(' => depth += 1,
            b')' => {
                depth -= 1;
                if depth == 0 {
                    return Some(index + 1);
                }
            }
            _ => {}
        }
        index += 1;
    }
    None
}

fn operator_type(name: &str) -> Option<&'static str> {
    Some(match name {
        "has-text" | "-abp-contains" | "contains" => "has-text",
        "upward" => "upward",
        "xpath" => "xpath",
        "matches-css" => "matches-css",
        "matches-css-before" => "matches-css-before",
        "matches-css-after" => "matches-css-after",
        "min-text-length" => "min-text-length",
        "matches-attr" => "matches-attr",
        "matches-path" => "matches-path",
        "matches-media" => "matches-media",
        "matches-prop" | "matches-property" => "matches-property",
        "watch-attr" => "watch-attr",
        "has" | "-abp-has" | "if" => "has",
        "not" | "if-not" => "not",
        _ => return None,
    })
}

fn action_type(name: &str) -> Option<&'static str> {
    Some(match name {
        "remove" => "remove",
        "style" => "style",
        "remove-attr" => "remove-attr",
        "remove-class" => "remove-class",
        _ => return None,
    })
}

struct ParsedSelector {
    operators: Vec<Value>,
    action: Option<Value>,
    is_procedural: bool,
}

/// Whether text contains any procedural operator at any nesting depth.
fn contains_procedural_operator(text: &str) -> bool {
    let bytes = text.as_bytes();
    let mut index = 0;
    while index < bytes.len() {
        if bytes[index] == b':' {
            let name_start = index + 1;
            let name_end = name_start
                + bytes[name_start..]
                    .iter()
                    .take_while(|byte| byte.is_ascii_alphanumeric() || **byte == b'-')
                    .count();
            if name_end < bytes.len() && bytes[name_end] == b'(' {
                let name = &text[name_start..name_end];
                if let Some(kind) = operator_type(name)
                    && kind != "has"
                    && kind != "not"
                {
                    return true;
                }
            }
            index = name_end.max(index + 1);
            continue;
        }
        index += 1;
    }
    false
}

fn parse_selector(text: &str, depth: usize) -> Option<ParsedSelector> {
    if depth > MAX_NESTING || text.trim().is_empty() {
        return None;
    }
    let bytes = text.as_bytes();
    let mut operators = Vec::new();
    let mut action = None;
    let mut is_procedural = false;
    // NB: Only ASCII delimiters are inspected, and UTF-8 continuation bytes are never ASCII, so collecting bytes
    //     and converting at each flush preserves non-ASCII text such as regional `:has-text()` arguments.
    let mut css: Vec<u8> = Vec::new();
    let mut bracket_depth = 0usize;
    let mut paren_depth = 0usize;
    let mut quote: Option<u8> = None;
    let mut index = 0;

    let flush_css = |css: &mut Vec<u8>, operators: &mut Vec<Value>| {
        let text = String::from_utf8_lossy(css).into_owned();
        if !text.trim().is_empty() {
            operators.push(json!({ "type": "css-selector", "arg": text }));
        }
        css.clear();
    };

    while index < bytes.len() {
        let byte = bytes[index];
        if action.is_some() {
            // Actions must be last.
            if !byte.is_ascii_whitespace() {
                return None;
            }
            index += 1;
            continue;
        }
        if let Some(q) = quote {
            css.push(byte);
            if byte == b'\\' && index + 1 < bytes.len() {
                css.push(bytes[index + 1]);
                index += 2;
                continue;
            }
            if byte == q {
                quote = None;
            }
            index += 1;
            continue;
        }
        match byte {
            b'"' | b'\'' => quote = Some(byte),
            b'[' => bracket_depth += 1,
            b']' => bracket_depth = bracket_depth.saturating_sub(1),
            b'(' => paren_depth += 1,
            b')' => paren_depth = paren_depth.saturating_sub(1),
            b':' if bracket_depth == 0 && paren_depth == 0 => {
                let name_start = index + 1;
                let name_end = name_start
                    + bytes[name_start..]
                        .iter()
                        .take_while(|byte| byte.is_ascii_alphanumeric() || **byte == b'-')
                        .count();
                if name_end < bytes.len() && bytes[name_end] == b'(' {
                    let name = &text[name_start..name_end];
                    let end = balanced_argument_end(bytes, name_end)?;
                    let argument = &text[name_end + 1..end - 1];
                    if let Some(kind) = action_type(name) {
                        flush_css(&mut css, &mut operators);
                        action = Some(match kind {
                            "remove" => {
                                if !argument.trim().is_empty() {
                                    return None;
                                }
                                json!({ "type": "remove" })
                            }
                            _ => json!({ "type": kind, "arg": argument.trim() }),
                        });
                        index = end;
                        continue;
                    }
                    if let Some(kind) = operator_type(name) {
                        let nested = matches!(kind, "has" | "not" | "upward");
                        if nested && !contains_procedural_operator(argument) {
                            if kind == "upward" {
                                flush_css(&mut css, &mut operators);
                                operators.push(json!({ "type": "upward", "arg": argument.trim() }));
                                is_procedural = true;
                                index = end;
                                continue;
                            }
                            // Native CSS :has()/:not() stay in the CSS part.
                            css.extend_from_slice(&bytes[index..end]);
                            index = end;
                            continue;
                        }
                        flush_css(&mut css, &mut operators);
                        let argument_value = if nested {
                            let parsed = parse_selector(argument, depth + 1)?;
                            if parsed.action.is_some() {
                                return None;
                            }
                            Value::Array(parsed.operators)
                        } else {
                            Value::String(argument.to_string())
                        };
                        operators.push(json!({ "type": kind, "arg": argument_value }));
                        is_procedural = true;
                        index = end;
                        continue;
                    }
                }
            }
            _ => {}
        }
        css.push(byte);
        index += 1;
    }
    if quote.is_some() || bracket_depth != 0 || paren_depth != 0 {
        return None;
    }
    flush_css(&mut css, &mut operators);
    if operators.is_empty() {
        return None;
    }
    Some(ParsedSelector {
        operators,
        action,
        is_procedural,
    })
}

fn find_separator(line: &str) -> Option<(usize, usize, bool)> {
    for (separator, exception) in [("#@?#", true), ("#@#", true), ("#?#", false), ("##", false)] {
        if let Some(position) = line.find(separator) {
            return Some((position, separator.len(), exception));
        }
    }
    None
}

impl ProceduralFilters {
    pub fn from_rules(rules: &str) -> Self {
        Self::from_rule_sources(std::iter::once(rules))
    }

    pub fn from_rule_sources<'a>(sources: impl IntoIterator<Item = &'a str>) -> Self {
        let mut filters = Self::default();
        for rules in sources {
            for line in rules.lines() {
                let line = line.trim();
                if line.is_empty() || line.starts_with('!') || line.starts_with('[') {
                    continue;
                }
                let Some((position, separator_length, exception)) = find_separator(line) else {
                    continue;
                };
                let selector = line[position + separator_length..].trim();
                let has_procedural_operator = contains_procedural_operator(selector);
                if has_procedural_operator && selector.len() > MAX_SELECTOR_BYTES {
                    return Self::fail_closed();
                }
                if selector.is_empty() || selector.starts_with("+js(") || selector.starts_with('^') {
                    continue;
                }
                let scope_text = &line[..position];
                if scope_text.len() > MAX_SCOPE_BYTES
                    || scope_text.split(',').count() > MAX_SCOPE_TERMS
                    || line.len() > MAX_RULE_LINE_BYTES
                {
                    if has_procedural_operator {
                        return Self::fail_closed();
                    }
                    continue;
                }
                let Some(scope) = HostnameScope::parse(scope_text) else {
                    continue;
                };
                if exception {
                    if has_procedural_operator {
                        let estimated_bytes = std::mem::size_of::<(HostnameScope, String)>()
                            .saturating_add(scope.estimated_storage_bytes())
                            .saturating_add(selector.len());
                        if !filters.can_retain_entry(estimated_bytes, true) {
                            return Self::fail_closed();
                        }
                        filters.retained_bytes = filters.retained_bytes.saturating_add(estimated_bytes);
                        filters.exceptions.push((scope, selector.to_string()));
                    }
                    continue;
                }
                // Generic procedural filters are too costly to evaluate on every page; uBO and Brave require a hostname.
                if scope.is_generic() {
                    continue;
                }
                let Some(parsed) = parse_selector(selector, 0) else {
                    continue;
                };
                if !parsed.is_procedural {
                    continue;
                }
                if filters.entry_count() >= MAX_PROCEDURAL_ENTRIES {
                    return Self::fail_closed();
                }
                let mut object = serde_json::Map::new();
                object.insert("selector".to_string(), Value::Array(parsed.operators));
                if let Some(action) = parsed.action {
                    object.insert("action".to_string(), action);
                }
                let filter = Value::Object(object).to_string();
                let selector_text = selector.to_string();
                let estimated_bytes = std::mem::size_of::<Rule>()
                    .saturating_add(scope.estimated_storage_bytes().saturating_mul(3))
                    .saturating_add(selector_text.len().saturating_mul(2))
                    .saturating_add(filter.len())
                    .saturating_add(scope.hostnames.len().saturating_mul(std::mem::size_of::<usize>()))
                    .saturating_add(scope.entities.len().saturating_mul(std::mem::size_of::<usize>()));
                if !filters.can_retain_entry(estimated_bytes, false) {
                    return Self::fail_closed();
                }
                filters.retained_bytes = filters.retained_bytes.saturating_add(estimated_bytes);
                let index = filters.rules.len();
                for hostname in &scope.hostnames {
                    filters.by_hostname.entry(hostname.clone()).or_default().push(index);
                }
                for entity in &scope.entities {
                    filters.by_entity.entry(entity.clone()).or_default().push(index);
                }
                filters.rules.push(Rule {
                    scope,
                    selector_text,
                    filter,
                });
            }
        }
        filters
    }

    /// JSON-encoded filters for a document host, after hostname negations and exceptions.
    pub fn filters_for_host(&self, host: &str, domain: &str) -> Vec<String> {
        if self.incomplete || self.rules.is_empty() || host.is_empty() {
            return Vec::new();
        }
        let host = host.to_ascii_lowercase();
        let domain = domain.to_ascii_lowercase();
        let mut candidates = HashSet::new();
        let labels: Vec<&str> = host.split('.').collect();
        for start in 0..labels.len() {
            let suffix = labels[start..].join(".");
            if let Some(indices) = self.by_hostname.get(&suffix) {
                candidates.extend(indices.iter().copied());
            }
        }
        if let Some(anchor) = entity_anchor(&host, &domain) {
            let mut start = 0;
            loop {
                if let Some(indices) = self.by_entity.get(&anchor[start..]) {
                    candidates.extend(indices.iter().copied());
                }
                let Some(dot) = anchor[start..].find('.') else {
                    break;
                };
                start += dot + 1;
            }
        }
        let excepted: HashSet<&str> = self
            .exceptions
            .iter()
            .filter(|(scope, _)| scope.includes(&host, &domain))
            .map(|(_, selector)| selector.as_str())
            .collect();
        let mut candidates: Vec<usize> = candidates.into_iter().collect();
        candidates.sort_unstable();
        candidates
            .into_iter()
            .map(|index| &self.rules[index])
            .filter(|rule| rule.scope.includes(&host, &domain) && !excepted.contains(rule.selector_text.as_str()))
            .map(|rule| rule.filter.clone())
            .collect()
    }
}

#[cfg(test)]
mod tests {
    use super::*;

    fn filters(rules: &str, host: &str) -> Vec<Value> {
        let url = format!("https://{host}/");
        let parsed = adblock::url_parser::parse_url(&url).unwrap();
        ProceduralFilters::from_rules(rules)
            .filters_for_host(parsed.hostname(), parsed.domain())
            .into_iter()
            .map(|filter| serde_json::from_str(&filter).unwrap())
            .collect()
    }

    #[test]
    fn parses_operators_actions_and_native_css() {
        let result = filters(
            "example.com##div.ad:has-text(/spon(so)red/i):upward(2):remove()\n\
             example.com##.card:has(> .x:has-text(Ad)) span\n\
             example.com##.native:has(.y)\n\
             example.com#?#.z:matches-css(position: fixed):style(display: none !important)\n\
             example.com##.q:min-text-length(10):xpath(..)",
            "www.example.com",
        );
        assert_eq!(result.len(), 4, "{result:?}");
        assert!(result.contains(&json!({
            "selector": [
                { "type": "css-selector", "arg": "div.ad" },
                { "type": "has-text", "arg": "/spon(so)red/i" },
                { "type": "upward", "arg": "2" },
            ],
            "action": { "type": "remove" },
        })));
        assert!(result.contains(&json!({
            "selector": [
                { "type": "css-selector", "arg": ".card" },
                { "type": "has", "arg": [
                    { "type": "css-selector", "arg": "> .x" },
                    { "type": "has-text", "arg": "Ad" },
                ] },
                { "type": "css-selector", "arg": " span" },
            ],
        })));
        assert!(result.contains(&json!({
            "selector": [
                { "type": "css-selector", "arg": ".z" },
                { "type": "matches-css", "arg": "position: fixed" },
            ],
            "action": { "type": "style", "arg": "display: none !important" },
        })));
    }

    #[test]
    fn hostname_scope_negation_entities_and_exceptions() {
        let rules = "example.com,~safe.example.com##.a:has-text(x)\n\
                     shop.*##.b:has-text(y)\n\
                     ##.generic:has-text(z)\n\
                     example.com##.c:has-text(w)\n\
                     sub.example.com#@#.c:has-text(w)";
        assert_eq!(filters(rules, "example.com").len(), 2);
        assert_eq!(filters(rules, "safe.example.com").len(), 1);
        assert_eq!(filters(rules, "sub.example.com").len(), 1);
        assert_eq!(filters(rules, "shop.co.uk").len(), 1);
        assert_eq!(filters(rules, "www.shop.de").len(), 1);
        assert!(filters(rules, "notshop.de").is_empty());
        assert!(filters(rules, "other.org").is_empty());
    }

    #[test]
    fn rejects_malformed_and_misplaced_actions() {
        let rules = "example.com##.a:has-text(unbalanced\n\
                     example.com##.a:remove():has-text(x)\n\
                     example.com##.a:remove(x):has-text(x)\n\
                     /regex/##.a:has-text(x)\n\
                     example.com##+js(set, a, b)\n\
                     example.com##.plain:remove()";
        assert!(filters(rules, "example.com").is_empty());
    }

    #[test]
    fn exception_only_entries_are_bounded_all_or_nothing() {
        let exception = "example.com#@?#.x:has-text(y)\n";
        let at_limit = exception.repeat(MAX_PROCEDURAL_EXCEPTIONS);
        let admitted = ProceduralFilters::from_rules(&at_limit);
        assert!(!admitted.is_incomplete());
        assert_eq!(admitted.exceptions.len(), MAX_PROCEDURAL_EXCEPTIONS);

        let over_limit = format!("{at_limit}{exception}");
        let rejected = ProceduralFilters::from_rules(&over_limit);
        assert!(rejected.is_incomplete());
        assert!(rejected.rules.is_empty());
        assert!(rejected.exceptions.is_empty());
        assert!(rejected.filters_for_host("example.com", "example.com").is_empty());

        let first_half = exception.repeat(MAX_PROCEDURAL_EXCEPTIONS / 2);
        let second_half = exception.repeat(MAX_PROCEDURAL_EXCEPTIONS / 2 + 1);
        let split_over_limit = ProceduralFilters::from_rule_sources([first_half.as_str(), second_half.as_str()]);
        assert!(split_over_limit.is_incomplete());
        assert!(split_over_limit.exceptions.is_empty());
        assert!(
            split_over_limit
                .filters_for_host("example.com", "example.com")
                .is_empty()
        );
    }

    #[test]
    fn mixed_action_exception_storage_overflow_discards_the_whole_snapshot() {
        let action = "example.com#?#.x:has-text(y)\n";
        let exception = "example.com#@?#.x:has-text(y)\n";
        let action_storage = ProceduralFilters::from_rules(action).retained_bytes;
        let exception_storage = ProceduralFilters::from_rules(exception).retained_bytes;
        let action_count =
            (MAX_PROCEDURAL_STORAGE_BYTES - exception_storage * MAX_PROCEDURAL_EXCEPTIONS) / action_storage;
        assert!(action_count > 0);
        let input = format!(
            "{}{}",
            action.repeat(action_count),
            exception.repeat(MAX_PROCEDURAL_EXCEPTIONS + 1)
        );
        let filters = ProceduralFilters::from_rules(&input);
        assert!(filters.is_incomplete());
        assert!(filters.rules.is_empty());
        assert!(filters.exceptions.is_empty());
    }

    #[test]
    fn oversized_procedural_action_or_exception_fails_closed_and_discards_retained_entries() {
        let oversized_selector = format!(".x:has-text({})", "x".repeat(MAX_SELECTOR_BYTES));
        assert!(oversized_selector.len() > MAX_SELECTOR_BYTES);

        for (prefix, exception) in [("example.com##", false), ("example.com#@?#", true)] {
            let filters = ProceduralFilters::from_rules(&format!("{prefix}{oversized_selector}"));
            assert!(filters.is_incomplete(), "exception={exception}");
            assert!(filters.rules.is_empty(), "exception={exception}");
            assert!(filters.exceptions.is_empty(), "exception={exception}");
        }

        let mixed = format!("example.com#?#.retained:has-text(y)\nexample.com#@?#{oversized_selector}");
        let filters = ProceduralFilters::from_rules(&mixed);
        assert!(filters.is_incomplete());
        assert!(filters.rules.is_empty());
        assert!(filters.exceptions.is_empty());
    }

    #[test]
    fn oversized_procedural_scope_fails_closed_before_scope_copying() {
        let scope = (0..=MAX_SCOPE_TERMS)
            .map(|index| format!("host{index}.example"))
            .collect::<Vec<_>>()
            .join(",");
        let input = format!("{scope}#@?#.x:has-text(y)");
        let filters = ProceduralFilters::from_rules(&input);
        assert!(filters.is_incomplete());
        assert!(filters.rules.is_empty());
        assert!(filters.exceptions.is_empty());
    }
}
