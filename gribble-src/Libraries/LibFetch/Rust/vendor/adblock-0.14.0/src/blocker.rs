//! Holds [`Blocker`], which handles all network-based adblocking queries.

use memchr::{memchr as find_char, memrchr as find_char_reverse};
use percent_encoding::percent_decode_str;
use serde::Serialize;
use std::borrow::Cow;
use std::collections::{BTreeSet, HashSet};
use std::ops::DerefMut;
use std::sync::OnceLock;

use crate::filters::fb_network_builder::NetworkFilterListId;
use crate::filters::filter_data_context::FilterDataContextRef;
use crate::filters::network::NetworkFilterMaskHelper;
use crate::network_filter_list::NetworkFilterList;
use crate::regex_manager::{RegexManager, RegexManagerDiscardPolicy};
use crate::request::Request;
use crate::resources::ResourceStorage;
use crate::sourcemap::FilterRuleDebugInfo;

const MAX_CSP_MATCHING_FILTERS: usize = 64;

fn decode_removeparam_value(value: &str) -> Cow<'_, str> {
    let bytes = value.as_bytes();
    let mut index = 0;
    while index < bytes.len() {
        if bytes[index] != b'%' {
            index += 1;
            continue;
        }
        if index + 2 >= bytes.len()
            || !bytes[index + 1].is_ascii_hexdigit()
            || !bytes[index + 2].is_ascii_hexdigit()
        {
            return Cow::Borrowed(value);
        }
        index += 3;
    }
    percent_decode_str(value)
        .decode_utf8()
        .unwrap_or_else(|_| Cow::Borrowed(value))
}

/// Describes how a particular network request should be handled.
#[derive(Debug, Serialize, Default)]
pub struct BlockerResult {
    /// Represents any matched blocking rule.
    /// If you just need to check whether or not to block the request, use
    /// [BlockerResult::should_block].
    ///
    /// If `Some`, the request should be blocked, but this may be invalidated
    /// if an exception was also matched.
    ///
    /// If debugging was _not_ enabled (see [`crate::FilterSet::new`]), rule
    /// info will be limited.
    pub filter: Option<FilterRuleDebugInfo>,
    /// Represents any matched exception rule.
    /// If `Some`, this means that there was a match, but the request should
    /// _not_ be blocked.
    ///
    /// If debugging was _not_ enabled (see [`crate::FilterSet::new`]), rule
    /// info will be limited.
    pub exception: Option<FilterRuleDebugInfo>,
    /// Important is used to signal that a rule with the `important` option
    /// matched. An `important` match means that exceptions should not apply
    /// and no further checking is neccesary--the request should be blocked
    /// (empty body or cancelled).
    ///
    /// Brave Browser keeps multiple instances of [`Blocker`], so `important`
    /// here is used to correct behaviour between them: checking should stop
    /// instead of moving to the next instance iff an `important` rule matched.
    pub important: bool,
    /// Specifies what to load instead of the original request, rather than
    /// just blocking it outright. This can come from a filter with a `redirect`
    /// or `redirect-rule` option. If present, the field will contain the body
    /// of the redirect to be injected.
    ///
    /// Note that the presence of a redirect does _not_ imply that the request
    /// should be blocked. The `redirect-rule` option can produce a redirection
    /// that's only applied if another blocking filter matches a request.
    pub redirect: Option<String>,
    /// `removeparam` may remove URL parameters. If the original request URL was
    /// modified at all, the new version will be here. This should be used
    /// as long as the request is not blocked.
    pub rewritten_url: Option<String>,
}

impl BlockerResult {
    /// Should the request be blocked?
    pub fn should_block(&self) -> bool {
        self.important || (self.filter.is_some() && self.exception.is_none())
    }
}

// only check for tags in tagged and exception rule buckets,
// pass empty set for the rest
fn get_no_tags() -> &'static HashSet<String> {
    static NO_TAGS: OnceLock<HashSet<String>> = OnceLock::new();
    NO_TAGS.get_or_init(&HashSet::new)
}

fn parse_removeparam_regex(expression: &str) -> Option<(&str, bool, bool)> {
    let (negated, expression) = if let Some(expression) = expression.strip_prefix("~/") {
        (true, expression)
    } else {
        (false, expression.strip_prefix('/')?)
    };
    let (pattern, case_insensitive) = if let Some(pattern) = expression.strip_suffix("/i") {
        (pattern, true)
    } else {
        (expression.strip_suffix('/')?, false)
    };
    Some((pattern, case_insensitive, negated))
}

/// Stores network filters for efficient querying.
pub struct Blocker {
    // Enabled tags are not serialized - when deserializing, tags of the existing
    // instance (the one we are recreating lists into) are maintained
    pub(crate) tags_enabled: HashSet<String>,
    // Not serialized
    #[cfg(feature = "single-thread")]
    pub(crate) regex_manager: std::cell::RefCell<RegexManager>,
    #[cfg(not(feature = "single-thread"))]
    pub(crate) regex_manager: std::sync::Mutex<RegexManager>,

    pub(crate) filter_data_context: FilterDataContextRef,
}

#[cfg(feature = "single-thread")]
pub(crate) type RegexManagerRef<'a> = std::cell::RefMut<'a, RegexManager>;
#[cfg(not(feature = "single-thread"))]
pub(crate) type RegexManagerRef<'a> = std::sync::MutexGuard<'a, RegexManager>;

impl Blocker {
    /// Decide if a network request (usually from WebRequest API) should be
    /// blocked, redirected or allowed.
    pub fn check(&self, request: &Request, resources: &ResourceStorage) -> BlockerResult {
        self.check_parameterised(request, resources, false, false)
    }

    /// Match only `$cname` exceptions against the original document URL. This
    /// is intentionally separate from ordinary request decisions; callers must
    /// retain the original document context and independently preserve
    /// important-rule precedence.
    pub fn check_cname_exception(&self, original_document_url: &str) -> bool {
        let Ok(request) = Request::new(original_document_url, original_document_url, "cname", "")
        else {
            return false;
        };
        let mut regex_manager = self.borrow_regex_manager();
        self.exceptions()
            .check(&request, &self.tags_enabled, &mut regex_manager)
            .is_some()
    }

    pub(crate) fn get_list(&self, id: NetworkFilterListId) -> NetworkFilterList<'_> {
        NetworkFilterList {
            list: self
                .filter_data_context
                .memory
                .root()
                .network_rules()
                .get(id as usize),
            filter_data_context: &self.filter_data_context,
        }
    }

    pub(crate) fn csp(&self) -> NetworkFilterList<'_> {
        self.get_list(NetworkFilterListId::Csp)
    }

    pub(crate) fn exceptions(&self) -> NetworkFilterList<'_> {
        self.get_list(NetworkFilterListId::Exceptions)
    }

    pub(crate) fn importants(&self) -> NetworkFilterList<'_> {
        self.get_list(NetworkFilterListId::Importants)
    }

    pub(crate) fn redirects(&self) -> NetworkFilterList<'_> {
        self.get_list(NetworkFilterListId::Redirects)
    }

    pub(crate) fn removeparam(&self) -> NetworkFilterList<'_> {
        self.get_list(NetworkFilterListId::RemoveParam)
    }

    pub(crate) fn filters(&self) -> NetworkFilterList<'_> {
        self.get_list(NetworkFilterListId::Filters)
    }

    pub(crate) fn generic_hide(&self) -> NetworkFilterList<'_> {
        self.get_list(NetworkFilterListId::GenericHide)
    }

    pub(crate) fn specific_hide(&self) -> NetworkFilterList<'_> {
        self.get_list(NetworkFilterListId::SpecificHide)
    }

    pub(crate) fn tagged_filters_all(&self) -> NetworkFilterList<'_> {
        self.get_list(NetworkFilterListId::TaggedFiltersAll)
    }

    /// Borrow mutable reference to the regex manager for the ['Blocker`].
    /// Only one caller can borrow the regex manager at a time.
    pub(crate) fn borrow_regex_manager(&self) -> RegexManagerRef<'_> {
        #[cfg(feature = "single-thread")]
        #[allow(unused_mut)]
        let mut manager = self.regex_manager.borrow_mut();
        #[cfg(not(feature = "single-thread"))]
        let mut manager = self.regex_manager.lock().unwrap();

        #[cfg(not(target_arch = "wasm32"))]
        manager.update_time();

        manager
    }

    pub fn check_generic_hide(&self, hostname_request: &Request) -> bool {
        let mut regex_manager = self.borrow_regex_manager();
        self.generic_hide()
            .check(hostname_request, &HashSet::new(), &mut regex_manager)
            .is_some()
    }

    pub fn check_specific_hide(&self, hostname_request: &Request) -> bool {
        let mut regex_manager = self.borrow_regex_manager();
        self.specific_hide()
            .check(hostname_request, &HashSet::new(), &mut regex_manager)
            .is_some()
    }

    #[cfg(test)]
    pub(crate) fn check_exceptions(&self, request: &Request) -> bool {
        let mut regex_manager = self.borrow_regex_manager();
        self.exceptions()
            .check(request, &HashSet::new(), &mut regex_manager)
            .is_some()
    }

    pub fn check_parameterised(
        &self,
        request: &Request,
        resources: &ResourceStorage,
        matched_rule: bool,
        force_check_exceptions: bool,
    ) -> BlockerResult {
        let mut regex_manager = self.borrow_regex_manager();
        if !request.is_supported {
            return BlockerResult::default();
        }

        // Check the filters in the following order:
        // 1. $important (not subject to exceptions)
        // 2. redirection ($redirect=resource)
        // 3. normal filters - if no match by then
        // 4. exceptions - if any non-important match of forced

        // Always check important filters
        let important_filter = self
            .importants()
            .check(request, get_no_tags(), &mut regex_manager);

        // only check the rest of the rules if not previously matched
        let filter = if important_filter.is_none() && !matched_rule {
            self.tagged_filters_all()
                .check(request, &self.tags_enabled, &mut regex_manager)
                .or_else(|| {
                    self.filters()
                        .check(request, get_no_tags(), &mut regex_manager)
                })
        } else {
            important_filter
        };

        let exception = match filter.as_ref() {
            // if no other rule matches, only check exceptions if forced to
            None if matched_rule || force_check_exceptions => {
                self.exceptions()
                    .check(request, &self.tags_enabled, &mut regex_manager)
            }
            None => None,
            // If matched an important filter, exceptions don't atter
            Some(f) if f.filter_mask.is_important() => None,
            Some(_) => self
                .exceptions()
                .check(request, &self.tags_enabled, &mut regex_manager),
        };

        let redirect_filters =
            self.redirects()
                .check_all(request, get_no_tags(), regex_manager.deref_mut());

        // Extract the highest priority redirect directive.
        // 1. Exceptions - can bail immediately if found
        // 2. Find highest priority non-exception redirect
        let redirect_resource = {
            let mut exceptions = vec![];
            for redirect_filter in redirect_filters.iter() {
                if redirect_filter.filter_mask.is_exception()
                    && let Some(redirect) = redirect_filter.modifier_option.as_ref()
                {
                    exceptions.push(redirect);
                }
            }
            let mut resource_and_priority = None;
            for redirect_filter in redirect_filters.iter() {
                if !redirect_filter.filter_mask.is_exception()
                    && let Some(redirect) = redirect_filter.modifier_option.as_ref()
                    // Redirect exceptions cancel a matching normal redirect
                    // directive, but uBO's important realm takes precedence
                    // over exceptions, just as it does for blocking filters.
                    && (redirect_filter.filter_mask.is_important() || !exceptions.contains(&redirect))
                {
                    // parse redirect + priority
                    let (resource, priority) =
                        if let Some(idx) = find_char_reverse(b':', redirect.as_bytes()) {
                            let priority_str = &redirect[idx + 1..];
                            let resource = &redirect[..idx];
                            if let Ok(priority) = priority_str.parse::<i32>() {
                                (resource, priority)
                            } else {
                                (&redirect[..], 0)
                            }
                        } else {
                            (&redirect[..], 0)
                        };
                    if let Some((_, p1)) = resource_and_priority {
                        if priority > p1 {
                            resource_and_priority = Some((resource, priority));
                        }
                    } else {
                        resource_and_priority = Some((resource, priority));
                    }
                }
            }
            resource_and_priority.map(|(r, _)| r)
        };

        let redirect: Option<String> = redirect_resource.and_then(|resource_name| {
            resources.get_redirect_resource(resource_name).or({
                // It's acceptable to pass no redirection if no matching resource is loaded.
                // TODO - it may be useful to return a status flag to indicate that this occurred.
                #[cfg(test)]
                eprintln!("Matched rule with redirect option but did not find corresponding resource to send");
                None
            })
        });

        let important = filter.is_some()
            && filter
                .as_ref()
                .map(|f| f.filter_mask.is_important())
                .unwrap_or_else(|| false);

        let rewritten_url = if important {
            None
        } else {
            Self::apply_removeparam(&self.removeparam(), request, regex_manager.deref_mut())
        };

        // If something has already matched before but we don't know what, still return a match
        let fallback_match = if matched_rule {
            Some(FilterRuleDebugInfo::default())
        } else {
            None
        };

        BlockerResult {
            filter: filter
                .map(|f| f.debug_data.unwrap_or(FilterRuleDebugInfo::default()))
                .or(fallback_match),
            exception: exception.map(|f| f.debug_data.unwrap_or(FilterRuleDebugInfo::default())),
            important,
            redirect,
            rewritten_url,
        }
    }

    fn apply_removeparam(
        removeparam_filters: &NetworkFilterList,
        request: &Request,
        regex_manager: &mut RegexManager,
    ) -> Option<String> {
        const MAX_QUERY_BYTES: usize = 16 * 1024;
        const MAX_QUERY_PAIRS: usize = 256;
        const MAX_ACTIVE_REMOVE_PARAMS: usize = 128;
        const MAX_ACTIVE_REMOVE_PARAM_REGEXES: usize = 16;
        const MAX_REMOVE_PARAM_REGEX_BYTES: usize = 128;

        /// Represents an `&`-separated argument from a URL query parameter string
        enum QParam<'a> {
            /// Just a key, e.g. `...&key&...`
            KeyOnly(&'a str),
            /// Key-value pair separated by an equal sign, e.g. `...&key=value&...`
            KeyValue(&'a str, &'a str),
        }

        impl std::fmt::Display for QParam<'_> {
            fn fmt(&self, f: &mut std::fmt::Formatter<'_>) -> std::fmt::Result {
                match self {
                    Self::KeyOnly(k) => write!(f, "{k}"),
                    Self::KeyValue(k, v) => write!(f, "{k}={v}"),
                }
            }
        }

        let url = &request.original_url;
        // Only check for removeparam if there's a query string in the request URL
        let query_index = find_char(b'?', url.as_bytes());
        let fragment_index = find_char(b'#', url.as_bytes());
        if let Some(i) = query_index.filter(|query_index| {
            fragment_index.is_none_or(|fragment_index| *query_index < fragment_index)
        }) {
            // String indexing safety: indices come from `.len()` or `find_char` on individual ASCII
            // characters (1 byte each), some plus 1.
            let params_start = i + 1;
            let hash_index = fragment_index.unwrap_or(url.len());
            let qparams = &url[params_start..hash_index];
            if qparams.is_empty() {
                return None;
            }
            // Keep removeparam work bounded before allocating a parameter vector or decoded
            // values. On overflow, preserve the original request unchanged.
            if qparams.len() > MAX_QUERY_BYTES || qparams.split('&').count() > MAX_QUERY_PAIRS {
                return None;
            }
            let mut params: Vec<(QParam, bool)> = qparams
                .split('&')
                .map(|pair| {
                    if let Some((k, v)) = pair.split_once('=') {
                        QParam::KeyValue(k, v)
                    } else {
                        QParam::KeyOnly(pair)
                    }
                })
                .map(|param| (param, true))
                .collect();

            let Some(filters) = removeparam_filters.check_all_bounded(
                request,
                get_no_tags(),
                regex_manager,
                MAX_ACTIVE_REMOVE_PARAMS,
            ) else {
                return None;
            };
            let mut normal_removeparams = std::collections::HashSet::new();
            let mut important_removeparams = std::collections::HashSet::new();
            let mut exception_removeparams = std::collections::HashSet::new();
            for filter in filters {
                let Some(removeparam) = filter.modifier_option else {
                    continue;
                };
                if filter.filter_mask.is_exception() {
                    exception_removeparams.insert(removeparam);
                } else if filter.filter_mask.is_important() {
                    important_removeparams.insert(removeparam);
                } else {
                    normal_removeparams.insert(removeparam);
                }
            }

            // Match uBO's modifier precedence: an empty exception cancels all matching
            // non-important removeparam directives, but has no effect without one and
            // cannot suppress an important directive. A named exception cancels only the
            // corresponding literal-name directive.
            if exception_removeparams.contains("") && !normal_removeparams.is_empty() {
                normal_removeparams.clear();
            } else {
                normal_removeparams.retain(|name| !exception_removeparams.contains(name));
            }
            normal_removeparams.extend(important_removeparams);

            if normal_removeparams.len() > MAX_ACTIVE_REMOVE_PARAMS {
                return None;
            }

            let mut compiled_patterns = Vec::new();
            for expression in &normal_removeparams {
                if let Some((pattern, case_insensitive, _)) = parse_removeparam_regex(expression) {
                    if pattern.len() > MAX_REMOVE_PARAM_REGEX_BYTES
                        || compiled_patterns.len() >= MAX_ACTIVE_REMOVE_PARAM_REGEXES
                    {
                        return None;
                    }
                    let Some(regex) = regex_manager.removeparam_regex(pattern, case_insensitive)
                    else {
                        return None;
                    };
                    compiled_patterns.push((expression.clone(), regex));
                }
            }

            let mut rewrite = false;
            for removeparam in normal_removeparams {
                let removeparam = removeparam.as_str();
                let (is_negated_literal, literal) = match removeparam.strip_prefix('~') {
                    Some(literal) => (true, literal),
                    None => (false, removeparam),
                };
                let is_negated_regex =
                    parse_removeparam_regex(removeparam).is_some_and(|(_, _, negated)| negated);
                let regex = compiled_patterns
                    .iter()
                    .find(|(expression, _)| expression == removeparam)
                    .map(|(_, regex)| regex);
                params.iter_mut().for_each(|(param, include)| {
                    let (key, value) = match param {
                        QParam::KeyOnly(key) => (*key, ""),
                        QParam::KeyValue(key, value) => (*key, *value),
                    };
                    let matches = if !is_negated_literal && removeparam.is_empty() {
                        true
                    } else if let Some(regex) = regex {
                        // uBO tests the raw key and a decodeURIComponent(value) result.
                        // Invalid UTF-8 percent sequences fall back to the raw value.
                        let decoded = decode_removeparam_value(value);
                        let value = decoded.as_ref();
                        // JavaScript regexes without `u` operate on UTF-16 code units while
                        // Rust's regex operates on Unicode scalar values. Skip a parameter
                        // containing a non-BMP scalar rather than applying different semantics.
                        if key
                            .chars()
                            .chain(value.chars())
                            .any(|character| character.len_utf16() > 1)
                        {
                            return;
                        }
                        let mut input = String::with_capacity(key.len() + 1 + value.len());
                        input.push_str(key);
                        input.push('=');
                        input.push_str(value);
                        let regex_matches = regex.is_match(input.as_bytes());
                        if is_negated_regex {
                            !regex_matches
                        } else {
                            regex_matches
                        }
                    } else {
                        let key_matches = key == literal;
                        if is_negated_literal {
                            !key_matches
                        } else {
                            key_matches
                        }
                    };
                    if matches {
                        *include = false;
                        rewrite = true;
                    }
                });
            }
            if rewrite {
                let p = itertools::join(
                    params
                        .into_iter()
                        .filter(|(_, include)| *include)
                        .map(|(param, _)| param),
                    "&",
                );
                let new_param_str = if p.is_empty() {
                    String::from("")
                } else {
                    format!("?{p}")
                };
                Some(format!(
                    "{}{}{}",
                    &url[0..i],
                    new_param_str,
                    &url[hash_index..]
                ))
            } else {
                None
            }
        } else {
            None
        }
    }

    /// Given a "main_frame" or "subdocument" request, check if some content security policies
    /// should be injected in the page.
    pub fn get_csp_policies(&self, request: &Request) -> Option<Vec<String>> {
        use crate::request::RequestType;

        if request.request_type != RequestType::Document
            && request.request_type != RequestType::Subdocument
        {
            return None;
        }

        let mut regex_manager = self.borrow_regex_manager();
        let Some(filters) = self.csp().check_all_bounded(
            request,
            &self.tags_enabled,
            &mut regex_manager,
            MAX_CSP_MATCHING_FILTERS,
        ) else {
            // Applying a partial set could omit a matching exception or
            // important rule. Use a restrictive policy instead of publishing
            // a partial result when the bounded match set overflows.
            return Some(vec!["default-src 'none'".to_string()]);
        };

        if filters.is_empty() {
            return None;
        }

        let mut disabled_directives: BTreeSet<&str> = BTreeSet::new();
        let mut enabled_directives: BTreeSet<&str> = BTreeSet::new();
        let mut important_directives: BTreeSet<&str> = BTreeSet::new();
        let mut disable_all_non_important = false;

        for filter in filters.iter() {
            if filter.filter_mask.is_exception() {
                if let Some(csp_directive) = &filter.modifier_option {
                    disabled_directives.insert(csp_directive);
                } else {
                    // A CSP exception without a value disables normal CSP
                    // filters, but cannot override important filters.
                    disable_all_non_important = true;
                }
            } else {
                if let Some(csp_directive) = &filter.modifier_option {
                    if filter.filter_mask.is_important() {
                        important_directives.insert(csp_directive);
                    } else {
                        enabled_directives.insert(csp_directive);
                    }
                }
            }
        }

        let remaining_directives = enabled_directives
            .difference(&disabled_directives)
            .filter(|_| !disable_all_non_important)
            .copied()
            .chain(important_directives.iter().copied())
            .collect::<BTreeSet<_>>();
        let policies = remaining_directives
            .into_iter()
            .map(str::to_string)
            .collect::<Vec<_>>();
        (!policies.is_empty()).then_some(policies)
    }

    pub(crate) fn from_context(filter_data_context: FilterDataContextRef) -> Self {
        Self {
            filter_data_context,
            tags_enabled: HashSet::new(),
            regex_manager: Default::default(),
        }
    }

    #[cfg(test)]
    pub fn new(network_filters: impl IntoIterator<Item = impl AsRef<str>>) -> Self {
        let mut filter_set = crate::FilterSet::new(false);
        filter_set.add_filters(network_filters, Default::default());
        let engine = crate::engine::Engine::new_with_filter_set(filter_set);
        Self::from_context(engine.filter_data_context())
    }

    #[cfg(test)]
    pub fn new_debug(network_filters: impl IntoIterator<Item = impl AsRef<str>>) -> Self {
        let mut filter_set = crate::FilterSet::new(true);
        filter_set.add_filters(network_filters, Default::default());
        let engine = crate::engine::Engine::new_with_filter_set(filter_set);
        Self::from_context(engine.filter_data_context())
    }

    #[cfg(test)]
    pub fn new_with_list_text(text: String) -> Self {
        let mut filter_set = crate::FilterSet::new(false);
        filter_set.add_filter_list(text, Default::default());
        let engine = crate::engine::Engine::new_with_filter_set(filter_set);
        Self::from_context(engine.filter_data_context())
    }

    pub fn use_tags(&mut self, tags: &[&str]) {
        let tag_set: HashSet<String> = tags.iter().map(|&t| String::from(t)).collect();
        self.tags_with_set(tag_set);
    }

    pub fn enable_tags(&mut self, tags: &[&str]) {
        let tag_set: HashSet<String> = tags
            .iter()
            .map(|&t| String::from(t))
            .collect::<HashSet<_>>()
            .union(&self.tags_enabled)
            .cloned()
            .collect();
        self.tags_with_set(tag_set);
    }

    pub fn disable_tags(&mut self, tags: &[&str]) {
        let tag_set: HashSet<String> = self
            .tags_enabled
            .difference(&tags.iter().map(|&t| String::from(t)).collect())
            .cloned()
            .collect();
        self.tags_with_set(tag_set);
    }

    fn tags_with_set(&mut self, tags_enabled: HashSet<String>) {
        self.tags_enabled = tags_enabled;
    }

    pub fn tags_enabled(&self) -> Vec<String> {
        self.tags_enabled.iter().cloned().collect()
    }

    pub fn set_regex_discard_policy(&self, new_discard_policy: RegexManagerDiscardPolicy) {
        let mut regex_manager = self.borrow_regex_manager();
        regex_manager.set_discard_policy(new_discard_policy);
    }

    #[cfg(feature = "debug-info")]
    pub fn discard_regex(&self, regex_id: u64) {
        let mut regex_manager = self.borrow_regex_manager();
        regex_manager.discard_regex(regex_id);
    }

    #[cfg(feature = "debug-info")]
    pub fn get_regex_debug_info(&self) -> crate::regex_manager::RegexDebugInfo {
        let regex_manager = self.borrow_regex_manager();
        regex_manager.get_debug_info()
    }
}

#[cfg(test)]
#[path = "../tests/unit/blocker.rs"]
mod unit_tests;
