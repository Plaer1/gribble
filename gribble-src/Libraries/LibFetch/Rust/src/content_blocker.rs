/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#[path = "procedural.rs"]
mod procedural;

use std::ffi::c_void;
use crate::rust_panic::abort_on_panic;
use adblock::lists::{ParseOptions, ParsedLine, parse_filter};
use adblock::request::RequestError;
use adblock::resources::{InMemoryResourceStorage, MimeType, Resource, ResourceType};
use std::collections::HashMap;
use std::collections::HashSet;
use std::sync::OnceLock;

const MAX_RESOURCE_PACK_BYTES: usize = 16 * 1024 * 1024;
const MAX_RESOURCES: usize = 2048;
const MAX_RESOURCE_BYTES: usize = 1024 * 1024;
const MAX_TOTAL_RESOURCE_BYTES: usize = 8 * 1024 * 1024;
const MAX_RESOURCE_NAME_BYTES: usize = 255;
const MAX_RESOURCE_ALIASES: usize = 64;
const MAX_CSP_POLICY_COUNT: usize = 64;
const MAX_CSP_POLICY_BYTES: usize = 64 * 1024;
const MAX_CSP_POLICY_TRANSPORT_BYTES: usize = 128 * 1024;
const FAIL_CLOSED_CSP_POLICY: &str = "default-src 'none'";
const POLICY_SOURCE_BUNDLE_MAGIC: &[u8; 4] = b"LBPS";
const POLICY_SOURCE_BUNDLE_VERSION: u16 = 1;
const POLICY_SOURCE_BUNDLE_HEADER_BYTES: usize = 16;
const POLICY_SOURCE_RECORD_HEADER_BYTES: usize = 44;
const MAX_POLICY_SOURCE_COUNT: usize = 65_536;
// Match the existing browser-side combined-rule-text ceiling. Bundle metadata is not included
// here, so adding source boundaries does not reduce the amount of rule text previously accepted.
const MAX_POLICY_SOURCE_RULE_BYTES: usize = 256 * 1024 * 1024;
const SCRIPTLET_RESOURCE_MANIFEST: &str = include_str!("../scriptlet-resource-manifest.json");

static REVIEWED_SCRIPTLET_RESOURCES: OnceLock<Option<HashMap<String, serde_json::Value>>> = OnceLock::new();

// Production installs the host URL library's Public Suffix List implementation before creating
// an engine. Rust-only tests leave the callback unset and use adblock's embedded test fallback.
struct NativeDomainResolver {
    callback: unsafe extern "C" fn(*const u8, usize, *mut usize, *mut usize) -> bool,
}

impl adblock::url_parser::ResolvesDomain for NativeDomainResolver {
    fn get_host_domain(&self, host: &str) -> (usize, usize) {
        let mut start = 0;
        let mut end = host.len();
        let valid = unsafe { (self.callback)(host.as_ptr(), host.len(), &mut start, &mut end) };
        if !valid || start > end || end > host.len() || !host.is_char_boundary(start) || !host.is_char_boundary(end) {
            return (0, host.len());
        }
        (start, end)
    }
}

#[unsafe(no_mangle)]
pub extern "C" fn rust_content_blocker_set_native_domain_resolver(
    callback: unsafe extern "C" fn(*const u8, usize, *mut usize, *mut usize) -> bool,
) -> bool {
    static RESOLVER_INITIALIZED: OnceLock<bool> = OnceLock::new();
    *RESOLVER_INITIALIZED.get_or_init(|| {
        adblock::url_parser::set_domain_resolver(Box::new(NativeDomainResolver { callback })).is_ok()
    })
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
#[repr(u8)]
enum PolicySourceKind {
    CatalogList = 0,
    ExplicitFile = 1,
    LocalImport = 2,
    CustomRules = 3,
}

impl TryFrom<u8> for PolicySourceKind {
    type Error = PolicySourceBundleError;

    fn try_from(value: u8) -> Result<Self, Self::Error> {
        match value {
            0 => Ok(Self::CatalogList),
            1 => Ok(Self::ExplicitFile),
            2 => Ok(Self::LocalImport),
            3 => Ok(Self::CustomRules),
            _ => Err(PolicySourceBundleError::InvalidKind),
        }
    }
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
#[repr(u8)]
enum PolicyTrustTier {
    Ordinary = 0,
    Trusted = 1,
}

impl TryFrom<u8> for PolicyTrustTier {
    type Error = PolicySourceBundleError;

    fn try_from(value: u8) -> Result<Self, Self::Error> {
        match value {
            0 => Ok(Self::Ordinary),
            1 => Ok(Self::Trusted),
            _ => Err(PolicySourceBundleError::InvalidTrustTier),
        }
    }
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
struct PolicySource<'a> {
    id: [u8; 32],
    kind: PolicySourceKind,
    trust_tier: PolicyTrustTier,
    rules: &'a str,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
struct PolicySourceProvenance {
    source_index: usize,
    id: [u8; 32],
    kind: PolicySourceKind,
    trust_tier: PolicyTrustTier,
}

#[derive(Clone, Copy, Debug, Eq, PartialEq)]
enum PolicySourceBundleError {
    Truncated,
    BadMagic,
    UnsupportedVersion,
    InvalidHeader,
    InvalidKind,
    InvalidTrustTier,
    InvalidSourceId,
    DuplicateSourceId,
    TooManySources,
    RuleBytesTooLarge,
    InvalidUtf8,
    TrailingBytes,
    AllocationFailed,
}

#[allow(dead_code)] // Wired to the browser policy snapshot IPC in the follow-up slice.
fn decode_policy_source_bundle(input: &[u8]) -> Result<Vec<PolicySource<'_>>, PolicySourceBundleError> {
    if input.is_empty() {
        return Ok(Vec::new());
    }
    if input.len() < POLICY_SOURCE_BUNDLE_HEADER_BYTES {
        return Err(PolicySourceBundleError::Truncated);
    }
    if &input[..4] != POLICY_SOURCE_BUNDLE_MAGIC {
        return Err(PolicySourceBundleError::BadMagic);
    }

    let version = u16::from_be_bytes([input[4], input[5]]);
    if version != POLICY_SOURCE_BUNDLE_VERSION {
        return Err(PolicySourceBundleError::UnsupportedVersion);
    }
    if input[6] != 0 || input[7] != 0 {
        return Err(PolicySourceBundleError::InvalidHeader);
    }
    let source_count = u64::from_be_bytes(
        input[8..16]
            .try_into()
            .map_err(|_| PolicySourceBundleError::Truncated)?,
    );
    let source_count = usize::try_from(source_count).map_err(|_| PolicySourceBundleError::InvalidHeader)?;
    if source_count == 0 {
        return Err(PolicySourceBundleError::InvalidHeader);
    }
    if source_count > MAX_POLICY_SOURCE_COUNT {
        return Err(PolicySourceBundleError::TooManySources);
    }
    let remaining = input.len() - POLICY_SOURCE_BUNDLE_HEADER_BYTES;
    if source_count > remaining / POLICY_SOURCE_RECORD_HEADER_BYTES {
        return Err(PolicySourceBundleError::Truncated);
    }

    let mut cursor = POLICY_SOURCE_BUNDLE_HEADER_BYTES;
    let mut total_rule_bytes = 0usize;
    let mut sources = Vec::new();
    let mut source_ids = HashSet::new();

    for _ in 0..source_count {
        let header_end = cursor
            .checked_add(POLICY_SOURCE_RECORD_HEADER_BYTES)
            .ok_or(PolicySourceBundleError::Truncated)?;
        if header_end > input.len() {
            return Err(PolicySourceBundleError::Truncated);
        }

        let id: [u8; 32] = input[cursor..cursor + 32]
            .try_into()
            .map_err(|_| PolicySourceBundleError::Truncated)?;
        if id.iter().all(|byte| *byte == 0) {
            return Err(PolicySourceBundleError::InvalidSourceId);
        }
        source_ids
            .try_reserve(1)
            .map_err(|_| PolicySourceBundleError::AllocationFailed)?;
        if !source_ids.insert(id) {
            return Err(PolicySourceBundleError::DuplicateSourceId);
        }

        let kind = PolicySourceKind::try_from(input[cursor + 32])?;
        let trust_tier = PolicyTrustTier::try_from(input[cursor + 33])?;
        if input[cursor + 34] != 0 || input[cursor + 35] != 0 {
            return Err(PolicySourceBundleError::InvalidHeader);
        }
        let rule_length = u64::from_be_bytes(
            input[cursor + 36..cursor + 44]
                .try_into()
                .map_err(|_| PolicySourceBundleError::Truncated)?,
        );
        let rule_length = usize::try_from(rule_length).map_err(|_| PolicySourceBundleError::RuleBytesTooLarge)?;
        total_rule_bytes = total_rule_bytes
            .checked_add(rule_length)
            .ok_or(PolicySourceBundleError::RuleBytesTooLarge)?;
        if total_rule_bytes > MAX_POLICY_SOURCE_RULE_BYTES {
            return Err(PolicySourceBundleError::RuleBytesTooLarge);
        }

        cursor = header_end;
        let rules_end = cursor
            .checked_add(rule_length)
            .ok_or(PolicySourceBundleError::Truncated)?;
        let rules = input.get(cursor..rules_end).ok_or(PolicySourceBundleError::Truncated)?;
        let rules = std::str::from_utf8(rules).map_err(|_| PolicySourceBundleError::InvalidUtf8)?;
        sources
            .try_reserve(1)
            .map_err(|_| PolicySourceBundleError::AllocationFailed)?;
        sources.push(PolicySource {
            id,
            kind,
            trust_tier,
            rules,
        });
        cursor = rules_end;
    }

    if cursor != input.len() {
        return Err(PolicySourceBundleError::TrailingBytes);
    }
    Ok(sources)
}

/// Whether the rule adds a policy to a page that has the page's violations reported somewhere. Filter lists can restrict
/// what a page does, but can't have reports about it sent.
fn adds_policy_with_reports(line: &str) -> bool {
    // OPTIMIZATION: Few rules add a policy, and parsing every rule twice is expensive.
    if !line.contains("csp") {
        return false;
    }
    let Ok(ParsedLine::Network(filter)) = parse_filter(line, false, ParseOptions::default()) else {
        return false;
    };
    filter.is_csp()
        && filter.modifier_option.is_some_and(|policies| {
            policies
                .split([',', ';'])
                .filter_map(|directive| directive.split_ascii_whitespace().next())
                .any(|name| name.eq_ignore_ascii_case("report-uri") || name.eq_ignore_ascii_case("report-to"))
        })
}

fn allowed_filter_list(rules: &str) -> String {
    let mut allowed = String::with_capacity(rules.len());
    for line in rules.lines().filter(|line| !adds_policy_with_reports(line)) {
        allowed.push_str(line);
        allowed.push('\n');
    }
    allowed
}

fn filter_set_from_policy_sources(
    sources: Vec<PolicySource<'_>>,
    debug: bool,
) -> Result<(adblock::lists::FilterSet, Vec<PolicySourceProvenance>), PolicySourceBundleError> {
    let mut filter_set = adblock::lists::FilterSet::new(debug);
    let mut provenance = Vec::new();
    for source in sources {
        // Trust is retained as provenance only in this first bundle stage. No source currently
        // receives privileged parsing permissions; enabling them requires a separately reviewed gate.
        let source_index = filter_set
            .add_filter_list(allowed_filter_list(source.rules), adblock::lists::ParseOptions::default())
            .source_index;
        provenance
            .try_reserve(1)
            .map_err(|_| PolicySourceBundleError::AllocationFailed)?;
        provenance.push(PolicySourceProvenance {
            source_index,
            id: source.id,
            kind: source.kind,
            trust_tier: source.trust_tier,
        });
    }
    Ok((filter_set, provenance))
}

fn reviewed_scriptlet_resources() -> Option<&'static HashMap<String, serde_json::Value>> {
    REVIEWED_SCRIPTLET_RESOURCES
        .get_or_init(|| {
            let manifest: serde_json::Value = serde_json::from_str(SCRIPTLET_RESOURCE_MANIFEST).ok()?;
            let object = manifest.as_object()?;
            if object.len() != 2 || object.get("version")?.as_u64()? != 1 {
                return None;
            }
            let resources = object.get("resources")?.as_array()?;
            let mut by_name = HashMap::new();
            for entry in resources {
                let name = entry.get("name")?.as_str()?.to_string();
                if by_name.insert(name, entry.clone()).is_some() {
                    return None;
                }
            }
            Some(by_name)
        })
        .as_ref()
}

fn sha256_hex(bytes: &[u8]) -> String {
    const K: [u32; 64] = [
        0x428a2f98, 0x71374491, 0xb5c0fbcf, 0xe9b5dba5, 0x3956c25b, 0x59f111f1, 0x923f82a4, 0xab1c5ed5, 0xd807aa98,
        0x12835b01, 0x243185be, 0x550c7dc3, 0x72be5d74, 0x80deb1fe, 0x9bdc06a7, 0xc19bf174, 0xe49b69c1, 0xefbe4786,
        0x0fc19dc6, 0x240ca1cc, 0x2de92c6f, 0x4a7484aa, 0x5cb0a9dc, 0x76f988da, 0x983e5152, 0xa831c66d, 0xb00327c8,
        0xbf597fc7, 0xc6e00bf3, 0xd5a79147, 0x06ca6351, 0x14292967, 0x27b70a85, 0x2e1b2138, 0x4d2c6dfc, 0x53380d13,
        0x650a7354, 0x766a0abb, 0x81c2c92e, 0x92722c85, 0xa2bfe8a1, 0xa81a664b, 0xc24b8b70, 0xc76c51a3, 0xd192e819,
        0xd6990624, 0xf40e3585, 0x106aa070, 0x19a4c116, 0x1e376c08, 0x2748774c, 0x34b0bcb5, 0x391c0cb3, 0x4ed8aa4a,
        0x5b9cca4f, 0x682e6ff3, 0x748f82ee, 0x78a5636f, 0x84c87814, 0x8cc70208, 0x90befffa, 0xa4506ceb, 0xbef9a3f7,
        0xc67178f2,
    ];
    let mut message = bytes.to_vec();
    let bit_length = (bytes.len() as u64).wrapping_mul(8);
    message.push(0x80);
    while message.len() % 64 != 56 {
        message.push(0);
    }
    message.extend_from_slice(&bit_length.to_be_bytes());

    let mut state = [
        0x6a09e667u32,
        0xbb67ae85,
        0x3c6ef372,
        0xa54ff53a,
        0x510e527f,
        0x9b05688c,
        0x1f83d9ab,
        0x5be0cd19,
    ];
    for chunk in message.chunks_exact(64) {
        let mut words = [0u32; 64];
        for (index, word) in words[..16].iter_mut().enumerate() {
            *word = u32::from_be_bytes(chunk[index * 4..index * 4 + 4].try_into().unwrap());
        }
        for index in 16..64 {
            let s0 = words[index - 15].rotate_right(7) ^ words[index - 15].rotate_right(18) ^ (words[index - 15] >> 3);
            let s1 = words[index - 2].rotate_right(17) ^ words[index - 2].rotate_right(19) ^ (words[index - 2] >> 10);
            words[index] = words[index - 16]
                .wrapping_add(s0)
                .wrapping_add(words[index - 7])
                .wrapping_add(s1);
        }
        let [mut a, mut b, mut c, mut d, mut e, mut f, mut g, mut h] = state;
        for index in 0..64 {
            let s1 = e.rotate_right(6) ^ e.rotate_right(11) ^ e.rotate_right(25);
            let choose = (e & f) ^ (!e & g);
            let temp1 = h
                .wrapping_add(s1)
                .wrapping_add(choose)
                .wrapping_add(K[index])
                .wrapping_add(words[index]);
            let s0 = a.rotate_right(2) ^ a.rotate_right(13) ^ a.rotate_right(22);
            let majority = (a & b) ^ (a & c) ^ (b & c);
            let temp2 = s0.wrapping_add(majority);
            h = g;
            g = f;
            f = e;
            e = d.wrapping_add(temp1);
            d = c;
            c = b;
            b = a;
            a = temp1.wrapping_add(temp2);
        }
        for (slot, value) in state.iter_mut().zip([a, b, c, d, e, f, g, h]) {
            *slot = slot.wrapping_add(value);
        }
    }
    let mut output = String::with_capacity(64);
    for word in state {
        use std::fmt::Write;
        let _ = write!(output, "{word:08x}");
    }
    output
}

fn resource_mime(resource: &Resource) -> Option<&'static str> {
    match &resource.kind {
        ResourceType::Mime(MimeType::ApplicationJavascript) => Some("application/javascript"),
        ResourceType::Mime(MimeType::FnJavascript) => Some("fn/javascript"),
        _ => None,
    }
}

fn matches_reviewed_scriptlet(resource: &Resource, decoded_body: &[u8]) -> bool {
    let Some(manifest) = reviewed_scriptlet_resources() else {
        return false;
    };
    let Some(entry) = manifest.get(&resource.name).and_then(serde_json::Value::as_object) else {
        return false;
    };
    let Some(mime) = resource_mime(resource) else {
        return false;
    };
    let strings_match = |field: &str, actual: &[String]| {
        entry
            .get(field)
            .and_then(serde_json::Value::as_array)
            .is_some_and(|expected| {
                expected.len() == actual.len()
                    && expected
                        .iter()
                        .zip(actual)
                        .all(|(value, string)| value.as_str() == Some(string))
            })
    };
    entry.get("mime").and_then(serde_json::Value::as_str) == Some(mime)
        && entry.get("sha256").and_then(serde_json::Value::as_str) == Some(sha256_hex(decoded_body).as_str())
        && strings_match("aliases", &resource.aliases)
        && strings_match("dependencies", &resource.dependencies)
        && entry.get("permission").and_then(serde_json::Value::as_u64) == Some(u64::from(resource.permission.to_bits()))
}

#[repr(C)]
#[derive(Default)]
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
    /// True when any ordinary static blocking filter matched, even if debug
    /// attribution strings are disabled or an exception cancels it.
    pub matched_filter: u8,
    /// True when an exception matched the ordinary request.
    pub matched_exception: u8,
    /// True when the engine produced a redirect resource action.
    pub has_redirect: u8,
    /// True when the engine produced a rewritten URL (suppressed if blocked).
    pub has_rewrite: u8,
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
            matched_filter: 0,
            matched_exception: 0,
            has_redirect: 0,
            has_rewrite: 0,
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
    procedural_filters: procedural::ProceduralFilters,
    // Retained with the accepted engine snapshot for source identity/trust accounting. The
    // production read path is not wired yet; tests inspect the mapping directly.
    #[cfg_attr(not(test), expect(dead_code, reason = "retained provenance for the accepted policy snapshot; production consumer is a later slice"))]
    source_provenance: Vec<PolicySourceProvenance>,
    debug: bool,
}

// A staged engine is built on a worker and may be queried or dropped on
// another thread after C++ transfers its unique ownership.
const _: fn() = || {
    fn assert_transferable<T: Send + Sync + 'static>() {}
    assert_transferable::<ContentBlockerEngine>();
};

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

fn decode_standard_base64(encoded: &str) -> Option<Vec<u8>> {
    standard_base64_decoded_length(encoded)?;
    let mut output = Vec::with_capacity(encoded.len() / 4 * 3);
    for chunk in encoded.as_bytes().chunks(4) {
        let mut accumulator = 0u32;
        let mut valid = 0;
        for byte in chunk {
            accumulator <<= 6;
            if *byte != b'=' {
                accumulator |= u32::from(base64_value(*byte)?);
                valid += 1;
            }
        }
        let bytes = accumulator.to_be_bytes();
        output.extend_from_slice(&bytes[1..valid]);
    }
    Some(output)
}

/// A cheap shape check only: it recognizes a function-declaration prefix and a final closing brace.
/// It is not a JavaScript parser and does not prove that the body contains no extra top-level statements.
/// Executable source is admitted by its exact reviewed SHA-256 manifest entry, not by this shape check.
fn has_function_declaration_shape(encoded: &str) -> bool {
    let Some(decoded) = decode_standard_base64(encoded) else {
        return false;
    };
    let Ok(source) = std::str::from_utf8(&decoded) else {
        return false;
    };
    let Some(rest) = source.strip_prefix("function ") else {
        return false;
    };
    let name_length = rest
        .bytes()
        .take_while(|byte| byte.is_ascii_alphanumeric() || matches!(byte, b'_' | b'$'))
        .count();
    name_length > 0 && rest[name_length..].starts_with('(') && source.trim_end().ends_with('}')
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
    let mut function_resource_names = HashSet::new();
    let mut dependencies_to_resolve = Vec::<Vec<String>>::new();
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
            || resource.permission.to_bits() != 0
        {
            return None;
        }
        // The manifest binds executable source bytes and their resource identity to reviewed, packaged data.
        // Hash agreement establishes integrity only; it does not make page-world scriptlets isolated or benign.
        // Empty application/javascript payloads remain usable as inert redirect resources unless they reuse a
        // manifest name, in which case they must match the complete executable manifest entry.
        let is_manifest_name =
            reviewed_scriptlet_resources().is_some_and(|manifest| manifest.contains_key(&resource.name));
        let is_scriptlet = is_manifest_name
            || matches!(&resource.kind, ResourceType::Mime(MimeType::FnJavascript))
            || matches!(&resource.kind, ResourceType::Mime(MimeType::ApplicationJavascript))
                && !resource.content.is_empty();
        if is_scriptlet {
            let Some(decoded) = decode_standard_base64(&resource.content) else {
                return None;
            };
            if !matches_reviewed_scriptlet(&resource, &decoded)
                || resource.dependencies.len() > MAX_RESOURCE_ALIASES
                || resource
                    .dependencies
                    .iter()
                    .any(|dependency| !is_safe_resource_name(dependency))
                || !has_function_declaration_shape(&resource.content)
            {
                return None;
            }
            if matches!(&resource.kind, ResourceType::Mime(MimeType::FnJavascript)) {
                function_resource_names.insert(resource.name.clone());
            }
            dependencies_to_resolve.push(resource.dependencies.clone());
        } else {
            if !resource.dependencies.is_empty() || !resource.kind.supports_redirect() {
                return None;
            }
            if let ResourceType::Mime(mime_type) = &resource.kind {
                if matches!(mime_type, MimeType::Unknown) {
                    return None;
                }
            } else {
                // Template resources are older-style scriptlets with textual argument substitution; they are not accepted.
                return None;
            }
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
    if dependencies_to_resolve
        .iter()
        .flatten()
        .any(|dependency| !function_resource_names.contains(dependency))
    {
        return None;
    }
    // A Gribble resource pack supplements the built-ins. Its aliases take
    // precedence (notably the reviewed "empty" script used by $empty).
    for resource in redirect_resources() {
        match storage.add_resource(resource) {
            Ok(()) | Err(adblock::resources::AddResourceError::NameAlreadyAdded) => {}
            Err(_) => return None,
        }
    }
    Some(storage)
}

fn string_to_ffi(string: String) -> ContentBlockerString {
    bytes_to_ffi(string.into_bytes())
}

fn bytes_to_ffi(bytes: Vec<u8>) -> ContentBlockerString {
    if bytes.is_empty() {
        return ContentBlockerString {
            data: std::ptr::null_mut(),
            length: 0,
        };
    }

    let bytes = Box::leak(bytes.into_boxed_slice());
    let data = bytes.as_mut_ptr();
    let length = bytes.len();

    ContentBlockerString { data, length }
}

fn bounded_csp_policies(policies: Vec<String>) -> Vec<String> {
    let mut total_bytes = 0usize;
    if policies.len() > MAX_CSP_POLICY_COUNT {
        return vec![FAIL_CLOSED_CSP_POLICY.to_string()];
    }
    for policy in &policies {
        if policy.is_empty() || policy.bytes().any(|byte| matches!(byte, b'\0' | b'\r' | b'\n')) {
            return vec![FAIL_CLOSED_CSP_POLICY.to_string()];
        }
        let Some(next_total) = total_bytes.checked_add(policy.len()) else {
            return vec![FAIL_CLOSED_CSP_POLICY.to_string()];
        };
        if next_total > MAX_CSP_POLICY_BYTES {
            return vec![FAIL_CLOSED_CSP_POLICY.to_string()];
        }
        total_bytes = next_total;
    }
    policies
}

struct BoundedCspJsonWriter {
    bytes: Vec<u8>,
}

impl std::io::Write for BoundedCspJsonWriter {
    fn write(&mut self, input: &[u8]) -> std::io::Result<usize> {
        let Some(new_length) = self.bytes.len().checked_add(input.len()) else {
            return Err(std::io::Error::new(
                std::io::ErrorKind::WriteZero,
                "CSP transport length overflow",
            ));
        };
        if new_length > MAX_CSP_POLICY_TRANSPORT_BYTES {
            return Err(std::io::Error::new(
                std::io::ErrorKind::WriteZero,
                "CSP transport limit exceeded",
            ));
        }
        self.bytes.extend_from_slice(input);
        Ok(input.len())
    }

    fn flush(&mut self) -> std::io::Result<()> {
        Ok(())
    }
}

fn csp_policies_to_ffi(policies: Vec<String>) -> ContentBlockerString {
    let policies = bounded_csp_policies(policies);
    let mut writer = BoundedCspJsonWriter {
        bytes: Vec::with_capacity(MAX_CSP_POLICY_TRANSPORT_BYTES.min(4096)),
    };
    if serde_json::to_writer(&mut writer, &policies).is_err() {
        return string_to_ffi(format!("[\"{FAIL_CLOSED_CSP_POLICY}\"]"));
    }
    let serialized = match String::from_utf8(writer.bytes) {
        Ok(serialized) => serialized,
        Err(_) => return string_to_ffi(format!("[\"{FAIL_CLOSED_CSP_POLICY}\"]")),
    };
    string_to_ffi(serialized)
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
        Self::from_rule_sources(std::iter::once(rules))
    }

    fn from_rule_sources<'a>(sources: impl IntoIterator<Item = &'a str>) -> Self {
        let mut selector_list_rules = Self::default();

        for rules in sources {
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

/// Whether `text` leaves no string or bracket open, and has no braces, at-keywords, comments or unquoted URLs outside its
/// strings. So, in a style sheet, it can't end the rule that it's part of, or change what the rules after it mean.
fn is_self_contained(text: &str) -> bool {
    let mut open_brackets = Vec::new();
    let mut quote = None;
    // NB: What follows "url(" isn't tokenized as usual: A quote in it needn't start a string.
    let mut name = String::new();
    let mut name_has_escape = false;
    let mut characters = text.chars().peekable();
    while let Some(character) = characters.next() {
        if character == '\\' {
            if characters.next().is_none() {
                return false;
            }
            name_has_escape = true;
            continue;
        }
        if matches!(character, '\n' | '\r' | '\u{c}') {
            return false;
        }
        if quote.is_some() {
            if quote == Some(character) {
                quote = None;
            }
            continue;
        }
        if character.is_ascii_alphanumeric() || matches!(character, '-' | '_') || !character.is_ascii() {
            name.push(character);
            continue;
        }
        if name_has_escape && matches!(character, ' ' | '\t') {
            // NB: A space can be the end of an escape, rather than of the name.
            continue;
        }
        match character {
            '"' | '\'' => quote = Some(character),
            '(' if name_has_escape || name.eq_ignore_ascii_case("url") => return false,
            '(' => open_brackets.push(')'),
            '[' => open_brackets.push(']'),
            ')' | ']' if open_brackets.pop() != Some(character) => return false,
            '{' | '}' | '@' => return false,
            '/' if characters.peek() == Some(&'*') => return false,
            '<' if characters.peek() == Some(&'!') => return false,
            _ => {}
        }
        name.clear();
        name_has_escape = false;
    }
    quote.is_none() && open_brackets.is_empty()
}

/// Whether a style sheet can have a rule with this selector and style from a filter list. Filter lists can restyle an
/// element, but can't make the page load anything.
fn is_cosmetic_rule_allowed(selector: &str, style: &str) -> bool {
    const LOADING_FUNCTIONS: [&str; 4] = ["url(", "src(", "image(", "image-set("];
    // NB: Escapes could spell the name of any function.
    if style.contains('\\') || !is_self_contained(selector) || !is_self_contained(style) {
        return false;
    }
    // The page's own style can use a custom property in a function that loads what a string names.
    // A value can have semicolons of its own, so a string anywhere in the style counts.
    let sets_custom_property = style.split(';').any(|part| part.trim_start().starts_with("--"));
    if sets_custom_property && style.contains(['"', '\'']) {
        return false;
    }
    let style = style.to_ascii_lowercase();
    !LOADING_FUNCTIONS.iter().any(|function| style.contains(function))
}

fn cosmetic_css_for_url(engine: &ContentBlockerEngine, url: &str, classes: &[&str], ids: &[&str], ignore_generic: bool) -> String {
    let Ok(request) = adblock::request::Request::new(url, url, "document", "") else {
        return String::new();
    };
    let resources = engine.engine.url_cosmetic_resources_for_request_with_generic_preference(&request, ignore_generic);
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
        if let Some((selector, style)) = filter.as_css()
            && let Some(style) = sanitize_cosmetic_style(&style)
        {
            selector_styles.push((selector, style));
        }
    }

    selector_styles.retain(|(selector, style)| is_cosmetic_rule_allowed(selector, style));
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

// Cosmetic styles are inserted into a stylesheet, outside the procedural JS value gate.
// This intentionally narrow validator is not a CSS parser: it rejects escapes, comments,
// controls, at-rules, and all functions except numeric scalar color functions. Invalid
// declarations are omitted while other safe declarations in the same :style() action remain.
fn sanitize_cosmetic_style(style: &str) -> Option<String> {
    const MAX_STYLE_BYTES: usize = 4096;
    if style.len() > MAX_STYLE_BYTES {
        return None;
    }

    let mut safe_declarations = Vec::new();
    for declaration in style.split(';') {
        let declaration = declaration.trim();
        if declaration.is_empty() {
            continue;
        }
        let Some((property, value)) = declaration.split_once(':') else {
            continue;
        };
        let property = property.trim();
        let value = value.trim();
        if property.is_empty()
            || property.starts_with("--")
            || !property
                .bytes()
                .enumerate()
                .all(|(index, byte)| byte.is_ascii_alphanumeric() || byte == b'-' && index > 0)
            || !property.as_bytes()[0].is_ascii_alphabetic() && property.as_bytes()[0] != b'-'
            || !is_safe_cosmetic_css_value(value)
        {
            continue;
        }
        safe_declarations.push(declaration);
    }

    if safe_declarations.is_empty() {
        None
    } else {
        Some(safe_declarations.join("; "))
    }
}

fn is_safe_cosmetic_css_value(value: &str) -> bool {
    let value = value.trim();
    let value = match value.rsplit_once('!') {
        Some((before_priority, priority)) if priority.trim().eq_ignore_ascii_case("important") => {
            before_priority.trim_end()
        }
        _ => value,
    };
    if value.contains('\\')
        || value.contains("/*")
        || value.contains("*/")
        || value.contains('@')
        || value.contains('{')
        || value.contains('}')
        || value.chars().any(char::is_control)
    {
        return false;
    }

    if !value.contains('(') && !value.contains(')') {
        return true;
    }

    let Some(open) = value.find('(') else {
        return false;
    };
    if !value.ends_with(')')
        || value[open + 1..value.len() - 1].contains('(')
        || value[open + 1..value.len() - 1].contains(')')
    {
        return false;
    }
    let function = value[..open].trim();
    if !["rgb", "rgba", "hsl", "hsla"]
        .iter()
        .any(|allowed| function.eq_ignore_ascii_case(allowed))
    {
        return false;
    }
    let arguments = &value[open + 1..value.len() - 1];
    !arguments.is_empty()
        && arguments
            .bytes()
            .all(|byte| byte.is_ascii_digit() || matches!(byte, b'+' | b'-' | b'.' | b'%' | b',' | b'/' | b' ' | b'\t'))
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

// The rules are compiled once, and every process that uses them maps the result and reads it in place. The compiled
// rules are:
//   - 1 byte: whether there are cosmetic rules
//   - 3 bytes: zero
//   - 4 bytes: the length of the selector lists, little endian
//   - cosmetic source lines for generic selector lists and Gribble procedural rules
//   - zero bytes up to a multiple of 8 bytes
//   - the serialized engine
const COMPILED_RULES_HEADER_LENGTH: usize = 8;

// The engine reads its rule data in place only where the serialized engine is aligned to 8 bytes. Otherwise it makes its
// own copy.
const SERIALIZED_ENGINE_ALIGNMENT: usize = 8;

/// Where the serialized engine begins in the compiled rules, or none where that is past any possible end.
fn serialized_engine_offset(selector_lists_length: usize) -> Option<usize> {
    COMPILED_RULES_HEADER_LENGTH
        .checked_add(selector_lists_length)?
        .checked_next_multiple_of(SERIALIZED_ENGINE_ALIGNMENT)
}

/// The compiled rules, which stay alive in C++ until this is dropped.
struct CompiledRules {
    data: *const u8,
    length: usize,
    serialized_engine_offset: usize,
    context: *mut c_void,
    release: unsafe extern "C" fn(*mut c_void),
}

// SAFETY: Nothing changes the compiled rules, and C++ lets any thread release them.
unsafe impl Send for CompiledRules {}
unsafe impl Sync for CompiledRules {}

impl CompiledRules {
    fn bytes(&self) -> &[u8] {
        // SAFETY: The caller of `rust_content_blocker_create` promises that these bytes stay valid until `release`.
        unsafe { ak::slice_from_raw_parts(self.data, self.length) }
    }
}

impl AsRef<[u8]> for CompiledRules {
    /// The serialized engine.
    fn as_ref(&self) -> &[u8] {
        &self.bytes()[self.serialized_engine_offset..]
    }
}

impl Drop for CompiledRules {
    fn drop(&mut self) {
        // SAFETY: The caller of `rust_content_blocker_create` promises that `release` takes `context`.
        unsafe { (self.release)(self.context) };
    }
}

fn line_looks_like_supported_cosmetic_rule(line: &str) -> bool {
    let line = line.trim_ascii();
    if line.is_empty() || line.starts_with('!') || line.starts_with('[') {
        return false;
    }

    let Some(sharp_index) = line.find('#') else {
        return false;
    };
    let Some(between_sharps_length) = line[sharp_index + 1..].find('#') else {
        return false;
    };

    let mut between_sharps = &line[sharp_index + 1..sharp_index + 1 + between_sharps_length];
    if let Some(rest) = between_sharps.strip_prefix('@') {
        if sharp_index == 0 {
            return false;
        }
        between_sharps = rest;
    }
    if let Some(rest) = between_sharps.strip_prefix('?') {
        between_sharps = rest;
    }

    between_sharps.is_empty()
}

fn redirect_resources() -> [Resource; 6] {
    fn resource(name: &str, aliases: &[&str], mime: MimeType, content: &str) -> Resource {
        Resource {
            name: name.to_owned(),
            aliases: aliases.iter().map(|alias| (*alias).to_owned()).collect(),
            kind: ResourceType::Mime(mime),
            content: content.to_owned(),
            dependencies: Vec::new(),
            permission: Default::default(),
        }
    }

    const TRANSPARENT_GIF: &str = "R0lGODlhAQABAIAAAP///wAAACH5BAEAAAAALAAAAAABAAEAAAICRAEAOw==";
    [
        resource(
            "noop.js",
            &["noopjs", "abp-resource:blank-js"],
            MimeType::ApplicationJavascript,
            "",
        ),
        resource("noop.txt", &["nooptext"], MimeType::TextPlain, ""),
        resource("noop.html", &["noopframe"], MimeType::TextHtml, ""),
        resource("noop.css", &[], MimeType::TextCss, ""),
        resource("empty", &[], MimeType::TextPlain, ""),
        resource("1x1.gif", &["1x1-transparent.gif"], MimeType::ImageGif, TRANSPARENT_GIF),
    ]
}

/// The compiled form of `rules`, which C++ frees with `rust_content_blocker_free_string`. Empty where the rules are not
/// UTF-8.
#[unsafe(no_mangle)]
pub extern "C" fn rust_content_blocker_compile(rules: ak::Span<'_, u8>) -> ContentBlockerString {
    abort_on_panic(|| {
        let Some(rules) = as_str(rules) else {
            return ContentBlockerString::default();
        };

        // Both procedural and generic selector parsing need original rule text.
        let mut selector_lists = String::new();
        for line in rules.lines().filter(|line| line_looks_like_supported_cosmetic_rule(line)) {
            selector_lists.push_str(line);
            selector_lists.push('\n');
        }
        let Ok(selector_lists_length) = u32::try_from(selector_lists.len()) else {
            return ContentBlockerString::default();
        };
        let Some(serialized_engine_offset) = serialized_engine_offset(selector_lists.len()) else {
            return ContentBlockerString::default();
        };

        let mut filter_set = adblock::lists::FilterSet::new(false);
        filter_set.add_filter_list(allowed_filter_list(rules), ParseOptions::default());
        let serialized_engine = adblock::engine::Engine::new_with_filter_set(filter_set).serialize();

        let mut compiled_rules = Vec::with_capacity(serialized_engine_offset + serialized_engine.len());
        let has_cosmetic_rules = rules.split('\n').any(line_looks_like_supported_cosmetic_rule);
        compiled_rules.extend_from_slice(&[u8::from(has_cosmetic_rules), 0, 0, 0]);
        compiled_rules.extend_from_slice(&selector_lists_length.to_le_bytes());
        compiled_rules.extend_from_slice(selector_lists.as_bytes());
        compiled_rules.resize(serialized_engine_offset, 0);
        compiled_rules.extend_from_slice(&serialized_engine);
        bytes_to_ffi(compiled_rules)
    })
}

/// An engine that reads the compiled rules in place, which C++ frees with `rust_content_blocker_free`, or null where the
/// compiled rules are not valid. Calls `release` with `context` when it no longer reads the compiled rules, which is
/// before it returns where it returns null.
///
/// # Safety
/// - `data` must be valid for reads of `length` bytes, and aligned to 8 bytes
/// - those bytes must not change, and must stay valid until `release` is called with `context`
/// - any thread must be able to call `release`
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rust_content_blocker_create(
    data: *const u8,
    length: usize,
    context: *mut c_void,
    release: unsafe extern "C" fn(*mut c_void),
) -> *mut ContentBlockerEngine {
    abort_on_panic(|| {
        let mut compiled_rules = CompiledRules {
            data,
            length,
            serialized_engine_offset: 0,
            context,
            release,
        };
        assert!(data.addr().is_multiple_of(SERIALIZED_ENGINE_ALIGNMENT));

        let bytes = compiled_rules.bytes();
        let Some((header, rest)) = bytes.split_at_checked(COMPILED_RULES_HEADER_LENGTH) else {
            return std::ptr::null_mut();
        };
        let selector_lists_length = u32::from_le_bytes([header[4], header[5], header[6], header[7]]) as usize;
        let Some(selector_lists) = rest
            .get(..selector_lists_length)
            .and_then(|bytes| std::str::from_utf8(bytes).ok())
        else {
            return std::ptr::null_mut();
        };
        let generic_selector_list_rules = GenericSelectorListRules::from_rules(selector_lists);
        let procedural_filters = procedural::ProceduralFilters::from_rules(selector_lists);
        let Some(serialized_engine_offset) = serialized_engine_offset(selector_lists_length) else {
            return std::ptr::null_mut();
        };
        if serialized_engine_offset > length {
            return std::ptr::null_mut();
        }
        compiled_rules.serialized_engine_offset = serialized_engine_offset;

        let mut engine = adblock::engine::Engine::default();
        // SAFETY: The caller promises that the compiled rules do not change while the engine reads them.
        if unsafe { engine.deserialize_from_owner(compiled_rules) }.is_err() {
            return std::ptr::null_mut();
        }
        engine.use_resources(redirect_resources());
        Box::into_raw(Box::new(ContentBlockerEngine {
            engine,
            generic_selector_list_rules,
            procedural_filters,
            source_provenance: Vec::new(),
            debug: false,
        }))
    })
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
        filter_set.add_filter_list(allowed_filter_list(rules), ParseOptions::default());
        let engine = adblock::engine::Engine::new_with_filter_set(filter_set);
        let generic_selector_list_rules = GenericSelectorListRules::from_rules(rules);
        let engine = ContentBlockerEngine {
            engine,
            generic_selector_list_rules,
            procedural_filters: procedural::ProceduralFilters::from_rules(rules),
            source_provenance: Vec::new(),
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
    rust_content_blocker_create_with_resource_pack_and_debug(rules, resource_pack, false)
}

/// Create an engine with a bounded, validated redirect-resource pack and optional rule-attribution storage.
/// Debug storage increases engine memory use and is disabled by default.
#[unsafe(no_mangle)]
pub extern "C" fn rust_content_blocker_create_with_resource_pack_and_debug(
    rules: ak::Span<'_, u8>,
    resource_pack: ak::Span<'_, u8>,
    debug: bool,
) -> *mut ContentBlockerEngine {
    rust_content_blocker_create_with_resource_pack_debug_and_tags(rules, resource_pack, debug, 0)
}

/// Construct an engine with an explicit, reviewed set of enabled list tags.
/// Unknown bits are rejected rather than activating arbitrary subscription tags.
#[unsafe(no_mangle)]
pub extern "C" fn rust_content_blocker_create_with_resource_pack_debug_and_tags(
    rules: ak::Span<'_, u8>,
    resource_pack: ak::Span<'_, u8>,
    debug: bool,
    active_tag_mask: u8,
) -> *mut ContentBlockerEngine {
    abort_on_panic(|| {
        const ALLOWED_TAG_MASK: u8 = 0b0000_0111;
        if active_tag_mask & !ALLOWED_TAG_MASK != 0 {
            return std::ptr::null_mut();
        }
        let Some(rules) = as_str(rules) else {
            return std::ptr::null_mut();
        };
        let Some(storage) = validated_resource_storage(resource_pack.as_slice()) else {
            return std::ptr::null_mut();
        };

        let mut filter_set = adblock::lists::FilterSet::new(debug);
        filter_set.add_filter_list(allowed_filter_list(rules), ParseOptions::default());
        let mut engine = adblock::engine::Engine::new_with_filter_set(filter_set);
        let active_tags = [(1, "fb-embeds"), (2, "twitter-embeds"), (4, "linked-in-embeds")]
            .into_iter()
            .filter_map(|(bit, tag)| (active_tag_mask & bit != 0).then_some(tag))
            .collect::<Vec<_>>();
        #[allow(deprecated)]
        engine.use_tags(&active_tags);
        engine.use_resource_storage(storage);
        Box::into_raw(Box::new(ContentBlockerEngine {
            engine,
            generic_selector_list_rules: GenericSelectorListRules::from_rules(rules),
            procedural_filters: procedural::ProceduralFilters::from_rules(rules),
            source_provenance: Vec::new(),
            debug,
        }))
    })
}

/// Construct a blocker from an explicit source bundle. The legacy raw-text constructor remains
/// separate so arbitrary rules beginning with the bundle magic are never format-guessed.
#[unsafe(no_mangle)]
pub extern "C" fn rust_content_blocker_create_from_source_bundle_with_resource_pack_debug_and_tags(
    source_bundle: ak::Span<'_, u8>,
    resource_pack: ak::Span<'_, u8>,
    debug: bool,
    active_tag_mask: u8,
) -> *mut ContentBlockerEngine {
    policy_from_bundle(source_bundle, resource_pack, debug, active_tag_mask, None)
}

#[unsafe(no_mangle)]
pub extern "C" fn rust_content_blocker_serialize_matcher(engine: Option<&ContentBlockerEngine>) -> ContentBlockerString {
    abort_on_panic(|| match engine {
        Some(engine) if !engine.debug => bytes_to_ffi(engine.engine.serialize()),
        _ => ContentBlockerString::default(),
    })
}

/// # Safety
/// The mapped matcher must come from this bundle, stay immutable until release, and
/// have the same lifetime and callback guarantees as `rust_content_blocker_create`.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rust_content_blocker_create_with_shared_matcher(
    source_bundle: ak::Span<'_, u8>,
    resource_pack: ak::Span<'_, u8>,
    active_tag_mask: u8,
    data: *const u8,
    length: usize,
    context: *mut c_void,
    release: unsafe extern "C" fn(*mut c_void),
) -> *mut ContentBlockerEngine {
    let matcher = CompiledRules {
        data,
        length,
        serialized_engine_offset: 0,
        context,
        release,
    };
    policy_from_bundle(source_bundle, resource_pack, false, active_tag_mask, Some(matcher))
}

fn policy_from_bundle(
    source_bundle: ak::Span<'_, u8>,
    resource_pack: ak::Span<'_, u8>,
    debug: bool,
    active_tag_mask: u8,
    matcher: Option<CompiledRules>,
) -> *mut ContentBlockerEngine {
    abort_on_panic(|| {
        const ALLOWED_TAG_MASK: u8 = 0b0000_0111;
        if active_tag_mask & !ALLOWED_TAG_MASK != 0 {
            return std::ptr::null_mut();
        }
        let Some(storage) = validated_resource_storage(resource_pack.as_slice()) else {
            return std::ptr::null_mut();
        };
        let Ok(sources) = decode_policy_source_bundle(source_bundle.as_slice()) else {
            return std::ptr::null_mut();
        };
        let generic_selector_list_rules =
            GenericSelectorListRules::from_rule_sources(sources.iter().map(|source| source.rules));
        let procedural_filters =
            procedural::ProceduralFilters::from_rule_sources(sources.iter().map(|source| source.rules));
        let (mut engine, source_provenance) = if let Some(matcher) = matcher {
            let mut engine = adblock::engine::Engine::default();
            // SAFETY: Only the read-only mapping owned by CompiledRules is passed here.
            if unsafe { engine.deserialize_from_owner(matcher) }.is_err() {
                return std::ptr::null_mut();
            }
            let provenance = sources
                .into_iter()
                .enumerate()
                .map(|(source_index, source)| PolicySourceProvenance {
                    source_index,
                    id: source.id,
                    kind: source.kind,
                    trust_tier: source.trust_tier,
                })
                .collect();
            (engine, provenance)
        } else {
            let Ok((filter_set, source_provenance)) = filter_set_from_policy_sources(sources, debug) else {
                return std::ptr::null_mut();
            };
            (adblock::engine::Engine::new_with_filter_set(filter_set), source_provenance)
        };
        let active_tags = [(1, "fb-embeds"), (2, "twitter-embeds"), (4, "linked-in-embeds")]
            .into_iter()
            .filter_map(|(bit, tag)| (active_tag_mask & bit != 0).then_some(tag))
            .collect::<Vec<_>>();
        #[allow(deprecated)]
        engine.use_tags(&active_tags);
        engine.use_resource_storage(storage);
        Box::into_raw(Box::new(ContentBlockerEngine {
            engine,
            generic_selector_list_rules,
            procedural_filters,
            source_provenance,
            debug,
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
    match adblock::request::Request::new(url, source_url, request_type, method) {
        Err(RequestError::SourceHostnameParseError) => adblock::request::Request::new(url, "", request_type, method).ok(),
        request => request.ok(),
    }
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
    let has_rewrite = !should_block && result.rewritten_url.is_some();
    ContentBlockerDecision {
        valid: 1,
        should_block: u8::from(should_block),
        important: u8::from(result.important),
        // removeparam rules are evaluated separately from the primary blocking
        // filter list. An applied rewrite is still a static filter match even
        // when the engine does not expose its rule through `result.filter`.
        matched_filter: u8::from(result.filter.is_some() || has_rewrite),
        matched_exception: u8::from(result.exception.is_some()),
        has_redirect: u8::from(result.redirect.is_some()),
        has_rewrite: u8::from(has_rewrite),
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

/// Return a JSON array of independent CSP policies for document and subdocument requests only.
/// C++ owns the returned UTF-8 string and releases it with `rust_content_blocker_free_string`.
#[unsafe(no_mangle)]
pub extern "C" fn rust_content_blocker_get_csp_policies(
    engine: Option<&ContentBlockerEngine>,
    url: ak::Span<'_, u8>,
    source_url: ak::Span<'_, u8>,
    request_type: ak::Span<'_, u8>,
    method: ak::Span<'_, u8>,
) -> ContentBlockerString {
    abort_on_panic(|| {
        let Some(engine) = engine else {
            return csp_policies_to_ffi(Vec::new());
        };
        let Some(request_type_text) = as_str(request_type) else {
            return csp_policies_to_ffi(Vec::new());
        };
        if request_type_text != "document" && request_type_text != "subdocument" {
            return csp_policies_to_ffi(Vec::new());
        }
        let Some(request) = make_request(url, source_url, request_type, method) else {
            return csp_policies_to_ffi(Vec::new());
        };
        csp_policies_to_ffi(engine.engine.get_csp_policies(&request))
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
    ignore_generic: bool,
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
        string_to_ffi(cosmetic_css_for_url(engine, url, &classes, &ids, ignore_generic))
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

const MAX_PROCEDURAL_FILTERS: usize = 1024;
const MAX_PROCEDURAL_FILTER_BYTES: usize = 1024 * 1024;
const MAX_LOCAL_PROCEDURAL_OPERATORS: usize = 32;
const MAX_LOCAL_PROCEDURAL_ARGUMENT_BYTES: usize = 4096;
const MAX_LOCAL_PROCEDURAL_NESTING: usize = 8;
const MAX_INJECTED_SCRIPT_BYTES: usize = 4 * 1024 * 1024;

fn valid_local_procedural_operator(value: &serde_json::Value, depth: usize) -> bool {
    if depth > MAX_LOCAL_PROCEDURAL_NESTING {
        return false;
    }
    let Some(object) = value.as_object() else {
        return false;
    };
    if object.len() != 2 || object.keys().any(|key| key != "type" && key != "arg") {
        return false;
    }
    let Some(operator_type) = object.get("type").and_then(serde_json::Value::as_str) else {
        return false;
    };
    let Some(argument) = object.get("arg") else {
        return false;
    };
    match operator_type {
        "css-selector" | "has-text" | "matches-attr" | "matches-css" | "matches-css-before" | "matches-css-after"
        | "matches-path" | "matches-media" | "matches-property" | "min-text-length" | "watch-attr" => argument
            .as_str()
            .is_some_and(|argument| argument.len() <= MAX_LOCAL_PROCEDURAL_ARGUMENT_BYTES),
        // These operators currently have no bounded local evaluator. Keep rejecting them at
        // admission rather than shipping payloads that fail only after reaching the page.
        "xpath" => false,
        "not" => argument
            .as_str()
            .is_some_and(|argument| argument.len() <= MAX_LOCAL_PROCEDURAL_ARGUMENT_BYTES),
        "upward" | "has" => {
            if let Some(argument) = argument.as_str() {
                argument.len() <= MAX_LOCAL_PROCEDURAL_ARGUMENT_BYTES
            } else if let Some(operators) = argument.as_array() {
                !operators.is_empty()
                    && operators.len() <= MAX_LOCAL_PROCEDURAL_OPERATORS
                    && operators
                        .iter()
                        .all(|operator| valid_local_procedural_operator(operator, depth + 1))
            } else {
                false
            }
        }
        _ => false,
    }
}

/// Validates the local `procedural.rs` JSON contract without deserializing it through the pinned adblock crate's
/// narrower `CosmeticFilterOperator` enum. The engine-generated actions continue to use that typed decoder.
fn valid_local_procedural_filter(serialized: &str) -> bool {
    let Ok(value) = serde_json::from_str::<serde_json::Value>(serialized) else {
        return false;
    };
    let Some(object) = value.as_object() else {
        return false;
    };
    if object.is_empty() || object.len() > 2 || object.keys().any(|key| key != "selector" && key != "action") {
        return false;
    }
    let Some(operators) = object.get("selector").and_then(serde_json::Value::as_array) else {
        return false;
    };
    if operators.is_empty()
        || operators.len() > MAX_LOCAL_PROCEDURAL_OPERATORS
        || !operators
            .iter()
            .all(|operator| valid_local_procedural_operator(operator, 0))
    {
        return false;
    }
    if let Some(action) = object.get("action") {
        let Some(action) = action.as_object() else {
            return false;
        };
        let Some(action_type) = action.get("type").and_then(serde_json::Value::as_str) else {
            return false;
        };
        match action_type {
            "remove" => action.len() == 1,
            "style" | "remove-attr" | "remove-class" => {
                action.len() == 2
                    && action
                        .get("arg")
                        .and_then(serde_json::Value::as_str)
                        .is_some_and(|argument| argument.len() <= MAX_LOCAL_PROCEDURAL_ARGUMENT_BYTES)
            }
            _ => false,
        }
    } else {
        true
    }
}

/// Per-document cosmetic work that cannot be expressed as a style sheet. Release it with
/// `rust_content_blocker_free_page_resources`.
#[repr(C)]
pub struct ContentBlockerPageResources {
    /// A JSON array of adblock-rust procedural objects plus validated Ladybird-local operators that need a DOM evaluator.
    pub procedural_filters: ContentBlockerString,
    /// Composed JavaScript for the page's admitted `+js(...)` scriptlets, or empty.
    pub injected_script: ContentBlockerString,
    /// JSON array of bounded literal `remove-node-text` script patterns checked before inline
    /// script preparation. Empty when there are no supported patterns or the bounded snapshot
    /// is incomplete.
    pub pre_execution_script_text_filters: ContentBlockerString,
    /// True when the vendor snapshot exceeded the supported pre-execution scriptlet bounds.
    pub pre_execution_script_text_filters_incomplete: u8,
    pub generichide: u8,
}

/// Whether the accepted local procedural-rule snapshot exceeded a safety bound. This is a
/// snapshot-level status only; it does not identify a list or expose rule text.
#[unsafe(no_mangle)]
pub extern "C" fn rust_content_blocker_procedural_snapshot_incomplete(engine: Option<&ContentBlockerEngine>) -> bool {
    engine.is_none_or(|engine| engine.procedural_filters.is_incomplete())
}

fn page_resources_for_url(engine: &ContentBlockerEngine, url: &str) -> (String, String, String, bool, bool) {
    let Ok(request) = adblock::request::Request::new(url, url, "document", "") else {
        return (String::new(), String::new(), String::new(), false, false);
    };
    let resources = engine.engine.url_cosmetic_resources_for_request(&request);
    page_resources_for_request(engine, &request, resources)
}

fn page_resources_for_request(
    engine: &ContentBlockerEngine,
    request: &adblock::request::Request,
    resources: adblock::cosmetic_filter_cache::UrlSpecificResources,
) -> (String, String, String, bool, bool) {
    let specifichide = resources.specifichide;

    let mut procedural_filters = Vec::new();
    let mut procedural_bytes = 0usize;
    let suppress_procedural = engine.procedural_filters.is_incomplete();
    let mut engine_actions: Vec<_> = if suppress_procedural {
        Vec::new()
    } else {
        resources.procedural_actions.into_iter().collect()
    };
    engine_actions.sort_unstable();
    let mut seen = HashSet::new();
    for action in engine_actions {
        if !seen.insert(action.clone()) {
            continue;
        }
        if procedural_filters.len() >= MAX_PROCEDURAL_FILTERS {
            break;
        }
        let Ok(filter) = serde_json::from_str::<adblock::cosmetic_filter_cache::ProceduralOrActionFilter>(&action)
        else {
            continue;
        };
        // Pure CSS filters are already applied through the cosmetic style sheet.
        if filter.as_css().is_some() || filter.selector.is_empty() {
            continue;
        }
        if procedural_bytes + action.len() > MAX_PROCEDURAL_FILTER_BYTES {
            break;
        }
        procedural_bytes += action.len();
        procedural_filters.push(action);
    }

    // Keep the local parser's operators separate: `matches-media` is not part of the pinned adblock 0.13.3
    // CosmeticFilterOperator enum, so routing it through that decoder would silently discard the entire filter.
    // These entries have already passed the bounded, explicit local schema check above.
    if !specifichide && !suppress_procedural {
        let (domain_start, domain_end) = adblock::url_parser::get_host_domain(&request.hostname);
        let domain = &request.hostname[domain_start..domain_end];
        for action in engine.procedural_filters.filters_for_host(&request.hostname, domain) {
            if !seen.insert(action.clone()) {
                continue;
            }
            if procedural_filters.len() >= MAX_PROCEDURAL_FILTERS {
                break;
            }
            if !valid_local_procedural_filter(&action) {
                continue;
            }
            if procedural_bytes + action.len() > MAX_PROCEDURAL_FILTER_BYTES {
                break;
            }
            procedural_bytes += action.len();
            procedural_filters.push(action);
        }
    }

    let procedural_json = if procedural_filters.is_empty() {
        String::new()
    } else {
        format!("[{}]", procedural_filters.join(","))
    };

    let injected_script = if resources.injected_script.len() > MAX_INJECTED_SCRIPT_BYTES {
        String::new()
    } else {
        resources.injected_script
    };

    let pre_execution_script_text_filters_incomplete = resources.pre_execution_script_text_filters_incomplete;
    let pre_execution_script_text_filters = if pre_execution_script_text_filters_incomplete {
        String::new()
    } else {
        serde_json::to_string(&resources.pre_execution_script_text_filters).unwrap_or_default()
    };

    (
        procedural_json,
        injected_script,
        pre_execution_script_text_filters,
        resources.generichide,
        pre_execution_script_text_filters_incomplete,
    )
}

/// Procedural cosmetic filters and composed scriptlets for a document URL.
#[unsafe(no_mangle)]
pub extern "C" fn rust_content_blocker_page_resources(
    engine: Option<&ContentBlockerEngine>,
    url: ak::Span<'_, u8>,
) -> ContentBlockerPageResources {
    abort_on_panic(|| {
        let (Some(engine), Some(url)) = (engine, as_str(url)) else {
            return ContentBlockerPageResources {
                procedural_filters: string_to_ffi(String::new()),
                injected_script: string_to_ffi(String::new()),
                pre_execution_script_text_filters: string_to_ffi(String::new()),
                pre_execution_script_text_filters_incomplete: 0,
                generichide: 0,
            };
        };
        let (
            procedural_filters,
            injected_script,
            pre_execution_script_text_filters,
            generichide,
            pre_execution_script_text_filters_incomplete,
        ) = page_resources_for_url(engine, url);
        ContentBlockerPageResources {
            procedural_filters: string_to_ffi(procedural_filters),
            injected_script: string_to_ffi(injected_script),
            pre_execution_script_text_filters: string_to_ffi(pre_execution_script_text_filters),
            pre_execution_script_text_filters_incomplete: u8::from(pre_execution_script_text_filters_incomplete),
            generichide: u8::from(generichide),
        }
    })
}

/// # Safety
/// The value must be returned by `rust_content_blocker_page_resources` and freed once.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn rust_content_blocker_free_page_resources(resources: ContentBlockerPageResources) {
    abort_on_panic(|| {
        for string in [
            resources.procedural_filters,
            resources.injected_script,
            resources.pre_execution_script_text_filters,
        ] {
            if !string.data.is_null() {
                drop(unsafe { Box::from_raw(std::ptr::slice_from_raw_parts_mut(string.data, string.length)) });
            }
        }
    });
}

/// Whether a line parses as a cosmetic filter (`##`, `#@#`, `#?#`, `#$#` and scriptlet forms).
#[unsafe(no_mangle)]
pub extern "C" fn rust_content_blocker_is_valid_cosmetic_filter(filter: ak::Span<'_, u8>) -> bool {
    abort_on_panic(|| {
        let Some(filter) = as_str(filter) else {
            return false;
        };
        if filter.contains(['\n', '\r']) {
            return false;
        }
        adblock::filters::cosmetic::CosmeticFilter::parse(filter, false, adblock::resources::PermissionMask::default())
            .is_ok()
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
    use adblock::request::Request;
    use adblock::{Engine, FilterSet};

    #[test]
    fn cosmetic_rules_stay_within_their_own_rule() {
        for (selector, allowed) in [
            ("#a > .b, c::before", true),
            (r#"a[title="}{ /* ( "]:not([href='"'])"#, true),
            (r"#a\{b", true),
            ("a[href*='@']", true),
            (r"a\@b", true),
            ("a { color: red } b", false),
            (r#"@import "style.css"; a"#, false),
            ("a[style*='url(']:not(.b)", true),
            (r".a\:b:not(.c\(d)", true),
            (r#"a:is(url(b"){} c{}"))"#, false),
            (r#"a:is(URL(b"){} c{}"))"#, false),
            (r#"a:is(u\72 l(b"){} c{}"))"#, false),
            (r#"<!--url(b"){} c{}")"#, false),
            ("a /* b", false),
            ("a:not(.b", false),
            ("a[b]]", false),
            ("a[b)", false),
            (r#"a[b="c]"#, false),
            (r"a\", false),
        ] {
            assert_eq!(is_cosmetic_rule_allowed(selector, "color: red"), allowed, "{selector}");
        }
    }

    #[test]
    fn cosmetic_rules_do_not_set_custom_properties_to_strings() {
        for (style, allowed) in [
            ("--width: 0 !important", true),
            ("content: 'text'", true),
            ("width: var(--width, 0)", true),
            ("--image: 'image.png'", false),
            ("color: red;\t--image: \"image.png\" 1x", false),
            ("color: red; --image: 1x, 'image.png'; width: 0", false),
            ("--image: if(media(print): 1; else: 'image.png')", false),
        ] {
            assert_eq!(is_cosmetic_rule_allowed("a", style), allowed, "{style}");
        }
    }

    #[test]
    fn rules_cannot_add_policies_with_reports() {
        for (rule, adds_reports) in [
            ("||example.com^$csp=script-src 'none'", false),
            ("||example.com^$csp=report-uri https://example.org/", true),
            (
                "||example.com^$csp=script-src 'none'; report-uri https://example.org/",
                true,
            ),
            ("||example.com^$csp=script-src 'none';REPORT-TO group", true),
            ("||example.com^$csp=script-src 'none';\treport-uri\t/reports", true),
            (
                "||example.com^$third-party,csp=img-src 'none'; report-to group,domain=example.net",
                true,
            ),
            ("  ||example.com^$csp=report-uri /reports  ", true),
            ("@@||example.com^$csp=report-uri /reports", true),
            ("||example.com^$csp=script-src report-uri.example.org", false),
            ("||example.com^$csp=script-src 'report-sample'", false),
            ("||example.com/csp/report-uri^", false),
            ("||example.com^$csp", false),
            ("example.com###csp-report-uri", false),
        ] {
            assert_eq!(adds_policy_with_reports(rule), adds_reports, "{rule}");
        }
    }

    fn policy_source_bundle(sources: &[PolicySource<'_>]) -> Vec<u8> {
        let mut bundle = Vec::new();
        bundle.extend_from_slice(POLICY_SOURCE_BUNDLE_MAGIC);
        bundle.extend_from_slice(&POLICY_SOURCE_BUNDLE_VERSION.to_be_bytes());
        bundle.extend_from_slice(&[0, 0]);
        bundle.extend_from_slice(&(sources.len() as u64).to_be_bytes());
        for source in sources {
            bundle.extend_from_slice(&source.id);
            bundle.push(source.kind as u8);
            bundle.push(source.trust_tier as u8);
            bundle.extend_from_slice(&[0, 0]);
            bundle.extend_from_slice(&(source.rules.len() as u64).to_be_bytes());
            bundle.extend_from_slice(source.rules.as_bytes());
        }
        bundle
    }

    fn policy_source(
        id: u8,
        kind: PolicySourceKind,
        trust_tier: PolicyTrustTier,
        rules: &'static str,
    ) -> PolicySource<'static> {
        let mut source_id = [0; 32];
        source_id[0] = id;
        PolicySource {
            id: source_id,
            kind,
            trust_tier,
            rules,
        }
    }

    fn engine_from_policy_sources(sources: &[PolicySource<'_>]) -> ContentBlockerEngine {
        let (filter_set, source_provenance) = filter_set_from_policy_sources(sources.to_vec(), false).unwrap();
        ContentBlockerEngine {
            engine: adblock::engine::Engine::new_with_filter_set(filter_set),
            generic_selector_list_rules: GenericSelectorListRules::from_rules(""),
            procedural_filters: procedural::ProceduralFilters::from_rules(""),
            source_provenance,
            debug: false,
        }
    }

    fn engine(rules: &str, debug: bool) -> ContentBlockerEngine {
        let mut filter_set = adblock::lists::FilterSet::new(debug);
        filter_set.add_filter_list(rules.to_string(), Default::default());
        ContentBlockerEngine {
            engine: adblock::engine::Engine::new_with_filter_set(filter_set),
            generic_selector_list_rules: GenericSelectorListRules::from_rules(rules),
            procedural_filters: procedural::ProceduralFilters::from_rules(rules),
            source_provenance: Vec::new(),
            debug,
        }
    }

    #[test]
    fn infix_hostname_anchor_requires_a_complete_label() {
        let engine = engine("||ads", false);
        for (url, expected) in [
            ("https://subdomain.ads.example/", true),
            ("https://www.adsuffix.example/", false),
        ] {
            let request = adblock::request::Request::new(url, "https://source.example/", "script", "GET").unwrap();
            assert_eq!(engine.engine.check_network_request(&request).should_block(), expected, "{url}");
        }
    }

    #[test]
    fn policy_source_bundle_decodes_exact_records_and_preserves_provenance() {
        let sources = vec![
            policy_source(
                1,
                PolicySourceKind::CatalogList,
                PolicyTrustTier::Ordinary,
                "||ads.example^\n",
            ),
            policy_source(
                2,
                PolicySourceKind::CustomRules,
                PolicyTrustTier::Ordinary,
                "@@||ads.example^$domain=site.example",
            ),
            policy_source(
                3,
                PolicySourceKind::ExplicitFile,
                PolicyTrustTier::Trusted,
                "||other.example^",
            ),
        ];
        let bundle = policy_source_bundle(&sources);
        let decoded = decode_policy_source_bundle(&bundle).unwrap();
        assert_eq!(decoded, sources);
        assert_eq!(decoded[0].kind, PolicySourceKind::CatalogList);
        assert_eq!(decoded[1].kind, PolicySourceKind::CustomRules);
        assert_eq!(decoded[2].trust_tier, PolicyTrustTier::Trusted);
        let (_, provenance) = filter_set_from_policy_sources(decoded.clone(), false).unwrap();
        assert_eq!(
            provenance,
            vec![
                PolicySourceProvenance {
                    source_index: 0,
                    id: decoded[0].id,
                    kind: PolicySourceKind::CatalogList,
                    trust_tier: PolicyTrustTier::Ordinary,
                },
                PolicySourceProvenance {
                    source_index: 1,
                    id: decoded[1].id,
                    kind: PolicySourceKind::CustomRules,
                    trust_tier: PolicyTrustTier::Ordinary,
                },
                PolicySourceProvenance {
                    source_index: 2,
                    id: decoded[2].id,
                    kind: PolicySourceKind::ExplicitFile,
                    trust_tier: PolicyTrustTier::Trusted,
                },
            ]
        );

        // The tier is provenance-only here: every source is parsed with default permissions.
        // Trusted metadata cannot activate a privileged option in this staged decoder.
        let trusted = policy_source(
            4,
            PolicySourceKind::CatalogList,
            PolicyTrustTier::Trusted,
            "||ads.example^",
        );
        let ordinary = policy_source(
            5,
            PolicySourceKind::CatalogList,
            PolicyTrustTier::Ordinary,
            "||ads.example^",
        );
        let trusted_engine = engine_from_policy_sources(&[trusted]);
        let ordinary_engine = engine_from_policy_sources(&[ordinary]);
        assert_eq!(
            check(
                &trusted_engine,
                "https://ads.example/ad.js",
                "https://site.example/",
                "script",
                "GET"
            )
            .should_block,
            check(
                &ordinary_engine,
                "https://ads.example/ad.js",
                "https://site.example/",
                "script",
                "GET"
            )
            .should_block,
        );
    }

    #[test]
    fn policy_source_bundle_rejects_malformed_or_legacy_payloads() {
        let source = policy_source(
            1,
            PolicySourceKind::CatalogList,
            PolicyTrustTier::Ordinary,
            "||ads.example^",
        );
        let valid = policy_source_bundle(&[source.clone()]);
        assert_eq!(decode_policy_source_bundle(&valid), Ok(vec![source.clone()]));

        assert_eq!(
            decode_policy_source_bundle(b"||ads.example^"),
            Err(PolicySourceBundleError::Truncated)
        );
        assert_eq!(decode_policy_source_bundle(&[]), Ok(vec![]));
        let mut over_count = Vec::from(POLICY_SOURCE_BUNDLE_MAGIC.as_slice());
        over_count.extend_from_slice(&POLICY_SOURCE_BUNDLE_VERSION.to_be_bytes());
        over_count.extend_from_slice(&[0, 0]);
        over_count.extend_from_slice(&((MAX_POLICY_SOURCE_COUNT as u64) + 1).to_be_bytes());
        assert_eq!(
            decode_policy_source_bundle(&over_count),
            Err(PolicySourceBundleError::TooManySources)
        );

        let mut old_version = valid.clone();
        old_version[4..6].copy_from_slice(&(POLICY_SOURCE_BUNDLE_VERSION - 1).to_be_bytes());
        assert_eq!(
            decode_policy_source_bundle(&old_version),
            Err(PolicySourceBundleError::UnsupportedVersion)
        );

        let duplicate_id = policy_source_bundle(&[source.clone(), source.clone()]);
        assert_eq!(
            decode_policy_source_bundle(&duplicate_id),
            Err(PolicySourceBundleError::DuplicateSourceId)
        );

        let mut invalid_kind = valid.clone();
        invalid_kind[POLICY_SOURCE_BUNDLE_HEADER_BYTES + 32] = 0xff;
        assert_eq!(
            decode_policy_source_bundle(&invalid_kind),
            Err(PolicySourceBundleError::InvalidKind)
        );

        let mut invalid_tier = valid.clone();
        invalid_tier[POLICY_SOURCE_BUNDLE_HEADER_BYTES + 33] = 0xff;
        assert_eq!(
            decode_policy_source_bundle(&invalid_tier),
            Err(PolicySourceBundleError::InvalidTrustTier)
        );

        let mut invalid_header = valid.clone();
        invalid_header[6] = 1;
        assert_eq!(
            decode_policy_source_bundle(&invalid_header),
            Err(PolicySourceBundleError::InvalidHeader)
        );

        let mut zero_id = valid.clone();
        zero_id[POLICY_SOURCE_BUNDLE_HEADER_BYTES..POLICY_SOURCE_BUNDLE_HEADER_BYTES + 32].fill(0);
        assert_eq!(
            decode_policy_source_bundle(&zero_id),
            Err(PolicySourceBundleError::InvalidSourceId)
        );

        let mut invalid_utf8 = valid.clone();
        invalid_utf8[POLICY_SOURCE_BUNDLE_HEADER_BYTES + POLICY_SOURCE_RECORD_HEADER_BYTES] = 0xff;
        assert_eq!(
            decode_policy_source_bundle(&invalid_utf8),
            Err(PolicySourceBundleError::InvalidUtf8)
        );

        let mut impossible_count = valid.clone();
        impossible_count[8..16].copy_from_slice(&2u64.to_be_bytes());
        assert_eq!(
            decode_policy_source_bundle(&impossible_count),
            Err(PolicySourceBundleError::Truncated)
        );

        let mut truncated = valid.clone();
        truncated.pop();
        assert_eq!(
            decode_policy_source_bundle(&truncated),
            Err(PolicySourceBundleError::Truncated)
        );

        let mut trailing = valid;
        trailing.push(0);
        assert_eq!(
            decode_policy_source_bundle(&trailing),
            Err(PolicySourceBundleError::TrailingBytes)
        );

        let mut over_limit = Vec::new();
        over_limit.extend_from_slice(POLICY_SOURCE_BUNDLE_MAGIC);
        over_limit.extend_from_slice(&POLICY_SOURCE_BUNDLE_VERSION.to_be_bytes());
        over_limit.extend_from_slice(&[0, 0]);
        over_limit.extend_from_slice(&1u64.to_be_bytes());
        over_limit.extend_from_slice(&source.id);
        over_limit.push(source.kind as u8);
        over_limit.push(source.trust_tier as u8);
        over_limit.extend_from_slice(&[0, 0]);
        over_limit.extend_from_slice(&((MAX_POLICY_SOURCE_RULE_BYTES as u64) + 1).to_be_bytes());
        assert_eq!(
            decode_policy_source_bundle(&over_limit),
            Err(PolicySourceBundleError::RuleBytesTooLarge)
        );
    }

    #[test]
    fn per_source_filter_ingestion_preserves_cross_list_exception_and_badfilter_behavior() {
        let blocked = policy_source(
            1,
            PolicySourceKind::CatalogList,
            PolicyTrustTier::Ordinary,
            "||ads.example^",
        );
        let exception = policy_source(
            2,
            PolicySourceKind::CustomRules,
            PolicyTrustTier::Ordinary,
            "@@||ads.example^$domain=site.example",
        );
        let source_bundle = policy_source_bundle(&[blocked.clone(), exception.clone()]);
        let bundle_sources = decode_policy_source_bundle(&source_bundle).unwrap();
        let from_sources = engine_from_policy_sources(&bundle_sources);
        let from_aggregate = engine("||ads.example^\n@@||ads.example^$domain=site.example", false);
        for source in ["https://site.example/", "https://other.example/"] {
            assert_eq!(
                check(&from_sources, "https://ads.example/ad.js", source, "script", "GET").should_block,
                check(&from_aggregate, "https://ads.example/ad.js", source, "script", "GET").should_block,
            );
        }
        assert_eq!(
            check(
                &from_sources,
                "https://ads.example/ad.js",
                "https://site.example/",
                "script",
                "GET"
            )
            .should_block,
            0
        );
        assert_ne!(
            check(
                &from_sources,
                "https://ads.example/ad.js",
                "https://other.example/",
                "script",
                "GET"
            )
            .should_block,
            0
        );

        let badfilter = policy_source(
            3,
            PolicySourceKind::ExplicitFile,
            PolicyTrustTier::Ordinary,
            "||ads.example^$badfilter",
        );
        let badfilter_bundle = policy_source_bundle(&[blocked, badfilter]);
        let badfilter_sources = decode_policy_source_bundle(&badfilter_bundle).unwrap();
        let from_sources = engine_from_policy_sources(&badfilter_sources);
        let from_aggregate = engine("||ads.example^\n||ads.example^$badfilter", false);
        assert_eq!(
            check(
                &from_sources,
                "https://ads.example/ad.js",
                "https://site.example/",
                "script",
                "GET"
            )
            .should_block,
            check(
                &from_aggregate,
                "https://ads.example/ad.js",
                "https://site.example/",
                "script",
                "GET"
            )
            .should_block,
        );
        assert_eq!(
            check(
                &from_sources,
                "https://ads.example/ad.js",
                "https://site.example/",
                "script",
                "GET"
            )
            .should_block,
            0
        );
    }

    #[test]
    fn explicit_source_bundle_ffi_constructor_preserves_raw_entry_point_semantics() {
        let sources = [
            policy_source(
                1,
                PolicySourceKind::CatalogList,
                PolicyTrustTier::Ordinary,
                "||ads.example^",
            ),
            policy_source(
                2,
                PolicySourceKind::CustomRules,
                PolicyTrustTier::Ordinary,
                "@@||ads.example^$domain=site.example",
            ),
        ];
        let bundle = policy_source_bundle(&sources);
        let pack = br#"{"version":1,"resources":[]}"#;
        let engine = rust_content_blocker_create_from_source_bundle_with_resource_pack_debug_and_tags(
            bytes(&bundle),
            bytes(pack),
            false,
            0,
        );
        assert!(!engine.is_null());
        let engine_ref = unsafe { &*engine };
        assert_eq!(engine_ref.source_provenance.len(), 2);
        assert_eq!(engine_ref.source_provenance[0].source_index, 0);
        assert_eq!(engine_ref.source_provenance[0].id, sources[0].id);
        assert_eq!(engine_ref.source_provenance[0].kind, PolicySourceKind::CatalogList);
        assert_eq!(engine_ref.source_provenance[0].trust_tier, PolicyTrustTier::Ordinary);
        assert_eq!(engine_ref.source_provenance[1].source_index, 1);
        assert_eq!(engine_ref.source_provenance[1].id, sources[1].id);
        assert_eq!(
            check(
                engine_ref,
                "https://ads.example/ad.js",
                "https://site.example/",
                "script",
                "GET"
            )
            .should_block,
            0
        );
        assert_ne!(
            check(
                engine_ref,
                "https://ads.example/ad.js",
                "https://other.example/",
                "script",
                "GET"
            )
            .should_block,
            0
        );
        assert!(
            engine_ref
                .procedural_filters
                .filters_for_host("example.com", "example.com")
                .is_empty()
        );
        unsafe extern "C" fn release(context: *mut std::ffi::c_void) {
            let compiled = unsafe { Box::from_raw(context.cast::<ContentBlockerString>()) };
            unsafe { rust_content_blocker_free_string(compiled.data, compiled.length) };
        }
        let matcher = Box::new(rust_content_blocker_serialize_matcher(Some(engine_ref)));
        let shared = unsafe {
            rust_content_blocker_create_with_shared_matcher(
                bytes(&bundle),
                bytes(pack),
                0,
                matcher.data,
                matcher.length,
                Box::into_raw(matcher).cast(),
                release,
            )
        };
        assert!(!shared.is_null());
        let shared_ref = unsafe { &*shared };
        assert_eq!(shared_ref.source_provenance, engine_ref.source_provenance);
        for origin in ["https://site.example/", "https://other.example/"] {
            assert_eq!(
                check(shared_ref, "https://ads.example/ad.js", origin, "script", "GET").should_block,
                check(engine_ref, "https://ads.example/ad.js", origin, "script", "GET").should_block,
            );
        }
        unsafe { rust_content_blocker_free(shared) };
        unsafe { rust_content_blocker_free(engine) };

        let procedural_sources = [
            policy_source(
                3,
                PolicySourceKind::CatalogList,
                PolicyTrustTier::Ordinary,
                "example.com#?#.ad:has-text(block)",
            ),
            policy_source(
                4,
                PolicySourceKind::CustomRules,
                PolicyTrustTier::Ordinary,
                "example.com#@?#.ad:has-text(block)",
            ),
        ];
        let procedural_bundle = policy_source_bundle(&procedural_sources);
        let procedural_engine = rust_content_blocker_create_from_source_bundle_with_resource_pack_debug_and_tags(
            bytes(&procedural_bundle),
            bytes(pack),
            false,
            0,
        );
        assert!(!procedural_engine.is_null());
        let procedural_engine_ref = unsafe { &*procedural_engine };
        assert!(
            procedural_engine_ref
                .procedural_filters
                .filters_for_host("example.com", "example.com")
                .is_empty()
        );
        unsafe { rust_content_blocker_free(procedural_engine) };

        // A raw rule that happens to begin with LBPS still goes through the raw parser.
        let raw = rust_content_blocker_create_with_debug(bytes(b"LBPS||ads.example^"), false);
        assert!(!raw.is_null());
        let raw_ref = unsafe { &*raw };
        assert_eq!(
            check(
                raw_ref,
                "https://ads.example/ad.js",
                "https://other.example/",
                "script",
                "GET"
            )
            .should_block,
            0
        );
        unsafe { rust_content_blocker_free(raw) };
    }

    #[test]
    fn compiled_rules_retain_network_and_cosmetic_filters() {
        unsafe extern "C" fn release(context: *mut std::ffi::c_void) {
            let compiled = unsafe { Box::from_raw(context.cast::<ContentBlockerString>()) };
            unsafe { rust_content_blocker_free_string(compiled.data, compiled.length) };
        }
        let compiled = Box::new(rust_content_blocker_compile(bytes(
            b"||ads.example^\nexample.com##.banner\n",
        )));
        assert!(!compiled.data.is_null());
        let raw =
            unsafe { rust_content_blocker_create(compiled.data, compiled.length, Box::into_raw(compiled).cast(), release) };
        assert!(!raw.is_null());
        let engine = unsafe { raw.as_ref() };
        assert!(rust_content_blocker_matches_with_method(
            engine,
            bytes(b"https://ads.example/script.js"),
            bytes(b"https://example.com/"),
            bytes(b"script"),
            bytes(b"GET")
        ));
        let css = rust_content_blocker_cosmetic_css(engine, bytes(b"https://example.com/"), bytes(b""), bytes(b""), false);
        assert!(!css.data.is_null());
        let text = unsafe { std::slice::from_raw_parts(css.data, css.length) };
        assert!(std::str::from_utf8(text).unwrap().contains(".banner"));
        unsafe {
            rust_content_blocker_free_string(css.data, css.length);
            rust_content_blocker_free(raw);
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

    fn packaged_scriptlet_resources() -> Vec<Resource> {
        let pack: serde_json::Value = serde_json::from_slice(include_bytes!(
            "../../../../Base/res/ladybird/content-blocking/scriptlet-resources.json"
        ))
        .unwrap();
        serde_json::from_value(pack["resources"].clone()).unwrap()
    }

    fn packaged_scriptlet_pack() -> Vec<u8> {
        resource_pack(packaged_scriptlet_resources())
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
            procedural_filters: procedural::ProceduralFilters::from_rules(rules),
            source_provenance: Vec::new(),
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

    fn ffi_csp_policy_vec(value: &ContentBlockerString) -> Vec<String> {
        let serialized = ffi_string(value);
        serde_json::from_str(&serialized).expect("CSP FFI returns a JSON policy list")
    }

    fn ffi_csp_policies(value: &ContentBlockerString) -> String {
        ffi_csp_policy_vec(value).join("\n")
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
        assert_eq!(decision.matched_filter, 1);
        assert_eq!(decision.matched_exception, 1);
        assert_eq!(decision.has_redirect, 0);
        assert_eq!(decision.has_rewrite, 0);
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
        assert_eq!(decision.matched_filter, 1);
        assert_eq!(decision.matched_exception, 0);
        unsafe { rust_content_blocker_free_decision(decision) };
        assert!(rust_content_blocker_matches(
            Some(&important),
            bytes(b"https://ads.example/ad.js"),
            bytes(b"https://page.example/"),
            bytes(b"script"),
        ));
    }

    #[test]
    fn padded_script_rules_keep_source_destination_and_resource_constraints() {
        let blocker = engine(
            "://*/*/*/*.js|$script,3p,to=~net|~trusted.test,_____,from=fandom.com|example.org",
            false,
        );
        let page = "https://revelationspace.fandom.com/wiki/Conjoiners";
        let loader = "https://ruin.reliablecandle.com/a/b/c/loader.js";
        let blocked = |url, source, kind| check(&blocker, url, source, kind, "GET").should_block != 0;
        assert!(blocked(loader, page, "script"));
        assert!(!blocked(loader, page, "image"));
        assert!(!blocked(loader, "https://unrelated.test/", "script"));
        assert!(!blocked("https://cdn.trusted.test/a/b/c/loader.js", page, "script"));
        assert!(!blocked("https://cdn.fandom.com/a/b/c/loader.js", page, "script"));
        for invalid in ["~_", "__=value", "_unknown"] {
            let invalid = engine(&format!("loader.js$script,{invalid}"), false);
            assert_eq!(check(&invalid, loader, page, "script", "GET").should_block, 0);
        }
    }

    #[test]
    fn denyallow_uses_destination_host_while_domain_and_from_use_source_host() {
        let blocker = engine(
            "ad.js$domain=publisher.test,denyallow=trusted.test|cdn.publisher.test",
            false,
        );
        assert!(
            check(
                &blocker,
                "https://ads.test/ad.js",
                "https://publisher.test/page",
                "xhr",
                "GET"
            )
            .should_block
                != 0
        );
        assert!(
            check(
                &blocker,
                "https://ads.test/ad.js",
                "https://sub.publisher.test/page",
                "xhr",
                "GET"
            )
            .should_block
                != 0
        );
        assert!(
            check(
                &blocker,
                "https://ads.test/ad.js",
                "https://other.test/page",
                "xhr",
                "GET"
            )
            .should_block
                == 0
        );
        assert!(
            check(
                &blocker,
                "https://trusted.test/ad.js",
                "https://publisher.test/page",
                "xhr",
                "GET"
            )
            .should_block
                == 0
        );
        assert!(
            check(
                &blocker,
                "https://sub.trusted.test/ad.js",
                "https://publisher.test/page",
                "xhr",
                "GET"
            )
            .should_block
                == 0
        );
        assert!(
            check(
                &blocker,
                "https://x.cdn.publisher.test/ad.js",
                "https://publisher.test/page",
                "xhr",
                "GET"
            )
            .should_block
                == 0
        );
        assert!(
            check(
                &blocker,
                "https://nottrusted.test/ad.js",
                "https://publisher.test/page",
                "xhr",
                "GET"
            )
            .should_block
                != 0
        );
    }

    #[test]
    fn denyallow_composes_with_to_and_exception_important_precedence() {
        let existing_to = engine("ad.js$domain=publisher.test,to=ads.test", false);
        assert!(
            check(
                &existing_to,
                "https://ads.test/ad.js",
                "https://publisher.test/page",
                "xhr",
                "GET"
            )
            .should_block
                != 0
        );
        let combined = engine(
            "ad.js$domain=publisher.test,to=ads.test|trusted.test,denyallow=trusted.test",
            false,
        );
        assert!(
            check(
                &combined,
                "https://ads.test/ad.js",
                "https://publisher.test/page",
                "xhr",
                "GET"
            )
            .should_block
                != 0
        );
        assert!(
            check(
                &combined,
                "https://trusted.test/ad.js",
                "https://publisher.test/page",
                "xhr",
                "GET"
            )
            .should_block
                == 0
        );
        assert!(
            check(
                &combined,
                "https://else.test/ad.js",
                "https://publisher.test/page",
                "xhr",
                "GET"
            )
            .should_block
                == 0
        );
        assert!(
            check(
                &combined,
                "https://ads.test/ad.js",
                "https://other.test/page",
                "xhr",
                "GET"
            )
            .should_block
                == 0
        );

        let mixed = engine(
            "ad.js$domain=publisher.test,to=ads.test|trusted.test|blocked.test,denyallow=trusted.test|blocked.test",
            false,
        );
        assert!(
            check(
                &mixed,
                "https://ads.test/ad.js",
                "https://publisher.test/page",
                "xhr",
                "GET"
            )
            .should_block
                != 0
        );
        assert!(
            check(
                &mixed,
                "https://sub.blocked.test/ad.js",
                "https://publisher.test/page",
                "xhr",
                "GET"
            )
            .should_block
                == 0
        );

        let precedence = engine(
            "ad.js$domain=publisher.test,to=ads.test|trusted.test,denyallow=trusted.test,important\n@@ad.js",
            false,
        );
        assert!(
            check(
                &precedence,
                "https://ads.test/ad.js",
                "https://publisher.test/page",
                "xhr",
                "GET"
            )
            .should_block
                != 0
        );
        assert!(
            check(
                &precedence,
                "https://trusted.test/ad.js",
                "https://publisher.test/page",
                "xhr",
                "GET"
            )
            .should_block
                == 0
        );
    }

    #[test]
    fn from_alias_scopes_combined_destination_modifiers() {
        let blocker = engine(
            "ad.js$from=publisher.test,to=ads.test|trusted.test,denyallow=trusted.test",
            false,
        );
        assert!(
            check(
                &blocker,
                "https://ads.test/ad.js",
                "https://publisher.test/page",
                "xhr",
                "GET"
            )
            .should_block
                != 0
        );
        assert!(
            check(
                &blocker,
                "https://trusted.test/ad.js",
                "https://publisher.test/page",
                "xhr",
                "GET"
            )
            .should_block
                == 0
        );
        assert!(
            check(
                &blocker,
                "https://ads.test/ad.js",
                "https://elsewhere.test/page",
                "xhr",
                "GET"
            )
            .should_block
                == 0
        );
    }

    #[test]
    fn denyallow_matches_canonical_idn_and_ip_destinations() {
        let blocker = engine(
            "ad.js$domain=publisher.test,denyallow=bücher.test|192.0.2.1|[2001:db8::1]",
            false,
        );
        for destination in [
            "https://bücher.test/ad.js",
            "https://192.0.2.1/ad.js",
            "https://[2001:db8::1]/ad.js",
        ] {
            assert_eq!(
                check(&blocker, destination, "https://publisher.test/page", "xhr", "GET").should_block,
                0,
                "{destination}"
            );
        }
        assert_ne!(
            check(
                &blocker,
                "https://ads.test/ad.js",
                "https://publisher.test/page",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
    }

    #[test]
    fn source_domain_unsupported_negative_terms_fail_closed() {
        for rule in [
            "ad.js$from=publisher.test|~/ads/",
            "ad.js$domain=publisher.test|~",
            "ad.js$domain=publisher.test||other.test",
            "ad.js$domain=publisher.test|~bad..test",
            "ad.js$domain=publisher.test|~foo**.*",
            "ad.js$domain=/ads/",
        ] {
            let blocker = engine(rule, false);
            assert_eq!(
                check(
                    &blocker,
                    "https://ads.test/ad.js",
                    "https://publisher.test/page",
                    "xhr",
                    "GET"
                )
                .should_block,
                0,
                "unsafe rule unexpectedly applied: {rule}"
            );
        }

        let valid = engine("ad.js$domain=publisher.test|~blocked.test", false);
        assert_ne!(
            check(
                &valid,
                "https://ads.test/ad.js",
                "https://publisher.test/page",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        assert_eq!(
            check(
                &valid,
                "https://ads.test/ad.js",
                "https://sub.blocked.test/page",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
    }

    #[test]
    fn source_domain_positive_unsupported_terms_do_not_remove_literal_scope() {
        let blocker = engine("ad.js$domain=publisher.test|/ads/", false);
        assert_ne!(
            check(
                &blocker,
                "https://ads.test/ad.js",
                "https://publisher.test/page",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        assert_eq!(
            check(
                &blocker,
                "https://ads.test/ad.js",
                "https://sub.gmx.example/page",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        assert_eq!(
            check(
                &blocker,
                "https://ads.test/ad.js",
                "https://ads.example/page",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
    }

    #[test]
    fn source_entity_matches_psl_entities_and_parent_suffixes() {
        let parent_entity = engine("ad.js$domain=example.*", false);
        for source in [
            "https://example.com/page",
            "https://www.example.com/page",
            "https://a.www.example.com/page",
        ] {
            assert_ne!(
                check(&parent_entity, "https://ads.test/ad.js", source, "xhr", "GET").should_block,
                0,
                "{source}"
            );
        }
        assert_eq!(
            check(
                &parent_entity,
                "https://ads.test/ad.js",
                "https://notexample.com/page",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        assert_eq!(
            check(
                &parent_entity,
                "https://ads.test/ad.js",
                "https://other.test/page",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );

        let specific_entity = engine("ad.js$domain=www.example.*", false);
        assert_eq!(
            check(
                &specific_entity,
                "https://ads.test/ad.js",
                "https://example.com/page",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        assert_ne!(
            check(
                &specific_entity,
                "https://ads.test/ad.js",
                "https://www.example.com/page",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        assert_ne!(
            check(
                &specific_entity,
                "https://ads.test/ad.js",
                "https://a.www.example.com/page",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        assert_eq!(
            check(
                &specific_entity,
                "https://ads.test/ad.js",
                "https://cdn.example.com/page",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );

        let public_suffix = engine("ad.js$domain=b.*", false);
        assert_ne!(
            check(
                &public_suffix,
                "https://ads.test/ad.js",
                "https://a.b.co.uk/page",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        assert_eq!(
            check(
                &public_suffix,
                "https://ads.test/ad.js",
                "https://a.co.uk/page",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
    }

    #[test]
    fn source_entity_mixed_lists_negation_and_missing_source_are_fail_closed() {
        let mixed = engine(
            "ad.js$domain=publisher.test|example.*|~blocked.publisher.test|~www.excluded.example.*",
            false,
        );
        assert_ne!(
            check(
                &mixed,
                "https://ads.test/ad.js",
                "https://publisher.test/page",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        assert_ne!(
            check(
                &mixed,
                "https://ads.test/ad.js",
                "https://www.example.com/page",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        assert_eq!(
            check(
                &mixed,
                "https://ads.test/ad.js",
                "https://sub.blocked.publisher.test/page",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        assert_eq!(
            check(
                &mixed,
                "https://ads.test/ad.js",
                "https://a.www.excluded.example.com/page",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        assert_eq!(
            check(
                &mixed,
                "https://ads.test/ad.js",
                "https://other.test/page",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );

        let negative = engine("ad.js$domain=~example.*", false);
        assert_ne!(
            check(&negative, "https://ads.test/ad.js", "about:blank", "xhr", "GET").should_block,
            0
        );
        assert_ne!(
            check(&negative, "https://ads.test/ad.js", "data:text/plain,hi", "xhr", "GET").should_block,
            0
        );
        assert_eq!(
            check(
                &negative,
                "https://ads.test/ad.js",
                "https://www.example.com/page",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );

        let ipv4 = engine("ad.js$domain=127.*", false);
        assert_ne!(
            check(&ipv4, "https://ads.test/ad.js", "https://127.0.0.1/page", "xhr", "GET").should_block,
            0
        );
        assert_eq!(
            check(&ipv4, "https://ads.test/ad.js", "https://192.0.2.1/page", "xhr", "GET").should_block,
            0
        );
        let ipv6 = engine("ad.js$domain=2001.*", false);
        assert_eq!(
            check(
                &ipv6,
                "https://ads.test/ad.js",
                "https://[2001:db8::1]/page",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
    }

    #[test]
    fn source_entity_serialization_and_badfilter_identity_are_preserved() {
        let blocker = engine(
            "ad.js$domain=example.*\n\
             ad.js$domain=publisher.test\n\
             ad.js$domain=example.*,badfilter",
            false,
        );
        assert_eq!(
            check(&blocker, "https://ads.test/ad.js", "https://example.com/", "xhr", "GET").should_block,
            0
        );
        assert_ne!(
            check(
                &blocker,
                "https://ads.test/ad.js",
                "https://publisher.test/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        let serialized = blocker.engine.serialize();
        assert_eq!(serialized[4], 21);
        let mut restored = adblock::engine::Engine::default();
        restored.deserialize(&serialized).unwrap();
        let mut round_trip = ContentBlockerEngine {
            engine: restored,
            generic_selector_list_rules: GenericSelectorListRules::default(),
            procedural_filters: procedural::ProceduralFilters::default(),
            source_provenance: Vec::new(),
            debug: false,
        };
        assert_eq!(
            check(
                &round_trip,
                "https://ads.test/ad.js",
                "https://example.com/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        assert_ne!(
            check(
                &round_trip,
                "https://ads.test/ad.js",
                "https://publisher.test/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        let mut old_version = serialized;
        old_version[4] = 10;
        assert!(round_trip.engine.deserialize(&old_version).is_err());
    }

    #[test]
    fn strict_party_uses_exact_normalized_host_and_conjoins_with_party() {
        use adblock::filters::network::{NetworkFilter, NetworkFilterError};

        for accepted in [
            "||ads.example^$strict1p",
            "||ads.example^$strict3p",
            "||ads.example^$strict-first-party",
            "||ads.example^$strict-third-party",
        ] {
            assert!(
                NetworkFilter::parse(accepted, false, Default::default()).is_ok(),
                "{accepted}"
            );
        }
        for unsupported in [
            "||ads.example^$~strict1p",
            "||ads.example^$strict1p=",
            "||ads.example^$strict3p=",
            "||ads.example^$strict-first-party=",
            "||ads.example^$strict-third-party=",
            "||ads.example^$strict3p=value",
            "||ads.example^$strict-first-party=value",
            "||ads.example^$strict-third-party=value",
        ] {
            assert_eq!(
                NetworkFilter::parse(unsupported, false, Default::default()).unwrap_err(),
                if unsupported.starts_with("||ads.example^$~") {
                    NetworkFilterError::NegatedStrictParty
                } else {
                    NetworkFilterError::StrictPartyValueUnsupported
                },
                "{unsupported}"
            );
        }

        let strict1p = engine("||ads.example^$strict1p", false);
        assert_ne!(
            check(
                &strict1p,
                "https://ads.example/ad",
                "http://ads.example:8080/page",
                "script",
                "GET"
            )
            .should_block,
            0
        );
        assert_eq!(
            check(
                &strict1p,
                "https://ads.example/ad",
                "https://sub.ads.example/page",
                "script",
                "GET"
            )
            .should_block,
            0
        );
        assert_eq!(
            check(
                &strict1p,
                "https://ads.example/ad",
                "data:text/plain,opaque",
                "script",
                "GET"
            )
            .should_block,
            0
        );
        assert_eq!(
            check(&strict1p, "https://ads.example/ad", "", "script", "GET").should_block,
            0
        );

        let strict3p = engine("||cdn.example.com^$strict3p", false);
        assert_ne!(
            check(
                &strict3p,
                "https://cdn.example.com/ad",
                "https://example.com/page",
                "script",
                "GET"
            )
            .should_block,
            0
        );
        assert_eq!(
            check(
                &strict3p,
                "https://cdn.example.com/ad",
                "https://cdn.example.com:8080/page",
                "script",
                "GET"
            )
            .should_block,
            0
        );
        assert_eq!(
            check(
                &strict3p,
                "https://xn--bcher-kva.example/ad",
                "https://bücher.example/page",
                "script",
                "GET"
            )
            .should_block,
            0
        );
        let normalized_idn = engine("||xn--bcher-kva.example^$strict1p", false);
        assert_ne!(
            check(
                &normalized_idn,
                "https://xn--bcher-kva.example/ad",
                "https://bücher.example/page",
                "script",
                "GET"
            )
            .should_block,
            0
        );
        let strict3p_any = engine("ad.js$strict3p", false);
        assert_ne!(
            check(
                &strict3p_any,
                "https://127.0.0.2/ad.js",
                "https://127.0.0.1/page",
                "script",
                "GET"
            )
            .should_block,
            0
        );
        assert_ne!(
            check(
                &strict3p_any,
                "https://ads.example/ad.js",
                "data:text/plain,opaque",
                "script",
                "GET"
            )
            .should_block,
            0
        );
        assert_ne!(
            check(&strict3p_any, "https://ads.example/ad.js", "", "script", "GET").should_block,
            0
        );

        // Exact host strictness is conjoined with ordinary PSL party matching.
        let first_party_strict3p = engine("||cdn.example.com^$first-party,strict3p", false);
        assert_ne!(
            check(
                &first_party_strict3p,
                "https://cdn.example.com/ad",
                "https://example.com/page",
                "script",
                "GET"
            )
            .should_block,
            0
        );
        assert_eq!(
            check(
                &first_party_strict3p,
                "https://cdn.example.com/ad",
                "https://other.test/page",
                "script",
                "GET"
            )
            .should_block,
            0
        );

        // uBO's strict-party parser toggles the one strict gate: specifying both cancels it.
        let canceled = engine("||ads.example^$strict1p,strict3p", false);
        assert_ne!(
            check(
                &canceled,
                "https://ads.example/ad",
                "https://other.example/page",
                "script",
                "GET"
            )
            .should_block,
            0
        );
        let aliases = engine("||ads.example^$strict-first-party", false);
        assert_ne!(
            check(
                &aliases,
                "https://ads.example/ad",
                "https://ads.example:9/page",
                "script",
                "GET"
            )
            .should_block,
            0
        );
    }

    #[test]
    fn strict_party_preserves_exception_important_badfilter_and_serialization() {
        let exception = engine("||ads.example^$strict3p\n@@||ads.example^$strict3p", false);
        let excepted = check(
            &exception,
            "https://ads.example/ad",
            "https://other.example/page",
            "script",
            "GET",
        );
        assert_eq!(excepted.should_block, 0);
        assert_eq!(excepted.matched_exception, 1);
        unsafe { rust_content_blocker_free_decision(excepted) };

        let important = engine("||ads.example^$strict3p,important\n@@||ads.example^$strict3p", false);
        let blocked = check(
            &important,
            "https://ads.example/ad",
            "https://other.example/page",
            "script",
            "GET",
        );
        assert_eq!(blocked.should_block, 1);
        assert_eq!(blocked.important, 1);
        unsafe { rust_content_blocker_free_decision(blocked) };

        let badfiltered = engine("||ads.example^$strict3p\n||ads.example^$strict3p,badfilter", false);
        assert_eq!(
            check(
                &badfiltered,
                "https://ads.example/ad",
                "https://other.example/page",
                "script",
                "GET"
            )
            .should_block,
            0
        );

        let serialized = engine("||ads.example^$strict3p", false).engine.serialize();
        assert_eq!(serialized[4], 21);
        let mut restored = adblock::engine::Engine::default();
        restored.deserialize(&serialized).unwrap();
        let round_trip = ContentBlockerEngine {
            engine: restored,
            generic_selector_list_rules: GenericSelectorListRules::default(),
            procedural_filters: procedural::ProceduralFilters::default(),
            source_provenance: Vec::new(),
            debug: false,
        };
        assert_ne!(
            check(
                &round_trip,
                "https://ads.example/ad",
                "https://other.example/page",
                "script",
                "GET"
            )
            .should_block,
            0
        );
    }

    #[test]
    fn pinned_psl_is_shared_by_party_entity_and_standard_cosmetic_matching() {
        let third_party_only = engine("ad.js$third-party", false);
        let first_party_only = engine("ad.js$first-party", false);

        // uBO's pinned PSL treats these as third-party; the prior addr snapshot
        // treated the first two as first-party and the last as third-party.
        for (source, destination) in [
            ("https://x.torlock2.book.online/", "https://cdn.book.online/ad.js"),
            (
                "https://x.tenant.aivencloud.com/",
                "https://y.tenant.aivencloud.com/ad.js",
            ),
        ] {
            assert_ne!(
                check(&third_party_only, destination, source, "xhr", "GET").should_block,
                0,
                "{source} -> {destination}"
            );
            assert_eq!(
                check(&first_party_only, destination, source, "xhr", "GET").should_block,
                0,
                "{source} -> {destination}"
            );
        }

        // The PSL snapshot includes api.stdlib.com where addr did not; this
        // pair therefore resolves first-party under the unified source.
        let source = "https://x.api.stdlib.com/";
        let destination = "https://y.api.stdlib.com/ad.js";
        assert_eq!(
            check(&third_party_only, destination, source, "xhr", "GET").should_block,
            0
        );
        assert_ne!(
            check(&first_party_only, destination, source, "xhr", "GET").should_block,
            0
        );

        // Stable controls on ordinary ICANN and private suffix entries.
        assert_eq!(
            check(
                &third_party_only,
                "https://b.shop.co.uk/ad.js",
                "https://a.shop.co.uk/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        assert_ne!(
            check(
                &third_party_only,
                "https://b.blogspot.com/ad.js",
                "https://a.blogspot.com/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        assert_eq!(
            check(
                &third_party_only,
                "https://y.foo.bar/ad.js",
                "https://x.foo.bar/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        assert_eq!(
            check(
                &third_party_only,
                "https://x.bücher.de/ad.js",
                "https://www.bücher.de/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );

        // Entity filters and standard cosmetic hostname/entity lookup flow
        // through the same resolver used for third-party classification.
        let entity = engine("ad.js$domain=torlock2.*", false);
        assert_ne!(
            check(
                &entity,
                "https://ads.test/ad.js",
                "https://x.torlock2.book.online/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        assert_eq!(
            check(
                &entity,
                "https://ads.test/ad.js",
                "https://x.book.online/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        let exception_entity = engine("ad.js$domain=www.*", false);
        assert_ne!(
            check(
                &exception_entity,
                "https://ads.test/ad.js",
                "https://x.www.ck/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        assert_eq!(
            check(
                &exception_entity,
                "https://ads.test/ad.js",
                "https://x.ck/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );

        let cosmetic = adblock::engine::Engine::new_with_list_text("torlock2.*##.entity-selector");
        assert!(
            cosmetic
                .url_cosmetic_resources("https://x.torlock2.book.online/")
                .hide_selectors
                .contains(".entity-selector")
        );
        assert!(
            !cosmetic
                .url_cosmetic_resources("https://x.book.online/")
                .hide_selectors
                .contains(".entity-selector")
        );
        let exception_cosmetic = adblock::engine::Engine::new_with_list_text("www.*##.exception-entity-selector");
        assert!(
            exception_cosmetic
                .url_cosmetic_resources("https://x.www.ck/")
                .hide_selectors
                .contains(".exception-entity-selector")
        );
        assert!(
            !exception_cosmetic
                .url_cosmetic_resources("https://x.ck/")
                .hide_selectors
                .contains(".exception-entity-selector")
        );

        let serialized = entity.engine.serialize();
        let mut restored = adblock::engine::Engine::default();
        restored.deserialize(&serialized).unwrap();
        let restored = ContentBlockerEngine {
            engine: restored,
            generic_selector_list_rules: GenericSelectorListRules::default(),
            procedural_filters: procedural::ProceduralFilters::default(),
            source_provenance: Vec::new(),
            debug: false,
        };
        assert_ne!(
            check(
                &restored,
                "https://ads.test/ad.js",
                "https://x.torlock2.book.online/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        assert_eq!(
            check(
                &restored,
                "https://ads.test/ad.js",
                "https://x.book.online/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        // The resolver snapshot is compiled into the binary, not serialized
        // with filter state, so deserialized engines use the same decisions.
        assert_ne!(
            check(
                &restored,
                "https://cdn.book.online/ad.js",
                "https://x.torlock2.book.online/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
    }

    #[test]
    fn psl_wildcard_and_exception_have_distinct_entity_results() {
        // `*.ck` makes foo.ck a public suffix, so the registrable-domain
        // label in x.foo.ck is x. This directly exercises the wildcard rule.
        let wildcard_entity = engine("ad.js$domain=x.*", false);
        assert_ne!(
            check(
                &wildcard_entity,
                "https://ads.test/ad.js",
                "https://x.foo.ck/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        assert_eq!(
            check(
                &wildcard_entity,
                "https://ads.test/ad.js",
                "https://x.www.ck/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );

        // `!www.ck` overrides `*.ck`: www.ck is registrable, so the entity is
        // www rather than x. This proves exception precedence directly.
        let exception_entity = engine("ad.js$domain=www.*", false);
        assert_ne!(
            check(
                &exception_entity,
                "https://ads.test/ad.js",
                "https://x.www.ck/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        assert_eq!(
            check(
                &exception_entity,
                "https://ads.test/ad.js",
                "https://x.foo.ck/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
    }

    #[test]
    fn denyallow_rejects_unsupported_modifier_shapes() {
        for rule in [
            "ad.js$denyallow=trusted.test",
            "ad.js$domain=site.test,denyallow=",
            "ad.js$domain=site.test,denyallow=~trusted.test",
            "ad.js$domain=site.test,denyallow=.trusted.test",
            "ad.js$domain=site.test,denyallow=trusted.test.",
            "ad.js$domain=site.test,denyallow=*.trusted.test",
            "ad.js$domain=site.test,~denyallow=trusted.test",
            "ad.js$domain=site.test,denyallow=trusted.test,denyallow=blocked.test",
        ] {
            let blocker = engine(rule, false);
            assert_eq!(
                check(&blocker, "https://ads.test/ad.js", "https://site.test/", "xhr", "GET").should_block,
                0,
                "unexpectedly accepted {rule}"
            );
        }
    }

    #[test]
    fn to_matches_destination_hosts_and_keeps_source_domain_separate() {
        let blocker = engine("ad.js$to=ads.test|cdn.test", false);
        for destination in [
            "https://ads.test/ad.js",
            "https://sub.ads.test/ad.js",
            "https://cdn.test/ad.js",
        ] {
            assert_ne!(
                check(&blocker, destination, "https://any-source.test/", "xhr", "GET").should_block,
                0,
                "{destination}"
            );
        }
        for destination in ["https://notads.test/ad.js", "https://else.test/ad.js"] {
            assert_eq!(
                check(&blocker, destination, "https://any-source.test/", "xhr", "GET").should_block,
                0,
                "{destination}"
            );
        }

        let source_and_destination = engine("ad.js$domain=publisher.test,to=ads.test", false);
        assert_ne!(
            check(
                &source_and_destination,
                "https://ads.test/ad.js",
                "https://sub.publisher.test/page",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        assert_eq!(
            check(
                &source_and_destination,
                "https://other.test/ad.js",
                "https://publisher.test/page",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        assert_eq!(
            check(
                &source_and_destination,
                "https://ads.test/ad.js",
                "https://other-source.test/page",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
    }

    #[test]
    fn to_negated_and_mixed_entries_exclude_destination_suffixes() {
        let negative = engine("ad.js$to=~trusted.test|~cdn.test", false);
        assert_ne!(
            check(
                &negative,
                "https://ads.test/ad.js",
                "https://source.test/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        assert_eq!(
            check(
                &negative,
                "https://trusted.test/ad.js",
                "https://source.test/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        assert_eq!(
            check(
                &negative,
                "https://sub.cdn.test/ad.js",
                "https://source.test/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        assert_ne!(
            check(
                &negative,
                "https://nottrusted.test/ad.js",
                "https://source.test/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );

        let mixed = engine("ad.js$to=ads.test|~trusted.test", false);
        assert_ne!(
            check(
                &mixed,
                "https://sub.ads.test/ad.js",
                "https://source.test/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        assert_eq!(
            check(
                &mixed,
                "https://trusted.test/ad.js",
                "https://source.test/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        assert_eq!(
            check(&mixed, "https://else.test/ad.js", "https://source.test/", "xhr", "GET").should_block,
            0
        );
        assert_eq!(
            check(
                &mixed,
                "https://notads.test/ad.js",
                "https://source.test/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
    }

    #[test]
    fn to_canonicalizes_idn_and_exact_ip_hosts() {
        let blocker = engine("ad.js$to=bücher.test|192.0.2.1|[2001:db8::1]", false);
        assert_ne!(
            check(
                &blocker,
                "https://xn--bcher-kva.test/ad.js",
                "https://source.test/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        assert_ne!(
            check(
                &blocker,
                "https://192.0.2.1/ad.js",
                "https://source.test/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        assert_eq!(
            check(
                &blocker,
                "https://192.0.2.10/ad.js",
                "https://source.test/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        assert_ne!(
            check(
                &blocker,
                "https://[2001:db8::1]/ad.js",
                "https://source.test/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        assert_eq!(
            check(
                &blocker,
                "https://[2001:db8::10]/ad.js",
                "https://source.test/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
    }

    #[test]
    fn to_obeys_exception_and_important_precedence_only_when_destination_matches() {
        let ordinary = engine("ad.js$to=ads.test\n@@ad.js$to=ads.test", false);
        assert_eq!(
            check(
                &ordinary,
                "https://ads.test/ad.js",
                "https://source.test/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        assert_eq!(
            check(
                &ordinary,
                "https://else.test/ad.js",
                "https://source.test/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );

        let important = engine("ad.js$to=ads.test,important\n@@ad.js$to=ads.test", false);
        assert_ne!(
            check(
                &important,
                "https://ads.test/ad.js",
                "https://source.test/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        assert_eq!(
            check(
                &important,
                "https://else.test/ad.js",
                "https://source.test/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
    }

    #[test]
    fn to_rejects_unsupported_shapes() {
        use adblock::filters::network::{NetworkFilter, NetworkFilterError};

        for invalid in [
            "ad.js$~to=ads.test",
            "ad.js$to=",
            "ad.js$to=ads.test|",
            "ad.js$to=.*",
            "ad.js$to=*.ads.*",
            "ad.js$to=ads.*.test",
            "ad.js$to=/ads\\.test/",
            "ad.js$to=[not-ipv6]",
            "ad.js$to=ads.test,to=cdn.test",
        ] {
            assert!(
                NetworkFilter::parse(invalid, false, Default::default()).is_err(),
                "accepted {invalid}"
            );
        }
        assert_eq!(
            NetworkFilter::parse("ad.js$~to=ads.test", false, Default::default()).unwrap_err(),
            NetworkFilterError::NegatedTo
        );

        for rule in [
            "ad.js$~to=ads.test",
            "ad.js$to=",
            "ad.js$to=ads.test|",
            "ad.js$to=|ads.test",
            "ad.js$to=.*",
            "ad.js$to=*.ads.*",
            "ad.js$to=ads.*.test",
            "ad.js$to=/ads\\.test/",
            "ad.js$to=.ads.test",
            "ad.js$to=ads.test.",
            "ad.js$to=*.ads.test",
            "ad.js$to=[not-ipv6]",
            "ad.js$to=ads.test,to=cdn.test",
        ] {
            let blocker = engine(rule, false);
            assert_eq!(
                check(&blocker, "https://ads.test/ad.js", "https://source.test/", "xhr", "GET").should_block,
                0,
                "unexpectedly accepted {rule}"
            );
        }
    }

    #[test]
    fn to_entity_matches_destination_psl_suffixes_and_negation() {
        let positive = engine("ad.js$to=example.*", false);
        for destination in [
            "https://example.com/ad.js",
            "https://cdn.example.com/ad.js",
            "https://cdn.example.co.uk/ad.js",
        ] {
            assert_ne!(
                check(&positive, destination, "https://source.test/", "xhr", "GET").should_block,
                0,
                "{destination}"
            );
        }
        assert_eq!(
            check(
                &positive,
                "https://other.test/ad.js",
                "https://source.test/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );

        let negative = engine("ad.js$to=~example.*", false);
        assert_eq!(
            check(
                &negative,
                "https://cdn.example.com/ad.js",
                "https://source.test/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        assert_ne!(
            check(
                &negative,
                "https://other.test/ad.js",
                "https://source.test/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );

        let mixed = engine("ad.js$to=example.*|~cdn.example.com", false);
        assert_ne!(
            check(
                &mixed,
                "https://shop.example.com/ad.js",
                "https://source.test/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        assert_eq!(
            check(
                &mixed,
                "https://cdn.example.com/ad.js",
                "https://source.test/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        assert_eq!(
            check(&mixed, "https://other.test/ad.js", "https://source.test/", "xhr", "GET").should_block,
            0
        );
    }

    #[test]
    fn to_entity_canonicalizes_idn_ip_and_preserves_badfilter_identity() {
        let blocker = engine("ad.js$to=bücher.*|127.*", false);
        assert_ne!(
            check(
                &blocker,
                "https://cdn.bücher.com/ad.js",
                "https://source.test/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        assert_ne!(
            check(
                &blocker,
                "https://127.0.0.1/ad.js",
                "https://source.test/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        assert_eq!(
            check(
                &blocker,
                "https://192.0.2.1/ad.js",
                "https://source.test/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );

        let serialized = blocker.engine.serialize();
        assert_eq!(serialized[4], 21);
        let mut restored = adblock::engine::Engine::default();
        restored.deserialize(&serialized).unwrap();
        let mut restored = ContentBlockerEngine {
            engine: restored,
            generic_selector_list_rules: GenericSelectorListRules::default(),
            procedural_filters: procedural::ProceduralFilters::default(),
            source_provenance: Vec::new(),
            debug: false,
        };
        assert_ne!(
            check(
                &restored,
                "https://cdn.bücher.com/ad.js",
                "https://source.test/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        let mut old_version = serialized;
        old_version[4] = 15;
        assert!(restored.engine.deserialize(&old_version).is_err());

        let badfilter = engine("ad.js$to=bücher.*|127.*\nad.js$to=bücher.*|127.*,badfilter", false);
        assert_eq!(
            check(
                &badfilter,
                "https://cdn.bücher.com/ad.js",
                "https://source.test/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );

        let ordinary =
            adblock::filters::network::NetworkFilter::parse("ad.js$to=example.*", false, Default::default()).unwrap();
        let badfilter =
            adblock::filters::network::NetworkFilter::parse("ad.js$to=example.*", false, Default::default()).unwrap();
        assert_eq!(ordinary.get_id(), badfilter.get_id());
        let literal =
            adblock::filters::network::NetworkFilter::parse("ad.js$to=example.com", false, Default::default()).unwrap();
        assert_ne!(ordinary.get_id(), literal.get_id());

        let blocked_by_badfilter = engine("ad.js$to=example.*\nad.js$to=example.*,badfilter", false);
        assert_eq!(
            check(
                &blocked_by_badfilter,
                "https://example.com/ad.js",
                "https://source.test/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );

        let exception = engine("ad.js$to=example.*\n@@ad.js$to=example.*", false);
        assert_eq!(
            check(
                &exception,
                "https://shop.example.com/ad.js",
                "https://source.test/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        assert_eq!(
            check(
                &exception,
                "https://other.test/ad.js",
                "https://source.test/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );

        let important = engine("ad.js$to=example.*,important\n@@ad.js$to=example.*", false);
        assert_ne!(
            check(
                &important,
                "https://shop.example.com/ad.js",
                "https://source.test/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
        assert_eq!(
            check(
                &important,
                "https://other.test/ad.js",
                "https://source.test/",
                "xhr",
                "GET"
            )
            .should_block,
            0
        );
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
    fn all_standard_http_methods_match_with_upstream_unknown_token_behavior() {
        let destination = "https://ads.example/ad.png";
        let source = "https://site.example/";
        let is_blocked = |blocker: &ContentBlockerEngine, request_method: &str| {
            let decision = check(blocker, destination, source, "image", request_method);
            let blocked = decision.should_block != 0;
            unsafe { rust_content_blocker_free_decision(decision) };
            blocked
        };
        let methods = ["CONNECT", "DELETE", "GET", "HEAD", "OPTIONS", "PATCH", "POST", "PUT"];
        for method in methods {
            let rule_method = method.to_ascii_lowercase();
            let blocker = engine(&format!("||ads.example^$image,method={rule_method}"), false);
            for request_method in methods {
                assert_eq!(
                    is_blocked(&blocker, request_method),
                    request_method == method,
                    "filter method={rule_method}, request method={request_method}"
                );
            }
        }

        let mixed = engine("||ads.example^$image,method=put|unknown", false);
        assert!(is_blocked(&mixed, "PUT"));
        assert!(!is_blocked(&mixed, "GET"));

        let negated = engine("||ads.example^$image,method=~put|~delete", false);
        assert!(!is_blocked(&negated, "PUT"));
        assert!(!is_blocked(&negated, "DELETE"));
        assert!(is_blocked(&negated, "PATCH"));

        // Unknown-only, mutually canceled and malformed empty method sets are
        // rejected rather than becoming an unrestricted blocking filter.
        let unknown_only = engine("||ads.example^$image,method=propfind", false);
        assert!(!is_blocked(&unknown_only, "GET"));
        let canceled = engine("||ads.example^$image,method=get|~get", false);
        assert!(!is_blocked(&canceled, "GET"));
        assert!(!is_blocked(&canceled, "PUT"));
        let all_negated = engine(
            "||ads.example^$image,method=~connect|~delete|~get|~head|~options|~patch|~post|~put",
            false,
        );
        assert!(!is_blocked(&all_negated, "GET"));
        for malformed in ["get||put", "put|", "|put", "~|put"] {
            let blocker = engine(&format!("||ads.example^$image,method={malformed}"), false);
            assert!(!is_blocked(&blocker, "GET"), "accepted method={malformed}");
        }

        let badfilter = engine(
            "||ads.example^$image,method=put\n||ads.example^$image,method=delete,badfilter",
            false,
        );
        assert!(is_blocked(&badfilter, "PUT"));
        assert!(!is_blocked(&badfilter, "DELETE"));
    }

    #[test]
    fn method_masks_survive_serialization_and_old_data_version_is_rejected() {
        let blocker = engine("||ads.example^$image,method=patch", false);
        let serialized = blocker.engine.serialize();
        let mut restored = adblock::engine::Engine::default();
        restored.deserialize(&serialized).unwrap();

        let mut restored_blocker = ContentBlockerEngine {
            engine: restored,
            generic_selector_list_rules: GenericSelectorListRules::default(),
            procedural_filters: procedural::ProceduralFilters::default(),
            source_provenance: Vec::new(),
            debug: false,
        };
        let patch = check(
            &restored_blocker,
            "https://ads.example/ad.png",
            "https://site.example/",
            "image",
            "PATCH",
        );
        assert_eq!(patch.should_block, 1);
        unsafe { rust_content_blocker_free_decision(patch) };
        let put = check(
            &restored_blocker,
            "https://ads.example/ad.png",
            "https://site.example/",
            "image",
            "PUT",
        );
        assert_eq!(put.should_block, 0);
        unsafe { rust_content_blocker_free_decision(put) };

        let mut old_version = serialized;
        old_version[4] = 6;
        assert!(restored_blocker.engine.deserialize(&old_version).is_err());
        old_version[4] = 10;
        assert!(restored_blocker.engine.deserialize(&old_version).is_err());
        old_version[4] = 9;
        assert!(restored_blocker.engine.deserialize(&old_version).is_err());
    }

    #[test]
    fn popup_filters_match_only_popup_request_context_and_keep_static_precedence() {
        let rule = engine("||ads.example^$popup", false);
        let popup = check(&rule, "https://ads.example/ad", "https://site.example/", "popup", "GET");
        assert_eq!(popup.should_block, 1);
        unsafe { rust_content_blocker_free_decision(popup) };
        let image = check(&rule, "https://ads.example/ad", "https://site.example/", "image", "GET");
        assert_eq!(image.should_block, 0);
        unsafe { rust_content_blocker_free_decision(image) };

        let excepted = engine("||ads.example^$popup\n@@||ads.example^$popup", false);
        let exception = check(
            &excepted,
            "https://ads.example/ad",
            "https://site.example/",
            "popup",
            "GET",
        );
        assert_eq!(exception.should_block, 0);
        assert_eq!(exception.matched_exception, 1);
        unsafe { rust_content_blocker_free_decision(exception) };

        let important = engine("||ads.example^$popup,important\n@@||ads.example^$popup", false);
        let important_block = check(
            &important,
            "https://ads.example/ad",
            "https://site.example/",
            "popup",
            "GET",
        );
        assert_eq!(important_block.should_block, 1);
        assert_eq!(important_block.important, 1);
        unsafe { rust_content_blocker_free_decision(important_block) };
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
        assert_eq!(decision.matched_filter, 1);
        assert_eq!(decision.has_rewrite, 1);
        assert_eq!(decision.has_redirect, 0);
        assert_eq!(ffi_string(&decision.rewritten_url), "https://track.example/p?id=1");
        unsafe { rust_content_blocker_free_decision(decision) };

        for (request_url, expected_url) in [
            (
                "https://track.example/p?utm_source&id=1",
                "https://track.example/p?id=1",
            ),
            (
                "https://track.example/p?utm_source=&keep=2&flag#section",
                "https://track.example/p?keep=2&flag#section",
            ),
            (
                "https://track.example/p?utm_source=ad&keep=&flag#section",
                "https://track.example/p?keep=&flag#section",
            ),
        ] {
            let decision = check(&rewrite, request_url, "https://site.example/", "xmlhttprequest", "GET");
            assert_eq!(decision.should_block, 0);
            assert_eq!(decision.has_rewrite, 1);
            assert_eq!(ffi_string(&decision.rewritten_url), expected_url);
            unsafe { rust_content_blocker_free_decision(decision) };
        }

        let unchanged = check(
            &rewrite,
            "https://track.example/p?utm_source=x&keep=2&flag#section",
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(unchanged.should_block, 0);
        assert_eq!(unchanged.has_rewrite, 1);
        assert_eq!(
            ffi_string(&unchanged.rewritten_url),
            "https://track.example/p?keep=2&flag#section"
        );
        unsafe { rust_content_blocker_free_decision(unchanged) };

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
        assert_eq!(decision.has_rewrite, 0);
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
        assert_eq!(decision.has_redirect, 1);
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
        assert_eq!(decision.has_redirect, 1);
        assert_eq!(
            ffi_string(&decision.redirect),
            "data:image/gif;base64,cmVkaXJlY3QtYm9keQ=="
        );
        unsafe { rust_content_blocker_free_decision(decision) };
    }

    #[test]
    fn exact_removeparam_covers_duplicate_raw_keys_encoded_names_and_request_scope() {
        use adblock::filters::network::NetworkFilter;

        let exact = engine("||track.example^$removeparam=utm_source", false);
        let duplicate = check(
            &exact,
            "https://track.example/p?utm_source=one&utm_source&keep=1#frag",
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(duplicate.should_block, 0);
        assert_eq!(duplicate.has_rewrite, 1);
        assert_eq!(
            ffi_string(&duplicate.rewritten_url),
            "https://track.example/p?keep=1#frag"
        );
        unsafe { rust_content_blocker_free_decision(duplicate) };

        // Literal-name matching uses the raw key, matching uBO's `params[i] === name` behavior.
        let encoded = check(
            &exact,
            "https://track.example/p?%75tm_source=ad&keep=1",
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(encoded.should_block, 0);
        assert_eq!(encoded.has_rewrite, 0);
        assert!(ffi_string(&encoded.rewritten_url).is_empty());
        unsafe { rust_content_blocker_free_decision(encoded) };

        let scoped = engine(
            "||track.example^$removeparam=utm_source,method=get,domain=site.example",
            false,
        );
        let matching_scope = check(
            &scoped,
            "https://track.example/p?utm_source=ad&keep=1",
            "https://sub.site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(matching_scope.has_rewrite, 1);
        assert_eq!(
            ffi_string(&matching_scope.rewritten_url),
            "https://track.example/p?keep=1"
        );
        unsafe { rust_content_blocker_free_decision(matching_scope) };

        for (source, method) in [
            ("https://outside.example/", "GET"),
            ("https://sub.site.example/", "POST"),
        ] {
            let out_of_scope = check(
                &scoped,
                "https://track.example/p?utm_source=ad&keep=1",
                source,
                "xmlhttprequest",
                method,
            );
            assert_eq!(out_of_scope.has_rewrite, 0, "source={source}, method={method}");
            assert!(ffi_string(&out_of_scope.rewritten_url).is_empty());
            unsafe { rust_content_blocker_free_decision(out_of_scope) };
        }

        assert!(NetworkFilter::parse("@@||track.example^$removeparam=utm_source", false, Default::default(),).is_ok());
        assert!(NetworkFilter::parse("||track.example^$removeparam", false, Default::default()).is_ok());
        assert!(NetworkFilter::parse("@@||track.example^$removeparam=/utm.*/", false, Default::default(),).is_ok());
        for unsupported in [
            "@@||track.example^$~removeparam=utm_source",
            "@@||track.example^$removeparam=utm_source,important",
        ] {
            assert!(
                NetworkFilter::parse(unsupported, false, Default::default()).is_err(),
                "{unsupported}"
            );
        }
    }

    #[test]
    fn negated_literal_removeparam_preserves_only_raw_name_and_respects_precedence() {
        let remove_except_keep = engine("||track.example^$removeparam=~keep", false);
        let decision = check(
            &remove_except_keep,
            "https://track.example/p?keep=one&drop=two&keep=&%6beep=encoded&=empty#frag",
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(decision.has_rewrite, 1);
        assert_eq!(
            ffi_string(&decision.rewritten_url),
            "https://track.example/p?keep=one&keep=#frag"
        );
        unsafe { rust_content_blocker_free_decision(decision) };

        // A bare tilde means "not the empty key"; it is distinct from the empty
        // removeparam value, which removes every query pair.
        let remove_except_empty_key = engine("||track.example^$removeparam=~", false);
        let empty_key = check(
            &remove_except_empty_key,
            "https://track.example/p?=empty&drop=one",
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(empty_key.has_rewrite, 1);
        assert_eq!(ffi_string(&empty_key.rewritten_url), "https://track.example/p?=empty");
        unsafe { rust_content_blocker_free_decision(empty_key) };

        let no_query = check(
            &remove_except_keep,
            "https://track.example/p#frag",
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(no_query.has_rewrite, 0);
        unsafe { rust_content_blocker_free_decision(no_query) };

        let scoped = engine(
            "||track.example^$removeparam=~keep,method=get,domain=site.example",
            false,
        );
        for (source, method) in [("https://outside.example/", "GET"), ("https://site.example/", "POST")] {
            let out_of_scope = check(
                &scoped,
                "https://track.example/p?keep=1&drop=2",
                source,
                "xmlhttprequest",
                method,
            );
            assert_eq!(out_of_scope.has_rewrite, 0, "source={source}, method={method}");
            unsafe { rust_content_blocker_free_decision(out_of_scope) };
        }

        let matching_exception = engine(
            "||track.example^$removeparam=~keep\n@@||track.example^$removeparam=~keep",
            false,
        );
        let exception = check(
            &matching_exception,
            "https://track.example/p?keep=1&drop=2",
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(exception.has_rewrite, 0);
        unsafe { rust_content_blocker_free_decision(exception) };

        let unrelated_exception = engine(
            "||track.example^$removeparam=~keep\n@@||track.example^$removeparam=keep",
            false,
        );
        let still_negated = check(
            &unrelated_exception,
            "https://track.example/p?keep=1&drop=2",
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(still_negated.has_rewrite, 1);
        assert_eq!(
            ffi_string(&still_negated.rewritten_url),
            "https://track.example/p?keep=1"
        );
        unsafe { rust_content_blocker_free_decision(still_negated) };

        let except_all = engine(
            "||track.example^$removeparam=~keep\n@@||track.example^$removeparam",
            false,
        );
        let exception = check(
            &except_all,
            "https://track.example/p?keep=1&drop=2",
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(exception.has_rewrite, 0);
        unsafe { rust_content_blocker_free_decision(exception) };

        let important = engine(
            "||track.example^$removeparam=~keep,important\n@@||track.example^$removeparam",
            false,
        );
        let important_rewrite = check(
            &important,
            "https://track.example/p?keep=1&drop=2",
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(important_rewrite.has_rewrite, 1);
        assert_eq!(
            ffi_string(&important_rewrite.rewritten_url),
            "https://track.example/p?keep=1"
        );
        unsafe { rust_content_blocker_free_decision(important_rewrite) };

        let positive_and_negative = engine(
            "||track.example^$removeparam=keep\n||track.example^$removeparam=~keep",
            false,
        );
        let remove_all = check(
            &positive_and_negative,
            "https://track.example/p?keep=1&drop=2",
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(remove_all.has_rewrite, 1);
        assert_eq!(ffi_string(&remove_all.rewritten_url), "https://track.example/p");
        unsafe { rust_content_blocker_free_decision(remove_all) };

        let remove_all_and_negative = engine(
            "||track.example^$removeparam\n||track.example^$removeparam=~keep",
            false,
        );
        let remove_everything = check(
            &remove_all_and_negative,
            "https://track.example/p?keep=1&drop=2",
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(remove_everything.has_rewrite, 1);
        assert_eq!(ffi_string(&remove_everything.rewritten_url), "https://track.example/p");
        unsafe { rust_content_blocker_free_decision(remove_everything) };
    }

    #[test]
    fn removeparam_does_not_treat_question_mark_inside_fragment_as_query() {
        for rule in [
            "||track.example^$removeparam=drop",
            "||track.example^$removeparam=~keep",
            "||track.example^$removeparam",
        ] {
            let blocker = engine(rule, false);
            let decision = check(
                &blocker,
                "https://track.example/p#fragment?keep=1&drop=2",
                "https://site.example/",
                "xmlhttprequest",
                "GET",
            );
            assert_eq!(decision.has_rewrite, 0, "rule={rule}");
            assert!(ffi_string(&decision.rewritten_url).is_empty(), "rule={rule}");
            unsafe { rust_content_blocker_free_decision(decision) };
        }
    }

    #[test]
    fn empty_removeparam_removes_all_query_pairs_with_scope_and_precedence() {
        let remove_all = engine("||track.example^$removeparam", false);
        let all_pairs = check(
            &remove_all,
            "https://track.example/p?a=1&flag&empty=#frag",
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(all_pairs.has_rewrite, 1);
        assert_eq!(ffi_string(&all_pairs.rewritten_url), "https://track.example/p#frag");
        unsafe { rust_content_blocker_free_decision(all_pairs) };

        let empty_query = check(
            &remove_all,
            "https://track.example/p?#frag",
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(empty_query.has_rewrite, 0);
        assert!(ffi_string(&empty_query.rewritten_url).is_empty());
        unsafe { rust_content_blocker_free_decision(empty_query) };

        let no_query = check(
            &remove_all,
            "https://track.example/p#frag",
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(no_query.has_rewrite, 0);
        unsafe { rust_content_blocker_free_decision(no_query) };

        let scoped = engine("||track.example^$removeparam,method=get,domain=site.example", false);
        for (source, method) in [("https://outside.example/", "GET"), ("https://site.example/", "POST")] {
            let out_of_scope = check(&scoped, "https://track.example/p?a=1", source, "xmlhttprequest", method);
            assert_eq!(out_of_scope.has_rewrite, 0, "source={source}, method={method}");
            unsafe { rust_content_blocker_free_decision(out_of_scope) };
        }

        let excepted = engine("||track.example^$removeparam\n@@||track.example^$removeparam", false);
        let exception = check(
            &excepted,
            "https://track.example/p?a=1&flag",
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(exception.has_rewrite, 0);
        unsafe { rust_content_blocker_free_decision(exception) };

        let important = engine(
            "||track.example^$removeparam,important\n@@||track.example^$removeparam",
            false,
        );
        let important_rewrite = check(
            &important,
            "https://track.example/p?a=1&flag#frag",
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(important_rewrite.has_rewrite, 1);
        assert_eq!(
            ffi_string(&important_rewrite.rewritten_url),
            "https://track.example/p#frag"
        );
        unsafe { rust_content_blocker_free_decision(important_rewrite) };
    }

    #[test]
    fn bounded_removeparam_regex_matches_raw_key_and_decoded_value() {
        use adblock::filters::network::{NetworkFilter, NetworkFilterError};

        let regex = engine("||track.example^$removeparam=/^utm_[a-z]+=ad.offer$/i", false);
        let parsed = NetworkFilter::parse(
            "||track.example^$removeparam=/^utm_[a-z]+=ad.offer$/i",
            false,
            Default::default(),
        )
        .unwrap();
        assert_eq!(parsed.modifier_option, Some("/^utm_[a-z]+=ad.offer$/i"));
        let decision = check(
            &regex,
            "https://track.example/p?UTM_SOURCE=ad%2Foffer&keep=&flag#section",
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(decision.should_block, 0);
        assert_eq!(decision.has_rewrite, 1);
        assert_eq!(
            ffi_string(&decision.rewritten_url),
            "https://track.example/p?keep=&flag#section"
        );
        unsafe { rust_content_blocker_free_decision(decision) };

        // uBO's regex input keeps the raw parameter name and decodes only the value.
        let raw_key_only = engine("||track.example^$removeparam=/^utm_source=ad$/", false);
        let encoded_key = check(
            &raw_key_only,
            "https://track.example/p?%75tm_source=ad&keep=1",
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(encoded_key.has_rewrite, 0);
        unsafe { rust_content_blocker_free_decision(encoded_key) };

        // Invalid percent-encoded UTF-8 follows the pinned decoder fallback: test the raw value.
        let invalid_utf8 = check(
            &raw_key_only,
            "https://track.example/p?utm_source=ad%FF&keep=1",
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(invalid_utf8.has_rewrite, 0);
        unsafe { rust_content_blocker_free_decision(invalid_utf8) };

        // If any escape is malformed, decodeURIComponent would fail and the entire raw
        // value is used instead of partially decoding the valid prefix.
        let malformed_escape = engine("||track.example^$removeparam=/^k=ad%2Foffer%ZZ$/", false);
        let malformed_value = check(
            &malformed_escape,
            "https://track.example/p?k=ad%2Foffer%ZZ&keep=1",
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(malformed_value.has_rewrite, 1);
        assert_eq!(
            ffi_string(&malformed_value.rewritten_url),
            "https://track.example/p?keep=1"
        );
        unsafe { rust_content_blocker_free_decision(malformed_value) };

        let malformed_utf8 = engine("||track.example^$removeparam=/^k=ad%FF$/", false);
        let raw_fallback = check(
            &malformed_utf8,
            "https://track.example/p?k=ad%FF&keep=1",
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(raw_fallback.has_rewrite, 1);
        assert_eq!(
            ffi_string(&raw_fallback.rewritten_url),
            "https://track.example/p?keep=1"
        );
        unsafe { rust_content_blocker_free_decision(raw_fallback) };

        let plus_is_literal = engine(r"||track.example^$removeparam=/^k=a\+b$/", false);
        let plus_value = check(
            &plus_is_literal,
            "https://track.example/p?k=a+b&keep=1",
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(plus_value.has_rewrite, 1);
        assert_eq!(ffi_string(&plus_value.rewritten_url), "https://track.example/p?keep=1");
        unsafe { rust_content_blocker_free_decision(plus_value) };

        // Rust's Unicode-aware regex mode makes `.` match one decoded Unicode scalar, as in
        // the common JavaScript regex form. Other JavaScript-specific syntax remains unsupported.
        let unicode = engine("||track.example^$removeparam=/^k=.$/", false);
        let unicode_value = check(
            &unicode,
            "https://track.example/p?k=%C3%A9&keep=1",
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(unicode_value.has_rewrite, 1);
        assert_eq!(
            ffi_string(&unicode_value.rewritten_url),
            "https://track.example/p?keep=1"
        );
        unsafe { rust_content_blocker_free_decision(unicode_value) };

        let astral_value = check(
            &unicode,
            "https://track.example/p?k=%F0%9F%98%80&keep=1",
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(astral_value.has_rewrite, 0);
        unsafe { rust_content_blocker_free_decision(astral_value) };

        // Unicode character classes deliberately use Rust regex semantics; these can differ
        // from JavaScript's non-`u` RegExp semantics for BMP characters.
        let unicode_word = engine("||track.example^$removeparam=/^k=\\w$/", false);
        let unicode_word_value = check(
            &unicode_word,
            "https://track.example/p?k=%C3%A9&keep=1",
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(unicode_word_value.has_rewrite, 1);
        unsafe { rust_content_blocker_free_decision(unicode_word_value) };

        let oversized_query = format!("https://track.example/p?utm_source=ad&{}", "x".repeat(16 * 1024));
        let oversized = check(
            &regex,
            &oversized_query,
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(oversized.has_rewrite, 0);
        unsafe { rust_content_blocker_free_decision(oversized) };

        let too_many_pairs = format!(
            "https://track.example/p?utm_source=ad&{}",
            (0..256).map(|_| "k=v").collect::<Vec<_>>().join("&")
        );
        let too_many_pairs = check(
            &regex,
            &too_many_pairs,
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(too_many_pairs.has_rewrite, 0);
        unsafe { rust_content_blocker_free_decision(too_many_pairs) };

        for unsupported in [
            "||track.example^$removeparam=/utm.*/g",
            "||track.example^$removeparam=/utm/a",
            "||track.example^$removeparam=/a/b/",
            "||track.example^$removeparam=//",
            r"||track.example^$removeparam=/(a)\1/",
        ] {
            assert!(
                NetworkFilter::parse(unsupported, false, Default::default()).is_err(),
                "{unsupported}"
            );
        }

        let overlong_pattern = format!("||track.example^$removeparam=/{}/", "a".repeat(129));
        assert_eq!(
            NetworkFilter::parse(&overlong_pattern, false, Default::default()).unwrap_err(),
            NetworkFilterError::RemoveparamRegexUnsupported
        );
        assert!(NetworkFilter::parse("||track.example^$removeparam=utm_source", false, Default::default(),).is_ok());
        for accepted in [
            "||track.example^$removeparam=~utm_source",
            "||track.example^$removeparam=~",
        ] {
            let parsed = NetworkFilter::parse(accepted, false, Default::default()).unwrap();
            assert!(parsed.modifier_option.unwrap().starts_with('~'));
        }
        for accepted in [
            "||track.example^$removeparam=~/utm.*/",
            "||track.example^$removeparam=~/utm.*/i",
        ] {
            assert!(
                NetworkFilter::parse(accepted, false, Default::default()).is_ok(),
                "{accepted}"
            );
        }
        for unsupported in [
            "||track.example^$removeparam=~~utm_source",
            "||track.example^$removeparam=~utm_source|fbclid",
        ] {
            assert!(
                NetworkFilter::parse(unsupported, false, Default::default()).is_err(),
                "{unsupported}"
            );
        }
        assert!(
            NetworkFilter::parse(
                "||track.example^$removeparam=utm_source$not-an-option",
                false,
                Default::default(),
            )
            .is_err()
        );
        assert!(NetworkFilter::parse("||track.example/path$price$image", false, Default::default(),).is_ok());
        assert!(NetworkFilter::parse(r"||track.example/path\$price$image", false, Default::default(),).is_ok());
    }

    #[test]
    fn bounded_removeparam_regex_respects_filter_scope_and_exception_precedence() {
        let scoped = engine(
            "||track.example^$removeparam=/^utm_source=ad$/i,method=get,domain=site.example",
            false,
        );
        let matching = check(
            &scoped,
            "https://track.example/p?UTM_SOURCE=AD&keep=1",
            "https://sub.site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(matching.has_rewrite, 1);
        unsafe { rust_content_blocker_free_decision(matching) };

        for (source, method) in [
            ("https://outside.example/", "GET"),
            ("https://sub.site.example/", "POST"),
        ] {
            let out_of_scope = check(
                &scoped,
                "https://track.example/p?utm_source=ad&keep=1",
                source,
                "xmlhttprequest",
                method,
            );
            assert_eq!(out_of_scope.has_rewrite, 0, "source={source}, method={method}");
            unsafe { rust_content_blocker_free_decision(out_of_scope) };
        }

        let exception = engine(
            "||track.example^$removeparam=/^utm_source=ad$/i\n@@||track.example^$removeparam=/^utm_source=ad$/i\n||track.example^$removeparam=fbclid",
            false,
        );
        let decision = check(
            &exception,
            "https://track.example/p?UTM_SOURCE=AD&fbclid=1&keep=2",
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(decision.has_rewrite, 1);
        assert_eq!(
            ffi_string(&decision.rewritten_url),
            "https://track.example/p?UTM_SOURCE=AD&keep=2"
        );
        unsafe { rust_content_blocker_free_decision(decision) };

        let important = engine(
            "||track.example^$removeparam=/^utm_source=ad$/i,important\n@@||track.example^$removeparam",
            false,
        );
        let decision = check(
            &important,
            "https://track.example/p?UTM_SOURCE=AD&keep=2",
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(decision.has_rewrite, 1);
        assert_eq!(ffi_string(&decision.rewritten_url), "https://track.example/p?keep=2");
        unsafe { rust_content_blocker_free_decision(decision) };
    }

    #[test]
    fn negated_bounded_removeparam_regex_inverts_match_and_preserves_exact_precedence() {
        use adblock::filters::network::NetworkFilter;

        for accepted in [
            "||track.example^$removeparam=~/^utm_source=ad.offer$/",
            "||track.example^$removeparam=~/^utm_source=ad.offer$/i",
        ] {
            assert!(
                NetworkFilter::parse(accepted, false, Default::default()).is_ok(),
                "{accepted}"
            );
        }
        for unsupported in [
            "||track.example^$removeparam=~/",
            "||track.example^$removeparam=~//",
            "||track.example^$removeparam=~/a/b/",
            "||track.example^$removeparam=~/a/g",
            "||track.example^$removeparam=~/a/i/x",
            "||track.example^$removeparam=~~/a/",
            "||track.example^$removeparam=~/a/|b",
        ] {
            assert!(
                NetworkFilter::parse(unsupported, false, Default::default()).is_err(),
                "{unsupported}"
            );
        }
        let too_long = format!("||track.example^$removeparam=~/{}$/", "a".repeat(129));
        assert!(
            NetworkFilter::parse(&too_long, false, Default::default()).is_err(),
            "overlong negated removeparam regex must be rejected"
        );

        let negated = engine("||track.example^$removeparam=~/^utm_source=ad.offer$/i", false);
        let matching_pair_is_retained = check(
            &negated,
            "https://track.example/p?UTM_SOURCE=ad%2Foffer&tracking=1&keep=1",
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(matching_pair_is_retained.has_rewrite, 1);
        assert_eq!(
            ffi_string(&matching_pair_is_retained.rewritten_url),
            "https://track.example/p?UTM_SOURCE=ad%2Foffer"
        );
        unsafe { rust_content_blocker_free_decision(matching_pair_is_retained) };

        let malformed_negated = engine("||track.example^$removeparam=~/^k=ad%2Foffer%ZZ$/", false);
        let malformed_pair_is_retained = check(
            &malformed_negated,
            "https://track.example/p?k=ad%2Foffer%ZZ&keep=1",
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(malformed_pair_is_retained.has_rewrite, 1);
        assert_eq!(
            ffi_string(&malformed_pair_is_retained.rewritten_url),
            "https://track.example/p?k=ad%2Foffer%ZZ"
        );
        unsafe { rust_content_blocker_free_decision(malformed_pair_is_retained) };

        let nonmatching_pair_is_removed = check(
            &negated,
            "https://track.example/p?utm_source=other&keep=1",
            "https://site.example/",
            "xmlhttprequest",
            "POST",
        );
        assert_eq!(nonmatching_pair_is_removed.has_rewrite, 1);
        assert_eq!(
            ffi_string(&nonmatching_pair_is_removed.rewritten_url),
            "https://track.example/p"
        );
        unsafe { rust_content_blocker_free_decision(nonmatching_pair_is_removed) };

        let matching_exception = engine(
            "||track.example^$removeparam=~/^utm_source=ad.offer$/i\n@@||track.example^$removeparam=~/^utm_source=ad.offer$/i",
            false,
        );
        let canceled = check(
            &matching_exception,
            "https://track.example/p?utm_source=other&keep=1",
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(canceled.has_rewrite, 0);
        unsafe { rust_content_blocker_free_decision(canceled) };

        let different_exception = engine(
            "||track.example^$removeparam=~/^utm_source=ad.offer$/i\n@@||track.example^$removeparam=/^utm_source=ad.offer$/i",
            false,
        );
        let still_active = check(
            &different_exception,
            "https://track.example/p?utm_source=other&keep=1",
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(ffi_string(&still_active.rewritten_url), "https://track.example/p");
        unsafe { rust_content_blocker_free_decision(still_active) };

        let important = engine(
            "||track.example^$removeparam=~/^utm_source=ad.offer$/i,important\n@@||track.example^$removeparam",
            false,
        );
        let important_rewrite = check(
            &important,
            "https://track.example/p?utm_source=other&keep=1",
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(ffi_string(&important_rewrite.rewritten_url), "https://track.example/p");
        unsafe { rust_content_blocker_free_decision(important_rewrite) };

        let badfiltered = engine(
            "||track.example^$removeparam=~/^utm_source=ad.offer$/i\n||track.example^$removeparam=~/^utm_source=ad.offer$/i,badfilter",
            false,
        );
        let badfilter_result = check(
            &badfiltered,
            "https://track.example/p?utm_source=other&keep=1",
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(badfilter_result.has_rewrite, 0);
        unsafe { rust_content_blocker_free_decision(badfilter_result) };

        let serialized = negated.engine.serialize();
        assert_eq!(serialized[4], 21);
        let mut old_v17_cache = serialized.clone();
        old_v17_cache[4] = 17;
        assert!(adblock::engine::Engine::default().deserialize(&old_v17_cache).is_err());
        let mut restored = adblock::engine::Engine::default();
        restored.deserialize(&serialized).unwrap();
        let round_trip = ContentBlockerEngine {
            engine: restored,
            generic_selector_list_rules: GenericSelectorListRules::default(),
            procedural_filters: procedural::ProceduralFilters::default(),
            source_provenance: Vec::new(),
            debug: false,
        };
        let round_trip_result = check(
            &round_trip,
            "https://track.example/p?utm_source=other&keep=1",
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(ffi_string(&round_trip_result.rewritten_url), "https://track.example/p");
        unsafe { rust_content_blocker_free_decision(round_trip_result) };
    }

    #[test]
    fn removeparam_many_matching_rules_fail_closed_before_unbounded_collection() {
        let rules = (0..129)
            .map(|index| format!("||track.example^$removeparam=k{index}"))
            .collect::<Vec<_>>()
            .join("\n");
        let engine = engine(&rules, false);
        let query = (0..129)
            .map(|index| format!("k{index}=value"))
            .collect::<Vec<_>>()
            .join("&");
        let request_url = format!("https://track.example/p?{query}");
        let decision = check(&engine, &request_url, "https://site.example/", "xmlhttprequest", "GET");
        assert_eq!(decision.should_block, 0);
        assert_eq!(decision.has_rewrite, 0);
        assert!(ffi_string(&decision.rewritten_url).is_empty());
        unsafe { rust_content_blocker_free_decision(decision) };
    }

    #[test]
    fn removeparam_bounded_collection_deduplicates_multi_domain_bucket_visits() {
        let rules = (0..65)
            .map(|index| format!("||track.example^$removeparam=k{index},domain=example.com|sub.example.com"))
            .collect::<Vec<_>>()
            .join("\n");
        let engine = engine(&rules, false);
        let query = (0..65)
            .map(|index| format!("k{index}=value"))
            .collect::<Vec<_>>()
            .join("&");
        let request_url = format!("https://track.example/p?{query}");
        let decision = check(
            &engine,
            &request_url,
            "https://sub.example.com/page",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(decision.has_rewrite, 1);
        assert_eq!(ffi_string(&decision.rewritten_url), "https://track.example/p");
        unsafe { rust_content_blocker_free_decision(decision) };
    }

    #[test]
    fn removeparam_exceptions_cancel_only_matching_modifier_names() {
        let rules = engine(
            "||track.example^$removeparam=utm_source\n@@||track.example^$removeparam=utm_source\n||track.example^$removeparam=fbclid",
            false,
        );
        let decision = check(
            &rules,
            "https://track.example/p?utm_source=ad&fbclid=1&keep=2",
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(decision.has_rewrite, 1);
        assert_eq!(
            ffi_string(&decision.rewritten_url),
            "https://track.example/p?utm_source=ad&keep=2"
        );
        unsafe { rust_content_blocker_free_decision(decision) };

        let nonmatching_exception = engine(
            "||track.example^$removeparam=utm_source\n@@||track.example^$removeparam=fbclid",
            false,
        );
        let decision = check(
            &nonmatching_exception,
            "https://track.example/p?utm_source=ad&fbclid=1&keep=2",
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(decision.has_rewrite, 1);
        assert_eq!(
            ffi_string(&decision.rewritten_url),
            "https://track.example/p?fbclid=1&keep=2"
        );
        unsafe { rust_content_blocker_free_decision(decision) };

        let scoped = engine(
            "||track.example^$removeparam=utm_source,method=get,domain=site.example\n@@||track.example^$removeparam=utm_source,method=get,domain=site.example\n||track.example^$removeparam=fbclid,method=get,domain=site.example",
            false,
        );
        let scoped_decision = check(
            &scoped,
            "https://track.example/p?utm_source=ad&fbclid=1&keep=2",
            "https://sub.site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(scoped_decision.has_rewrite, 1);
        assert_eq!(
            ffi_string(&scoped_decision.rewritten_url),
            "https://track.example/p?utm_source=ad&keep=2"
        );
        unsafe { rust_content_blocker_free_decision(scoped_decision) };

        for (source, method) in [
            ("https://outside.example/", "GET"),
            ("https://sub.site.example/", "POST"),
        ] {
            let out_of_scope = check(
                &scoped,
                "https://track.example/p?utm_source=ad&fbclid=1&keep=2",
                source,
                "xmlhttprequest",
                method,
            );
            assert_eq!(out_of_scope.has_rewrite, 0, "source={source}, method={method}");
            assert!(ffi_string(&out_of_scope.rewritten_url).is_empty());
            unsafe { rust_content_blocker_free_decision(out_of_scope) };
        }
    }

    #[test]
    fn empty_removeparam_exception_cancels_normal_but_not_important_rules() {
        let rules = engine(
            "||track.example^$removeparam=utm_source\n@@||track.example^$removeparam",
            false,
        );
        let decision = check(
            &rules,
            "https://track.example/p?utm_source=ad&keep=2",
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(decision.has_rewrite, 0);
        assert!(ffi_string(&decision.rewritten_url).is_empty());
        unsafe { rust_content_blocker_free_decision(decision) };

        let exception_without_normal_rule = engine("@@||track.example^$removeparam", false);
        let decision = check(
            &exception_without_normal_rule,
            "https://track.example/p?utm_source=ad&keep=2",
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(decision.has_rewrite, 0);
        unsafe { rust_content_blocker_free_decision(decision) };

        let important = engine(
            "||track.example^$removeparam=utm_source,important\n@@||track.example^$removeparam",
            false,
        );
        let decision = check(
            &important,
            "https://track.example/p?utm_source=ad&keep=2",
            "https://site.example/",
            "xmlhttprequest",
            "GET",
        );
        assert_eq!(decision.has_rewrite, 1);
        assert_eq!(ffi_string(&decision.rewritten_url), "https://track.example/p?keep=2");
        unsafe { rust_content_blocker_free_decision(decision) };
    }

    #[test]
    fn resource_pack_preserves_builtin_empty_frame_redirect() {
        let pack = resource_pack(vec![]);
        let rules = b"/policy/frame$frame,redirect=noopframe";
        let raw = rust_content_blocker_create_with_resource_pack(bytes(rules), bytes(&pack));
        assert!(!raw.is_null());
        let result = check(
            unsafe { &*raw },
            "https://example.com/policy/frame",
            "https://example.com/policy/main",
            "subdocument",
            "GET",
        );
        assert_eq!(result.should_block, 1);
        assert_eq!(ffi_string(&result.redirect), "data:text/html;base64,");
        unsafe {
            rust_content_blocker_free_decision(result);
            rust_content_blocker_free(raw);
        }
    }

    #[test]
    fn redirect_pack_resource_and_alias_are_available() {
        let pack = resource_pack(vec![redirect_resource(
            "pixel.png",
            vec!["tracking-pixel".to_string()],
            "aGVsbG8=",
        )]);
        let rules = b"||ads.example^$image,redirect=tracking-pixel\n||allow.example^$image\n@@||allow.example/allowed.png$image";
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
    fn empty_alias_handles_blocking_and_exception_rules_with_packaged_resource() {
        use adblock::filters::network::{NetworkFilter, NetworkFilterFeaturesMask, NetworkFilterMask};

        for invalid in [
            "||ads.example^$~empty",
            "||ads.example^$empty=",
            "||ads.example^$empty,redirect=empty",
            "||ads.example^$redirect=empty,empty",
            "||ads.example^$empty,popup",
            "||ads.example^$popup,empty",
            "||ads.example^$empty,popunder",
            "||ads.example^$popunder,empty",
        ] {
            assert!(
                NetworkFilter::parse(invalid, false, Default::default()).is_err(),
                "{invalid}"
            );
        }

        let exception = NetworkFilter::parse("@@||ads.example^$empty", false, Default::default())
            .expect("$empty exceptions are redirect-rule exceptions in uBO");
        assert!(exception.mask.contains(NetworkFilterMask::IS_EXCEPTION));
        assert!(exception.features_mask.contains(NetworkFilterFeaturesMask::IS_REDIRECT));
        assert!(
            !exception
                .features_mask
                .contains(NetworkFilterFeaturesMask::ALSO_BLOCK_REDIRECT)
        );

        let pack = resource_pack(vec![scriptlet_resource("empty", vec![], "")]);
        let rules = "||ads.example^$empty,domain=page.example";
        let engine = engine_with_resource_pack(rules, &pack);
        let serialized = engine.engine.serialize();
        assert_eq!(serialized[4], 21);
        let mut old_v17_cache = serialized;
        old_v17_cache[4] = 17;
        assert!(adblock::engine::Engine::default().deserialize(&old_v17_cache).is_err());

        let serialized = engine.engine.serialize();
        let mut restored_engine = adblock::engine::Engine::default();
        restored_engine.deserialize(&serialized).unwrap();
        restored_engine.use_resource_storage(validated_resource_storage(&pack).unwrap());
        let restored = ContentBlockerEngine {
            engine: restored_engine,
            generic_selector_list_rules: GenericSelectorListRules::default(),
            procedural_filters: procedural::ProceduralFilters::default(),
            source_provenance: Vec::new(),
            debug: false,
        };

        for request_type in ["script", "xmlhttprequest"] {
            let decision = check(
                &engine,
                "https://ads.example/resource",
                "https://page.example/",
                request_type,
                "GET",
            );
            assert_eq!(decision.valid, 1);
            assert_eq!(decision.should_block, 1);
            assert_eq!(decision.has_redirect, 1);
            assert_eq!(ffi_string(&decision.redirect), "data:application/javascript;base64,");
            unsafe { rust_content_blocker_free_decision(decision) };

            let restored_decision = check(
                &restored,
                "https://ads.example/resource",
                "https://page.example/",
                request_type,
                "GET",
            );
            assert_eq!(restored_decision.valid, 1);
            assert_eq!(restored_decision.should_block, 1);
            assert_eq!(restored_decision.has_redirect, 1);
            assert_eq!(
                ffi_string(&restored_decision.redirect),
                "data:application/javascript;base64,"
            );
            unsafe { rust_content_blocker_free_decision(restored_decision) };
        }

        let wrong_source = check(
            &engine,
            "https://ads.example/resource",
            "https://other.example/",
            "script",
            "GET",
        );
        assert_eq!(wrong_source.should_block, 0);
        assert_eq!(wrong_source.has_redirect, 0);
        unsafe { rust_content_blocker_free_decision(wrong_source) };

        for badfilter_rule in ["||ads.example^$empty,badfilter", "||ads.example^$badfilter,empty"] {
            let badfiltered = engine_with_resource_pack(&format!("||ads.example^$empty\n{badfilter_rule}"), &pack);
            let decision = check(
                &badfiltered,
                "https://ads.example/resource",
                "https://page.example/",
                "script",
                "GET",
            );
            assert_eq!(decision.valid, 1);
            assert_eq!(decision.should_block, 0, "badfilter order: {badfilter_rule}");
            assert_eq!(decision.has_redirect, 0, "badfilter order: {badfilter_rule}");
            unsafe { rust_content_blocker_free_decision(decision) };
        }

        let exception_engine = engine_with_resource_pack("||ads.example^$empty\n@@||ads.example^$empty", &pack);
        let exception_decision = check(
            &exception_engine,
            "https://ads.example/resource",
            "https://page.example/",
            "script",
            "GET",
        );
        assert_eq!(exception_decision.valid, 1);
        assert_eq!(exception_decision.should_block, 0);
        assert_eq!(exception_decision.has_redirect, 0);
        unsafe { rust_content_blocker_free_decision(exception_decision) };

        let important_exception_engine =
            engine_with_resource_pack("||ads.example^$empty,important\n@@||ads.example^$empty", &pack);
        let important_exception_decision = check(
            &important_exception_engine,
            "https://ads.example/resource",
            "https://page.example/",
            "script",
            "GET",
        );
        assert_eq!(important_exception_decision.valid, 1);
        assert_eq!(important_exception_decision.important, 1);
        assert_eq!(important_exception_decision.should_block, 1);
        assert_eq!(important_exception_decision.has_redirect, 1);
        assert_eq!(
            ffi_string(&important_exception_decision.redirect),
            "data:application/javascript;base64,"
        );
        unsafe { rust_content_blocker_free_decision(important_exception_decision) };
    }

    #[test]
    fn resource_pack_constructor_keeps_filter_attribution_opt_in() {
        let pack = resource_pack(vec![redirect_resource(
            "pixel.png",
            vec!["tracking-pixel".to_string()],
            "aGVsbG8=",
        )]);
        let rules = b"||ads.example^$image,redirect=tracking-pixel";

        for debug in [false, true] {
            let engine_ptr =
                rust_content_blocker_create_with_resource_pack_and_debug(bytes(rules), bytes(&pack), debug);
            assert!(!engine_ptr.is_null());
            let engine = unsafe { &*engine_ptr };
            let decision = check(
                engine,
                "https://ads.example/pixel",
                "https://page.example/",
                "image",
                "GET",
            );
            assert_eq!(decision.valid, 1);
            assert_eq!(decision.should_block, 1);
            assert_eq!(decision.matched_filter, 1);
            assert_eq!(decision.matched_exception, 0);
            assert_eq!(decision.has_redirect, 1);
            assert_eq!(decision.has_rewrite, 0);
            assert_eq!(ffi_string(&decision.redirect), "data:image/png;base64,aGVsbG8=");
            if debug {
                assert!(ffi_string(&decision.filter).contains("redirect=tracking-pixel"));
            } else {
                assert!(ffi_string(&decision.filter).is_empty());
            }
            let exception = check(
                engine,
                "https://allow.example/allowed.png",
                "https://page.example/",
                "image",
                "GET",
            );
            assert_eq!(exception.valid, 1);
            assert_eq!(exception.should_block, 0);
            assert!(ffi_string(&exception.redirect).is_empty());
            unsafe {
                rust_content_blocker_free_decision(decision);
                rust_content_blocker_free_decision(exception);
                rust_content_blocker_free(engine_ptr);
            }
        }
    }

    #[test]
    fn social_embed_tag_mask_is_explicit_and_unknown_bits_fail_closed() {
        let pack = resource_pack(vec![]);
        let rules = b"||social.example^$image\n@@||social.example^$image,tag=fb-embeds";
        for (mask, expected_block) in [(0, true), (1, false)] {
            let engine_ptr =
                rust_content_blocker_create_with_resource_pack_debug_and_tags(bytes(rules), bytes(&pack), false, mask);
            assert!(!engine_ptr.is_null());
            let engine = unsafe { &*engine_ptr };
            let decision = check(
                engine,
                "https://social.example/embed",
                "https://page.example/",
                "image",
                "GET",
            );
            assert_eq!(decision.valid, 1);
            assert_eq!(decision.should_block != 0, expected_block);
            unsafe {
                rust_content_blocker_free_decision(decision);
                rust_content_blocker_free(engine_ptr);
            }
        }

        let unknown_mask =
            rust_content_blocker_create_with_resource_pack_debug_and_tags(bytes(rules), bytes(&pack), false, 0b1000);
        assert!(unknown_mask.is_null());
    }

    #[test]
    fn static_match_flags_are_independent_of_debug_attribution() {
        for debug in [false, true] {
            let engine = engine("||ads.example^$script\n@@||ads.example^$script", debug);
            let decision = check(
                &engine,
                "https://ads.example/ad.js",
                "https://page.example/",
                "script",
                "GET",
            );
            assert_eq!(decision.valid, 1);
            assert_eq!(decision.should_block, 0);
            assert_eq!(decision.matched_filter, 1);
            assert_eq!(decision.matched_exception, 1);
            if debug {
                assert!(!ffi_string(&decision.filter).is_empty());
                assert!(!ffi_string(&decision.exception).is_empty());
            } else {
                assert!(ffi_string(&decision.filter).is_empty());
                assert!(ffi_string(&decision.exception).is_empty());
            }
            unsafe { rust_content_blocker_free_decision(decision) };
        }

        let no_match = engine("||ads.example^$script", false);
        let decision = check(
            &no_match,
            "https://cdn.example/ad.js",
            "https://page.example/",
            "script",
            "GET",
        );
        assert_eq!(decision.valid, 1);
        assert_eq!(decision.should_block, 0);
        assert_eq!(decision.matched_filter, 0);
        assert_eq!(decision.matched_exception, 0);
        unsafe { rust_content_blocker_free_decision(decision) };
    }

    #[test]
    fn invalid_resource_packs_reject_without_replacing_previous_resources() {
        let mut resources = packaged_scriptlet_resources();
        resources.push(redirect_resource(
            "pixel.png",
            vec!["tracking-pixel".to_string()],
            "aGVsbG8=",
        ));
        let good_pack = resource_pack(resources);
        let rules = "||ads.example^$image,redirect=tracking-pixel\nexample.com##+js(set, ads.enabled, true)";
        let mut engine = engine_with_resource_pack(rules, &good_pack);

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
        let mut tampered_scriptlet_pack: serde_json::Value = serde_json::from_slice(include_bytes!(
            "../../../../Base/res/ladybird/content-blocking/scriptlet-resources.json"
        ))
        .unwrap();
        tampered_scriptlet_pack["resources"][3]["content"] =
            serde_json::Value::String(base64("function ladybirdSetConstant() { return 'tampered'; }"));
        let tampered_scriptlet_pack = serde_json::to_vec(&tampered_scriptlet_pack).unwrap();

        for invalid_pack in [
            duplicate,
            invalid_base64,
            too_large,
            oversized_total,
            too_many,
            permissioned,
            function_resource,
            template_resource,
            tampered_scriptlet_pack,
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
            let (_, script, _) = page_resources(&engine, "https://example.com/");
            assert!(script.contains("ladybirdSetConstant(\"ads.enabled\""), "{script}");
        }
    }

    #[test]
    fn csp_accessor_is_owned_and_document_scoped_with_exceptions() {
        let engine = engine("||csp.example^$csp=script-src 'none'\n@@||safe.csp.example^$csp", false);
        let request = |url: &[u8], kind: &[u8]| {
            rust_content_blocker_get_csp_policies(
                Some(&engine),
                bytes(url),
                bytes(b"https://page.example/"),
                bytes(kind),
                bytes(b"GET"),
            )
        };
        let directives = request(b"https://csp.example/page", b"document");
        assert!(!ffi_csp_policies(&directives).is_empty());
        unsafe { rust_content_blocker_free_string(directives.data, directives.length) };

        let exception = request(b"https://safe.csp.example/page", b"document");
        assert!(ffi_csp_policies(&exception).is_empty());
        unsafe { rust_content_blocker_free_string(exception.data, exception.length) };

        let non_document = request(b"https://csp.example/script.js", b"script");
        assert!(ffi_csp_policies(&non_document).is_empty());
        unsafe { rust_content_blocker_free_string(non_document.data, non_document.length) };
    }

    #[test]
    fn csp_ffi_preserves_independent_policies_and_fails_closed_at_limits() {
        let engine = engine(
            "||site.example^$csp=script-src 'unsafe-inline'\n||site.example^$inline-script\n||site.example^$inline-font",
            false,
        );
        let policies = rust_content_blocker_get_csp_policies(
            Some(&engine),
            bytes(b"https://site.example/page"),
            bytes(b"https://site.example/page"),
            bytes(b"document"),
            bytes(b"GET"),
        );
        assert_eq!(
            ffi_csp_policy_vec(&policies),
            vec![
                "script-src 'unsafe-inline'".to_string(),
                "script-src 'unsafe-eval' * blob: data:".to_string(),
                "font-src *".to_string(),
            ],
            "same-name CSP directives remain independent policies"
        );
        unsafe { rust_content_blocker_free_string(policies.data, policies.length) };

        let too_many_policies = bounded_csp_policies(vec!["img-src *".to_string(); MAX_CSP_POLICY_COUNT + 1]);
        assert_eq!(too_many_policies, vec![FAIL_CLOSED_CSP_POLICY.to_string()]);
        let oversized_policy = bounded_csp_policies(vec!["x".repeat(MAX_CSP_POLICY_BYTES + 1)]);
        assert_eq!(oversized_policy, vec![FAIL_CLOSED_CSP_POLICY.to_string()]);
        let invalid_header_value = bounded_csp_policies(vec!["script-src *\r\nX-Injected: yes".to_string()]);
        assert_eq!(invalid_header_value, vec![FAIL_CLOSED_CSP_POLICY.to_string()]);

        // JSON escapes control characters, so a policy set that is within the
        // raw policy-byte budget can still exceed the transport cap. The
        // serializer must stop before allocating or returning that payload.
        let escaped_payload = '\u{1}'.to_string().repeat(30 * 1024);
        let oversized_transport = csp_policies_to_ffi(vec![escaped_payload]);
        assert!(oversized_transport.length <= MAX_CSP_POLICY_TRANSPORT_BYTES);
        assert_eq!(
            ffi_csp_policy_vec(&oversized_transport),
            vec![FAIL_CLOSED_CSP_POLICY.to_string()]
        );
        unsafe { rust_content_blocker_free_string(oversized_transport.data, oversized_transport.length) };

        let valid_transport = csp_policies_to_ffi(vec!["script-src *".to_string(), "font-src *".to_string()]);
        assert_eq!(
            ffi_csp_policy_vec(&valid_transport),
            vec!["script-src *".to_string(), "font-src *".to_string()]
        );
        unsafe { rust_content_blocker_free_string(valid_transport.data, valid_transport.length) };
    }

    #[test]
    fn csp_matching_overflow_fails_closed_without_applying_a_partial_match_set() {
        let mut rules = (0..64)
            .map(|index| format!("||site.example^$csp=img-src https://cdn-{index}.example"))
            .collect::<Vec<_>>();
        // The exception is an additional matching filter. With 65 distinct
        // matches, no partial enable/disable set may be applied.
        rules.push("@@||site.example^$csp=img-src https://cdn-0.example".to_string());
        let engine = engine(&rules.join("\n"), false);

        let policies = rust_content_blocker_get_csp_policies(
            Some(&engine),
            bytes(b"https://site.example/page"),
            bytes(b"https://site.example/page"),
            bytes(b"document"),
            bytes(b"GET"),
        );
        assert_eq!(
            ffi_csp_policy_vec(&policies),
            vec![FAIL_CLOSED_CSP_POLICY.to_string()],
            "overflow must use one restrictive policy, not a partial set"
        );
        unsafe { rust_content_blocker_free_string(policies.data, policies.length) };
    }

    #[test]
    fn csp_important_policy_survives_same_value_and_empty_exceptions() {
        let url = bytes(b"https://site.example/page");
        let source = bytes(b"https://site.example/page");
        let document = bytes(b"document");
        let method = bytes(b"GET");

        let same_value_rules = engine(
            "||site.example^$csp=script-src 'none'\n@@||site.example^$csp=script-src 'none'\n||site.example^$csp=script-src 'none',important",
            false,
        );
        let same_value = rust_content_blocker_get_csp_policies(Some(&same_value_rules), url, source, document, method);
        assert_eq!(ffi_csp_policy_vec(&same_value), vec!["script-src 'none'".to_string()]);
        unsafe { rust_content_blocker_free_string(same_value.data, same_value.length) };

        let empty_exception_rules = engine(
            "||site.example^$csp=img-src 'none'\n||site.example^$csp=script-src 'none',important\n@@||site.example^$csp",
            false,
        );
        let empty_exception =
            rust_content_blocker_get_csp_policies(Some(&empty_exception_rules), url, source, document, method);
        assert_eq!(
            ffi_csp_policy_vec(&empty_exception),
            vec!["script-src 'none'".to_string()],
            "empty exception cancels normal CSP only"
        );
        unsafe { rust_content_blocker_free_string(empty_exception.data, empty_exception.length) };
    }

    #[test]
    fn inline_script_modifier_adds_restrictive_document_csp_with_exception_precedence() {
        let blocked = engine("||site.example^$inline-script", false);
        let query = |engine: &ContentBlockerEngine, url: &[u8], source: &[u8], kind: &[u8]| {
            rust_content_blocker_get_csp_policies(Some(engine), bytes(url), bytes(source), bytes(kind), bytes(b"GET"))
        };

        let directives = query(
            &blocked,
            b"https://site.example/page",
            b"https://embedder.example/",
            b"document",
        );
        assert_eq!(ffi_csp_policies(&directives), "script-src 'unsafe-eval' * blob: data:");
        unsafe { rust_content_blocker_free_string(directives.data, directives.length) };

        let subdocument = query(
            &blocked,
            b"https://site.example/frame",
            b"https://embedder.example/",
            b"subdocument",
        );
        assert_eq!(ffi_csp_policies(&subdocument), "script-src 'unsafe-eval' * blob: data:");
        unsafe { rust_content_blocker_free_string(subdocument.data, subdocument.length) };

        let external = check(
            &blocked,
            "https://site.example/external.js",
            "https://site.example/page",
            "script",
            "GET",
        );
        assert_eq!(external.valid, 1);
        assert_eq!(external.should_block, 0);
        unsafe { rust_content_blocker_free_decision(external) };

        let excepted = engine("||site.example^$inline-script\n@@||site.example^$inline-script", false);
        let exception = query(
            &excepted,
            b"https://site.example/page",
            b"https://embedder.example/",
            b"document",
        );
        assert!(ffi_csp_policies(&exception).is_empty());
        unsafe { rust_content_blocker_free_string(exception.data, exception.length) };

        let important = engine(
            "||site.example^$inline-script,important\n@@||site.example^$inline-script",
            false,
        );
        let important_result = query(
            &important,
            b"https://site.example/page",
            b"https://embedder.example/",
            b"document",
        );
        assert_eq!(
            ffi_csp_policies(&important_result),
            "script-src 'unsafe-eval' * blob: data:"
        );
        unsafe { rust_content_blocker_free_string(important_result.data, important_result.length) };

        // The inline check uses the response document itself as its source. A
        // parent-domain restriction must not be inherited by a child document.
        let parent_scoped = engine("||child.example^$inline-script,domain=parent.example", false);
        let frame = query(
            &parent_scoped,
            b"https://child.example/frame",
            b"https://parent.example/",
            b"subdocument",
        );
        assert!(ffi_csp_policies(&frame).is_empty());
        unsafe { rust_content_blocker_free_string(frame.data, frame.length) };

        for unsupported in [
            "||site.example^$~inline-script",
            "||site.example^$inline-script=value",
            "||site.example^$inline-script,redirect=example",
            "||site.example^$inline-script,csp=script-src 'none'",
        ] {
            assert!(
                adblock::filters::network::NetworkFilter::parse(unsupported, false, Default::default()).is_err(),
                "{unsupported}"
            );
        }
    }

    #[test]
    fn inline_font_modifier_preserves_response_source_context_and_precedence() {
        let query = |engine: &ContentBlockerEngine, url: &[u8], source: &[u8], kind: &[u8]| {
            rust_content_blocker_get_csp_policies(Some(engine), bytes(url), bytes(source), bytes(kind), bytes(b"GET"))
        };
        let blocked = engine("||child.example^$inline-font,domain=parent.example", false);
        let frame_policy = query(
            &blocked,
            b"https://child.example/frame",
            b"https://parent.example/",
            b"subdocument",
        );
        assert_eq!(ffi_csp_policies(&frame_policy), "font-src *");
        unsafe { rust_content_blocker_free_string(frame_policy.data, frame_policy.length) };

        // Unlike inline-script, inline-font retains the filtering context's
        // source hostname for a child response.
        let child_scoped = engine("||child.example^$inline-font,domain=child.example", false);
        let frame_policy = query(
            &child_scoped,
            b"https://child.example/frame",
            b"https://parent.example/",
            b"subdocument",
        );
        assert!(ffi_csp_policies(&frame_policy).is_empty());
        unsafe { rust_content_blocker_free_string(frame_policy.data, frame_policy.length) };

        let external_font = check(
            &blocked,
            "https://child.example/font.woff",
            "https://parent.example/",
            "font",
            "GET",
        );
        assert_eq!(external_font.valid, 1);
        assert_eq!(external_font.should_block, 0);
        unsafe { rust_content_blocker_free_decision(external_font) };

        let excepted = engine(
            "||child.example^$inline-font,domain=parent.example\n@@||child.example^$inline-font,domain=parent.example",
            false,
        );
        let frame_policy = query(
            &excepted,
            b"https://child.example/frame",
            b"https://parent.example/",
            b"subdocument",
        );
        assert!(ffi_csp_policies(&frame_policy).is_empty());
        unsafe { rust_content_blocker_free_string(frame_policy.data, frame_policy.length) };

        let important = engine(
            "||child.example^$inline-font,important,domain=parent.example\n@@||child.example^$inline-font,domain=parent.example",
            false,
        );
        let frame_policy = query(
            &important,
            b"https://child.example/frame",
            b"https://parent.example/",
            b"subdocument",
        );
        assert_eq!(ffi_csp_policies(&frame_policy), "font-src *");
        unsafe { rust_content_blocker_free_string(frame_policy.data, frame_policy.length) };

        for unsupported in [
            "||child.example^$~inline-font",
            "||child.example^$inline-font=value",
            "||child.example^$inline-font,redirect=example",
            "||child.example^$inline-font,csp=font-src 'none'",
            "||child.example^$inline-font,removeparam=tracking",
        ] {
            assert!(
                adblock::filters::network::NetworkFilter::parse(unsupported, false, Default::default()).is_err(),
                "{unsupported}"
            );
        }
    }

    #[test]
    fn explicit_all_covers_inline_types_but_defaults_remain_ordinary() {
        use adblock::filters::network::NetworkFilter;

        let query = |engine: &ContentBlockerEngine, kind: &[u8]| {
            rust_content_blocker_get_csp_policies(
                Some(engine),
                bytes(b"https://site.example/page"),
                bytes(b"https://embedder.example/"),
                bytes(kind),
                bytes(b"GET"),
            )
        };
        let all = engine("||site.example^$all", false);
        let expected = "script-src 'unsafe-eval' * blob: data:\nfont-src *";
        for kind in [b"document".as_slice(), b"subdocument".as_slice()] {
            let directives = query(&all, kind);
            assert_eq!(ffi_csp_policies(&directives), expected);
            unsafe { rust_content_blocker_free_string(directives.data, directives.length) };
        }

        for kind in ["font", "script", "document", "popup"] {
            let decision = check(
                &all,
                "https://site.example/request",
                "https://embedder.example/",
                kind,
                "GET",
            );
            assert_eq!(decision.valid, 1, "{kind}");
            assert_eq!(decision.should_block, 1, "$all should include {kind}");
            unsafe { rust_content_blocker_free_decision(decision) };
        }

        // Untyped filters are type-agnostic and therefore also match the
        // inline pseudo-requests used while constructing document CSP.
        let default_rule = engine("||site.example^", false);
        for kind in [b"document".as_slice(), b"subdocument".as_slice()] {
            let directives = query(&default_rule, kind);
            assert_eq!(ffi_csp_policies(&directives), expected);
            unsafe { rust_content_blocker_free_string(directives.data, directives.length) };
        }

        let excepted = engine("||site.example^$all\n@@||site.example^$all", false);
        let directives = query(&excepted, b"document");
        assert!(ffi_csp_policies(&directives).is_empty());
        unsafe { rust_content_blocker_free_string(directives.data, directives.length) };

        let important = engine("||site.example^$all,important\n@@||site.example^$all", false);
        let directives = query(&important, b"document");
        assert_eq!(ffi_csp_policies(&directives), expected);
        unsafe { rust_content_blocker_free_string(directives.data, directives.length) };

        let excluded_font = engine("||site.example^$all,~font", false);
        let font = check(
            &excluded_font,
            "https://site.example/request",
            "https://embedder.example/",
            "font",
            "GET",
        );
        assert_eq!(font.should_block, 0);
        unsafe { rust_content_blocker_free_decision(font) };
        let script = check(
            &excluded_font,
            "https://site.example/request",
            "https://embedder.example/",
            "script",
            "GET",
        );
        assert_eq!(script.should_block, 1);
        unsafe { rust_content_blocker_free_decision(script) };
        let directives = query(&excluded_font, b"document");
        assert_eq!(
            ffi_csp_policies(&directives),
            expected,
            "excluding ordinary font must retain explicit all inline types"
        );
        unsafe { rust_content_blocker_free_string(directives.data, directives.length) };

        // `$all` is a request-type expansion, not a response action. Unsupported
        // combinations must fail at parse time rather than acquire partial meaning.
        for unsupported in [
            "||site.example^$~all",
            "||site.example^$all=value",
            "||site.example^$all,redirect=empty",
            "||site.example^$all,redirect-rule=empty",
            "||site.example^$all,removeparam=tracking",
            "||site.example^$all,csp=script-src 'none'",
        ] {
            assert!(
                NetworkFilter::parse(unsupported, false, Default::default()).is_err(),
                "{unsupported}"
            );
        }

        let serialized = all.engine.serialize();
        assert_eq!(serialized[4], 21);
        let mut current_format_engine = adblock::engine::Engine::default();
        current_format_engine.deserialize(&serialized).unwrap();
        let current_format = ContentBlockerEngine {
            engine: current_format_engine,
            generic_selector_list_rules: GenericSelectorListRules::default(),
            procedural_filters: procedural::ProceduralFilters::default(),
            source_provenance: Vec::new(),
            debug: false,
        };
        let round_trip_directives = query(&current_format, b"document");
        assert_eq!(ffi_csp_policies(&round_trip_directives), expected);
        unsafe { rust_content_blocker_free_string(round_trip_directives.data, round_trip_directives.length) };

        let mut old_format = serialized;
        old_format[4] = 14;
        let mut restored = adblock::engine::Engine::default();
        assert!(restored.deserialize(&old_format).is_err());
    }

    #[test]
    fn typeless_and_hosts_rules_match_inline_types_with_existing_precedence() {
        use adblock::lists::{FilterFormat, ParseOptions};

        let query = |engine: &ContentBlockerEngine, url: &[u8], source: &[u8], kind: &[u8]| {
            rust_content_blocker_get_csp_policies(Some(engine), bytes(url), bytes(source), bytes(kind), bytes(b"GET"))
        };
        let expected = "script-src 'unsafe-eval' * blob: data:\nfont-src *";
        let child_url = b"https://child.example/frame";
        let parent_url = b"https://parent.example/";

        // Browser fixtures often use ephemeral localhost ports. Prove that an
        // exact URL filter containing the port still matches, while a host
        // anchor followed by `/` would not match that authority shape.
        let exact_url_filter = engine(
            "|https://child.example:8443/frame|\n@@|https://child.example:8443/frame|$document",
            false,
        );
        let exact_url_directives = query(
            &exact_url_filter,
            b"https://child.example:8443/frame",
            b"about:settings#blocking",
            b"document",
        );
        assert_eq!(ffi_csp_policies(&exact_url_directives), expected);
        unsafe { rust_content_blocker_free_string(exact_url_directives.data, exact_url_directives.length) };
        let self_source_directives = query(
            &exact_url_filter,
            b"https://child.example:8443/frame",
            b"https://child.example:8443/frame",
            b"document",
        );
        assert_eq!(
            ffi_csp_policies(&self_source_directives),
            expected,
            "a top-level request with no initiator uses the document URL as source context"
        );
        unsafe { rust_content_blocker_free_string(self_source_directives.data, self_source_directives.length) };
        let other_port_directives = query(
            &exact_url_filter,
            b"https://child.example:9443/frame",
            b"about:settings#blocking",
            b"document",
        );
        assert!(ffi_csp_policies(&other_port_directives).is_empty());
        unsafe { rust_content_blocker_free_string(other_port_directives.data, other_port_directives.length) };

        let typeless = engine("||child.example^", false);
        for kind in [b"document".as_slice(), b"subdocument".as_slice()] {
            let directives = query(&typeless, child_url, parent_url, kind);
            assert_eq!(ffi_csp_policies(&directives), expected);
            unsafe { rust_content_blocker_free_string(directives.data, directives.length) };
        }
        for kind in ["font", "script"] {
            let decision = check(
                &typeless,
                "https://child.example/resource",
                "https://parent.example/",
                kind,
                "GET",
            );
            assert_eq!(decision.should_block, 1, "typeless filters still block ordinary {kind}");
            unsafe { rust_content_blocker_free_decision(decision) };
        }

        let exception = engine("||child.example^\n@@||child.example^", false);
        let directives = query(&exception, child_url, parent_url, b"subdocument");
        assert!(ffi_csp_policies(&directives).is_empty());
        unsafe { rust_content_blocker_free_string(directives.data, directives.length) };

        let important = engine("||child.example^$important\n@@||child.example^", false);
        let directives = query(&important, child_url, parent_url, b"subdocument");
        assert_eq!(ffi_csp_policies(&directives), expected);
        unsafe { rust_content_blocker_free_string(directives.data, directives.length) };

        let exclude_font = engine("||child.example^$~font", false);
        let font = check(
            &exclude_font,
            "https://child.example/a",
            "https://parent.example/",
            "font",
            "GET",
        );
        assert_eq!(font.should_block, 0);
        unsafe { rust_content_blocker_free_decision(font) };
        let directives = query(&exclude_font, child_url, parent_url, b"subdocument");
        assert_eq!(
            ffi_csp_policies(&directives),
            expected,
            "~font excludes only ordinary font requests"
        );
        unsafe { rust_content_blocker_free_string(directives.data, directives.length) };

        let exclude_script = engine("||child.example^$~script", false);
        let script = check(
            &exclude_script,
            "https://child.example/a",
            "https://parent.example/",
            "script",
            "GET",
        );
        assert_eq!(script.should_block, 0);
        unsafe { rust_content_blocker_free_decision(script) };
        let directives = query(&exclude_script, child_url, parent_url, b"subdocument");
        assert_eq!(
            ffi_csp_policies(&directives),
            expected,
            "~script excludes only ordinary script requests"
        );
        unsafe { rust_content_blocker_free_string(directives.data, directives.length) };

        let positive_and_negative = engine("||child.example^$script,~font", false);
        let script = check(
            &positive_and_negative,
            "https://child.example/a",
            "https://parent.example/",
            "script",
            "GET",
        );
        assert_eq!(script.should_block, 1);
        unsafe { rust_content_blocker_free_decision(script) };
        let image = check(
            &positive_and_negative,
            "https://child.example/a",
            "https://parent.example/",
            "image",
            "GET",
        );
        assert_eq!(
            image.should_block, 0,
            "negative type must not broaden an explicit positive type"
        );
        unsafe { rust_content_blocker_free_decision(image) };
        let directives = query(&positive_and_negative, child_url, parent_url, b"subdocument");
        assert!(ffi_csp_policies(&directives).is_empty());
        unsafe { rust_content_blocker_free_string(directives.data, directives.length) };

        for typed_rule in ["||child.example^$font", "||child.example^$script"] {
            let typed = engine(typed_rule, false);
            let directives = query(&typed, child_url, parent_url, b"subdocument");
            assert!(
                ffi_csp_policies(&directives).is_empty(),
                "explicit type must stay scoped: {typed_rule}"
            );
            unsafe { rust_content_blocker_free_string(directives.data, directives.length) };
        }

        let source_scoped = engine("||child.example^$domain=parent.example", false);
        let directives = query(&source_scoped, child_url, parent_url, b"subdocument");
        assert_eq!(
            ffi_csp_policies(&directives),
            "font-src *",
            "inline-font retains parent source context; inline-script uses the child response URL"
        );
        unsafe { rust_content_blocker_free_string(directives.data, directives.length) };
        let wrong_source = query(&source_scoped, child_url, b"https://other.example/", b"subdocument");
        assert!(ffi_csp_policies(&wrong_source).is_empty());
        unsafe { rust_content_blocker_free_string(wrong_source.data, wrong_source.length) };

        let mut filter_set = adblock::lists::FilterSet::new(false);
        filter_set.add_filter_list(
            "0.0.0.0 child.example".to_string(),
            ParseOptions {
                format: FilterFormat::Hosts,
                ..ParseOptions::default()
            },
        );
        let hosts = ContentBlockerEngine {
            engine: adblock::engine::Engine::new_with_filter_set(filter_set),
            generic_selector_list_rules: GenericSelectorListRules::default(),
            procedural_filters: procedural::ProceduralFilters::default(),
            source_provenance: Vec::new(),
            debug: false,
        };
        let directives = query(&hosts, child_url, parent_url, b"document");
        assert_eq!(
            ffi_csp_policies(&directives),
            expected,
            "hosts-style entries are typeless too"
        );
        unsafe { rust_content_blocker_free_string(directives.data, directives.length) };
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

    fn base64(value: &str) -> String {
        const ALPHABET: &[u8] = b"ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789+/";
        let bytes = value.as_bytes();
        let mut output = String::new();
        for chunk in bytes.chunks(3) {
            let mut accumulator = 0u32;
            for (index, byte) in chunk.iter().enumerate() {
                accumulator |= u32::from(*byte) << (16 - index * 8);
            }
            for index in 0..4 {
                if index <= chunk.len() {
                    output.push(ALPHABET[((accumulator >> (18 - index * 6)) & 0x3f) as usize] as char);
                } else {
                    output.push('=');
                }
            }
        }
        output
    }

    fn scriptlet_resource(name: &str, aliases: Vec<String>, source: &str) -> Resource {
        Resource {
            name: name.to_string(),
            aliases,
            kind: ResourceType::Mime(MimeType::ApplicationJavascript),
            content: base64(source),
            dependencies: vec![],
            permission: Default::default(),
        }
    }

    fn page_resources_extended(engine: &ContentBlockerEngine, url: &str) -> (String, String, String, bool, bool) {
        let resources = rust_content_blocker_page_resources(Some(engine), bytes(url.as_bytes()));
        let result = (
            ffi_string(&resources.procedural_filters),
            ffi_string(&resources.injected_script),
            ffi_string(&resources.pre_execution_script_text_filters),
            resources.pre_execution_script_text_filters_incomplete != 0,
            resources.generichide != 0,
        );
        unsafe { rust_content_blocker_free_page_resources(resources) };
        result
    }

    fn page_resources(engine: &ContentBlockerEngine, url: &str) -> (String, String, bool) {
        let (procedural, injected_script, _, _, generichide) = page_resources_extended(engine, url);
        (procedural, injected_script, generichide)
    }

    #[test]
    fn base64_decoder_round_trips() {
        for value in ["", "f", "fo", "foo", "function x() {}"] {
            assert_eq!(decode_standard_base64(&base64(value)).unwrap(), value.as_bytes());
        }
        assert_eq!(
            sha256_hex(b"abc"),
            "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad"
        );
    }

    #[test]
    fn procedural_filters_exclude_pure_css_and_respect_exceptions() {
        let engine = engine(
            "example.com##div.ad:has-text(Sponsored)\n\
             example.com##.banner:upward(2)\n\
             example.com##.gone:remove()\n\
             example.com##.plain\n\
             example.com##.styled:style(color: red)\n\
             example.com##.excepted:has-text(x)\n\
             example.com#@#.excepted:has-text(x)",
            false,
        );
        let (procedural, script, generichide) = page_resources(&engine, "https://example.com/page");
        assert!(script.is_empty());
        assert!(!generichide);
        let value: serde_json::Value = serde_json::from_str(&procedural).unwrap();
        let filters = value.as_array().unwrap();
        assert_eq!(filters.len(), 3, "{procedural}");
        assert!(procedural.contains("\"has-text\""));
        assert!(procedural.contains("\"upward\""));
        assert!(procedural.contains("\"remove\""));
        assert!(!procedural.contains("excepted"));
        assert!(!procedural.contains("styled"));
        assert!(!procedural.contains("plain"));

        let (other, _, _) = page_resources(&engine, "https://other.example/");
        assert!(other.is_empty());
    }

    #[test]
    fn procedural_entity_scopes_use_the_shared_pinned_psl() {
        let engine = engine(
            "torlock2.*#?#.private:has-text(ad)\n\
             a.*#?#.cloud:has-text(ad)\n\
             api.stdlib.*#?#.stdlib:has-text(ad)\n\
             shop.*#?#.co-uk:has-text(ad)\n\
             x.*#?#.wildcard:has-text(ad)\n\
             www.*#?#.exception:has-text(ad)\n\
             www.*#@?#.exception:has-text(ad)\n\
             127.*#?#.ipv4:has-text(ad)\n\
             xn--bcher-kva.*#?#.idn:has-text(ad)\n\
             2001.*#?#.ipv6:has-text(ad)",
            false,
        );

        for (url, expected) in [
            ("https://x.torlock2.book.online/", "private"),
            ("https://a.tenant.aivencloud.com/", "cloud"),
            ("https://x.api.stdlib.com/", "stdlib"),
            ("https://a.shop.co.uk/", "co-uk"),
            ("https://x.foo.ck/", "wildcard"),
            ("https://127.0.0.1/", "ipv4"),
            ("https://www.xn--bcher-kva.de/", "idn"),
        ] {
            let (filters, _, _) = page_resources(&engine, url);
            assert!(filters.contains(expected), "{url}: {filters}");
        }

        let (exception, _, _) = page_resources(&engine, "https://x.www.ck/");
        assert!(
            !exception.contains("\"exception\""),
            "exception selector leaked: {exception}"
        );
        let (not_entity, _, _) = page_resources(&engine, "https://x.foo.ck/");
        assert!(
            !not_entity.contains("\"exception\""),
            "exception entity matched wildcard host: {not_entity}"
        );

        let (ipv6, _, _) = page_resources(&engine, "https://[2001:db8::1]/");
        assert!(!ipv6.contains("\"ipv6\""), "IPv6 host acquired an entity: {ipv6}");

        let (invalid, script, _) = page_resources(&engine, "data:text/plain,invalid");
        assert!(invalid.is_empty());
        assert!(script.is_empty());
    }

    #[test]
    fn procedural_overflow_suppresses_procedural_outputs_only() {
        let mut engine = engine(
            "||ads.test^$script\n\
             example.com##.ordinary-css",
            false,
        );
        let exception = "example.com#@?#.x:has-text(y)\n";
        let overflow = exception.repeat(procedural::MAX_PROCEDURAL_EXCEPTIONS + 1);
        engine.procedural_filters = procedural::ProceduralFilters::from_rules(&overflow);
        assert!(engine.procedural_filters.is_incomplete());

        let request =
            adblock::request::Request::new("https://example.com/", "https://example.com/", "document", "").unwrap();
        let resources = adblock::cosmetic_filter_cache::UrlSpecificResources {
            hide_selectors: [".ordinary-css".to_string()].into_iter().collect(),
            procedural_actions: [
                r#"{"selector":[{"type":"has-text","arg":"ad"}],"action":{"type":"remove"}}"#.to_string(),
            ]
            .into_iter()
            .collect(),
            injected_script: "approved-scriptlet()".to_string(),
            ..Default::default()
        };
        assert!(!resources.procedural_actions.is_empty());
        assert!(resources.hide_selectors.contains(".ordinary-css"));
        assert!(cosmetic_css_for_url(&engine, "https://example.com/", &[], &[], false).contains(".ordinary-css"));

        let (procedural, script, pre_execution_script_text_filters, incomplete, generichide) =
            page_resources_for_request(&engine, &request, resources);
        assert!(procedural.is_empty());
        assert_eq!(script, "approved-scriptlet()");
        assert_eq!(pre_execution_script_text_filters, "[]");
        assert!(!incomplete);
        assert!(!generichide);
        assert_ne!(
            check(
                &engine,
                "https://ads.test/ad.js",
                "https://example.com/",
                "script",
                "GET"
            )
            .should_block,
            0
        );
    }

    #[test]
    fn local_matches_media_survives_adblock_typed_admission() {
        let engine = engine(
            "example.com##.network:has-text(ad)\n\
             example.com##.responsive:matches-media((max-width: 700px))",
            false,
        );
        let (procedural, _, _) = page_resources(&engine, "https://example.com/page");
        let value: serde_json::Value = serde_json::from_str(&procedural).unwrap();
        let filters = value.as_array().unwrap();
        assert_eq!(filters.len(), 2, "{procedural}");
        let media_operator = filters
            .iter()
            .flat_map(|filter| filter["selector"].as_array().unwrap())
            .find(|operator| operator["type"] == "matches-media")
            .unwrap();
        assert_eq!(media_operator["arg"], "(max-width: 700px)");
        assert!(procedural.contains("\"has-text\""), "{procedural}");
    }

    #[test]
    fn cosmetic_hide_exceptions_keep_generic_specific_procedural_and_scriptlet_work_distinct() {
        let pack = packaged_scriptlet_pack();
        let base_rules = "##.generic\n\
            example.com##.site\n\
            example.com##.responsive:matches-media((max-width: 700px))\n\
            example.com##+js(set, ads.enabled, true)\n";
        let cases = [
            ("generichide", true, false),
            ("specifichide", false, true),
            ("elemhide", true, true),
        ];

        for (modifier, expect_generichide, expect_specifichide) in cases {
            let rules = format!("{base_rules}@@||example.com^${modifier}");
            let engine = engine_with_resource_pack(&rules, &pack);
            let page = engine.engine.url_cosmetic_resources("https://example.com/page");
            assert_eq!(page.generichide, expect_generichide, "{modifier}");
            assert_eq!(page.specifichide, expect_specifichide, "{modifier}");

            let classes = ["generic"];
            let css = cosmetic_css_for_url(&engine, "https://example.com/page", &classes, &[], false);
            assert_eq!(css.contains(".generic {"), !expect_generichide, "{modifier}: {css}");
            assert_eq!(css.contains(".site {"), !expect_specifichide, "{modifier}: {css}");

            let (procedural, script, _) = page_resources(&engine, "https://example.com/page");
            assert_eq!(
                procedural.contains("matches-media"),
                !expect_specifichide,
                "{modifier}: {procedural}"
            );
            assert!(
                script.contains("ladybirdSetConstant(\"ads.enabled\""),
                "{modifier}: {script}"
            );
        }
    }

    #[test]
    fn generic_cosmetics_preference_keeps_site_specific_selectors() {
        let engine = engine("##.generic\n##div[title=generic]\nexample.com##.site", false);
        let url = "https://example.com/page";
        let selectors = ["generic", "site"];
        let ordinary = cosmetic_css_for_url(&engine, url, &selectors, &[], false);
        assert!(ordinary.contains(".generic {"));
        assert!(ordinary.contains("div[title=generic]"));
        assert!(ordinary.contains(".site {"));

        let site_only = cosmetic_css_for_url(&engine, url, &selectors, &[], true);
        assert!(!site_only.contains(".generic {"));
        assert!(!site_only.contains("div[title=generic]"));
        assert!(site_only.contains(".site {"));
    }

    #[test]
    fn local_procedural_admission_rejects_unknown_types_and_fields() {
        assert!(valid_local_procedural_filter(
            r#"{"selector":[{"type":"matches-media","arg":"(max-width: 700px)"}]}"#
        ));
        assert!(!valid_local_procedural_filter(
            r#"{"selector":[{"type":"matches-media","arg":"(max-width: 700px)","extra":true}]}"#
        ));
        assert!(!valid_local_procedural_filter(
            r#"{"selector":[{"type":"unknown","arg":"x"}]}"#
        ));
        assert!(!valid_local_procedural_filter(
            r#"{"selector":[{"type":"xpath","arg":"//div"}]}"#
        ));
        assert!(!valid_local_procedural_filter(
            r#"{"selector":[{"type":"not","arg":[{"type":"css-selector","arg":".hidden"}]}]}"#
        ));
    }

    #[test]
    fn cosmetic_styles_fail_closed_on_indirect_or_obfuscated_resource_values() {
        assert_eq!(
            sanitize_cosmetic_style("background-image: var(--tracker-image); color: rgb(1, 2, 3)"),
            Some("color: rgb(1, 2, 3)".to_string())
        );
        assert_eq!(
            sanitize_cosmetic_style(r"background-image: u\72l('/pixel'); color: red"),
            Some("color: red".to_string())
        );
        assert_eq!(
            sanitize_cosmetic_style("background-image: u/**/rl('/pixel'); color: red"),
            Some("color: red".to_string())
        );
        assert_eq!(
            sanitize_cosmetic_style("color: rgb(1, 2, 3) !important"),
            Some("color: rgb(1, 2, 3) !important".to_string())
        );
        assert_eq!(
            sanitize_cosmetic_style("background-image: image-set(url('/pixel') 1x)"),
            None
        );
        assert_eq!(sanitize_cosmetic_style("color: r\\67 b(1, 2, 3)"), None);

        let engine = engine(
            "example.com##.variable:style(background-image: var(--tracker-image); color: rgb(1, 2, 3))\n\
             example.com##.escaped:style(background-image: u\\72l('/pixel'); color: rgb(4, 5, 6))\n\
             example.com##.commented:style(background-image: u/**/rl('/pixel'); color: rgb(7, 8, 9))",
            false,
        );
        let css = cosmetic_css_for_url(&engine, "https://example.com/", &[], &[], false);
        assert!(css.contains(".variable { color: rgb(1, 2, 3)"), "{css}");
        assert!(css.contains(".escaped { color: rgb(4, 5, 6)"), "{css}");
        assert!(css.contains(".commented { color: rgb(7, 8, 9)"), "{css}");
        assert!(!css.contains("background-image"), "{css}");
        assert!(!css.contains("pixel"), "{css}");
    }

    #[test]
    fn function_scriptlets_are_composed_with_escaped_arguments_and_exceptions() {
        let mut resources = packaged_scriptlet_resources();
        resources.push(redirect_resource("pixel.png", vec![], "aGVsbG8="));
        let pack = resource_pack(resources);
        let engine = engine_with_resource_pack(
            "example.com##+js(set, ads.enabled, x\"+alert(1)+\"y)\n\
             blocked.example.com#@#+js(set, ads.enabled, x\"+alert(1)+\"y)\n\
             example.com##+js(unknown-scriptlet, x)",
            &pack,
        );
        let simple = engine_with_resource_pack("example.com##+js(set, a, b)", &pack);
        let (_, simple_script, _) = page_resources(&simple, "https://example.com/");
        assert!(
            simple_script.contains("ladybirdSetConstant(\"a\", \"b\")"),
            "simple: {simple_script}"
        );
        let (_, script, _) = page_resources(&engine, "https://example.com/");
        assert!(
            script.contains("function ladybirdSetConstant(chain, rawValue)"),
            "{script}"
        );
        assert!(script.contains("ladybirdSetConstant(\"ads.enabled\""), "{script}");
        assert!(!script.contains("unknown"), "{script}");
        assert!(script.contains(r#""x\"+alert(1)+\"y""#), "{script}");

        let (_, excepted, _) = page_resources(&engine, "https://blocked.example.com/");
        assert!(excepted.is_empty(), "{excepted}");
    }

    #[test]
    fn literal_prevent_xhr_scriptlet_is_packaged_aliasable_and_exception_filtered() {
        let pack = packaged_scriptlet_pack();
        let engine = engine_with_resource_pack(
            "example.com##+js(no-xhr-if, url:/ads/xhr method:GET)\n\
             excluded.example.com#@#+js(prevent-xhr, url:/ads/xhr method:GET)\n\
             example.com##+js(no-xhr-if, url:/ads/other)\n\
             example.com##+js(set, unrelated.scriptlet, true)",
            &pack,
        );
        let (_, script, _) = page_resources(&engine, "https://example.com/page");
        assert!(script.contains("ladybirdPreventXhr"), "{script}");
        assert!(script.contains("url:/ads/xhr method:GET"), "{script}");
        assert!(script.contains("url:/ads/other"), "{script}");

        let (_, excepted_script, _) = page_resources(&engine, "https://excluded.example.com/page");
        assert!(
            !excepted_script.contains("url:/ads/xhr method:GET"),
            "{excepted_script}"
        );
        assert!(excepted_script.contains("url:/ads/other"), "{excepted_script}");
        assert!(excepted_script.contains("unrelated.scriptlet"), "{excepted_script}");

        let (_, unrelated_script, _) = page_resources(&engine, "https://unrelated.test/page");
        assert!(!unrelated_script.contains("ladybirdPreventXhr"), "{unrelated_script}");
    }

    #[test]
    fn remove_node_text_pre_execution_subset_is_literal_frame_scoped_and_exception_filtered() {
        // The resource validator intentionally admits only reviewed packaged scriptlets. The
        // typed pre-execution policy is derived from filter data and does not need an executable
        // resource implementation to test matching/admission.
        let pack = packaged_scriptlet_pack();
        let engine = engine_with_resource_pack(
            "example.com##+js(remove-node-text, script, document.write)\n\
             example.com##+js(rmnt.js, script, popunder)\n\
             example.com##+js(remove-node-text, script, /decodeURIComponent|popundersPerIP/i)\n\
             example.com##+js(remove-node-text, div, document.write)",
            &pack,
        );
        let (_, _, matching, incomplete, _) = page_resources_extended(&engine, "https://example.com/page");
        let patterns: Vec<String> = serde_json::from_str(&matching).unwrap();
        assert_eq!(patterns, vec!["document.write", "popunder"]);
        assert!(!incomplete);

        let (_, _, other_host, other_incomplete, _) = page_resources_extended(&engine, "https://other.test/page");
        assert_eq!(
            serde_json::from_str::<Vec<String>>(&other_host).unwrap(),
            Vec::<String>::new()
        );
        assert!(!other_incomplete);

        let excepted = engine_with_resource_pack(
            "example.com##+js(remove-node-text, script, document.write)\n\
             example.com#@#+js(remove-node-text, script, document.write)",
            &pack,
        );
        let (_, _, exception_patterns, exception_incomplete, _) =
            page_resources_extended(&excepted, "https://example.com/page");
        assert_eq!(
            serde_json::from_str::<Vec<String>>(&exception_patterns).unwrap(),
            Vec::<String>::new()
        );
        assert!(!exception_incomplete);

        let mut overflow_rules = String::new();
        for index in 0..33 {
            overflow_rules.push_str(&format!("example.com##+js(remove-node-text, script, text-{index})\n"));
        }
        let overflow = engine_with_resource_pack(&overflow_rules, &pack);
        let (_, _, overflow_patterns, overflow_incomplete, _) =
            page_resources_extended(&overflow, "https://example.com/page");
        assert!(overflow_patterns.is_empty());
        assert!(overflow_incomplete);
    }

    #[test]
    fn scriptlet_resources_must_be_function_form_without_permissions() {
        assert!(!has_function_declaration_shape(&base64("alert(1); function x() {}")));
        assert!(!has_function_declaration_shape(&base64("function x() {} alert(1)")));
        let statement = resource_pack(vec![scriptlet_resource("bad.js", vec![], "alert(1); function x() {}")]);
        assert!(validated_resource_storage(&statement).is_none());
        let trailing = resource_pack(vec![scriptlet_resource("bad.js", vec![], "function x() {} alert(1)")]);
        assert!(validated_resource_storage(&trailing).is_none());
        let permissioned = resource_pack(vec![Resource {
            permission: adblock::resources::PermissionMask::from_bits(1),
            ..scriptlet_resource("trusted.js", vec![], "function trusted() {}")
        }]);
        assert!(validated_resource_storage(&permissioned).is_none());
        let helper_statement = resource_pack(vec![Resource {
            kind: ResourceType::Mime(MimeType::FnJavascript),
            ..scriptlet_resource("helper.fn", vec![], "var leaked = 1;")
        }]);
        assert!(validated_resource_storage(&helper_statement).is_none());
        assert!(validated_resource_storage(&packaged_scriptlet_pack()).is_some());
    }

    #[test]
    fn reviewed_scriptlet_manifest_rejects_body_identity_alias_dependency_and_permission_tampering() {
        let original: serde_json::Value = serde_json::from_slice(include_bytes!(
            "../../../../Base/res/ladybird/content-blocking/scriptlet-resources.json"
        ))
        .unwrap();
        assert!(validated_resource_storage(&serde_json::to_vec(&original).unwrap()).is_some());

        let mut candidates = Vec::new();
        let mut body = original.clone();
        let multi_statement_body =
            "function ladybirdSetConstant(chain, rawValue) {}\nwindow.__tampered = function () {}";
        let encoded_multi_statement_body = base64(multi_statement_body);
        assert!(has_function_declaration_shape(&encoded_multi_statement_body));
        body["resources"][3]["content"] = serde_json::Value::String(encoded_multi_statement_body);
        candidates.push(body);
        let mut name = original.clone();
        name["resources"][3]["name"] = serde_json::Value::String("renamed.js".to_string());
        candidates.push(name);
        let mut mime = original.clone();
        mime["resources"][3]["kind"]["mime"] = serde_json::Value::String("text/plain".to_string());
        candidates.push(mime);
        let mut aliases = original.clone();
        aliases["resources"][3]["aliases"] = serde_json::json!(["set"]);
        candidates.push(aliases);
        let mut dependencies = original.clone();
        dependencies["resources"][9]["dependencies"] = serde_json::json!([]);
        candidates.push(dependencies);
        let mut permission = original.clone();
        permission["resources"][3]["permission"] = serde_json::json!(1);
        candidates.push(permission);
        let mut unknown = original;
        let mut unknown_entry = unknown["resources"][3].clone();
        unknown_entry["name"] = serde_json::Value::String("unreviewed.js".to_string());
        unknown["resources"].as_array_mut().unwrap().push(unknown_entry);
        candidates.push(unknown);
        let mut missing_helper = serde_json::from_slice::<serde_json::Value>(include_bytes!(
            "../../../../Base/res/ladybird/content-blocking/scriptlet-resources.json"
        ))
        .unwrap();
        missing_helper["resources"].as_array_mut().unwrap().remove(0);
        candidates.push(missing_helper);

        for candidate in candidates {
            assert!(validated_resource_storage(&serde_json::to_vec(&candidate).unwrap()).is_none());
        }
    }

    #[test]
    fn urlhaus_all_type_fixture_covers_documents_and_script_subresources() {
        let make_engine = |suffix: &str| {
            let mut filters = FilterSet::new(false);
            filters.add_filter_list(format!("||192.0.2.23^{suffix}\n"), Default::default());
            Engine::new_with_filter_set(filters)
        };
        let blocked = |engine: &Engine, url: &str, request_type: &str| {
            let request = Request::new(url, "https://example.test/page", request_type, "GET").unwrap();
            engine.check_network_request(&request).should_block()
        };

        let all_types = make_engine("$all");
        assert!(blocked(&all_types, "https://192.0.2.23/malware", "document"));
        assert!(blocked(&all_types, "https://192.0.2.23/payload.js", "script"));

        let previous_document_only = make_engine("$document");
        assert!(blocked(&previous_document_only, "https://192.0.2.23/malware", "document"));
        assert!(!blocked(&previous_document_only, "https://192.0.2.23/payload.js", "script"));
    }

    #[test]
    fn cosmetic_filter_validation_rejects_network_and_multiline_filters() {
        let valid = |filter: &str| rust_content_blocker_is_valid_cosmetic_filter(bytes(filter.as_bytes()));
        assert!(valid("example.com##.ad"));
        assert!(valid("example.com##div:has-text(x)"));
        assert!(!valid("||ads.example^"));
        assert!(!valid("example.com##.ad\nexample.com##.b"));
    }
}
