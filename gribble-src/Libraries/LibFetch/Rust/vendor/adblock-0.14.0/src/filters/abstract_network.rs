use super::network::NetworkFilterError;

use regex::{Regex, bytes::RegexBuilder as BytesRegexBuilder};
use std::sync::LazyLock;

/// Literal parameter names, their negated form, and bounded `/pattern/` or `/pattern/i` forms
/// (including the negated regex form) are supported. Other modifiers remain unsupported.
static VALID_PARAM: LazyLock<Regex> = LazyLock::new(|| Regex::new(r"^[a-zA-Z0-9_\-]+$").unwrap());

const MAX_REMOVEPARAM_REGEX_BYTES: usize = 128;
const MAX_REMOVEPARAM_REGEX_SIZE: usize = 256 * 1024;

fn is_valid_removeparam_regex(value: &str) -> bool {
    let Some(value) = value.strip_prefix('/') else {
        return false;
    };
    let (pattern, case_insensitive) = if let Some(value) = value.strip_suffix("/i") {
        (value, true)
    } else if let Some(value) = value.strip_suffix('/') {
        (value, false)
    } else {
        return false;
    };
    if pattern.is_empty()
        || pattern.len() > MAX_REMOVEPARAM_REGEX_BYTES
        || pattern.contains('/')
        || pattern.bytes().any(|byte| byte.is_ascii_control())
    {
        return false;
    }

    let mut builder = BytesRegexBuilder::new(pattern);
    builder
        .unicode(false)
        .case_insensitive(case_insensitive)
        .size_limit(MAX_REMOVEPARAM_REGEX_SIZE)
        .dfa_size_limit(MAX_REMOVEPARAM_REGEX_SIZE);
    builder.build().is_ok()
}

#[derive(Clone, Copy)]
pub(crate) enum NetworkFilterLeftAnchor {
    /// A `||` token, which represents a match to the start of a domain or subdomain segment.
    DoublePipe,
    /// A `|` token, which represents a match to the exact start of the URL.
    SinglePipe,
}

#[derive(Clone, Copy)]
pub(crate) enum NetworkFilterRightAnchor {
    /// A `|` token, which represents a match to the exact end of the URL.
    SinglePipe,
}

/// Pattern for a network filter, describing what URLs to match against.
#[derive(Clone)]
pub(crate) struct NetworkFilterPattern {
    pub(crate) left_anchor: Option<NetworkFilterLeftAnchor>,
    pub(crate) start: usize,
    pub(crate) end: usize,
    pub(crate) right_anchor: Option<NetworkFilterRightAnchor>,
}

#[derive(Clone, Copy)]
pub(crate) enum HttpMethod {
    Connect,
    Delete,
    Get,
    Head,
    Options,
    Patch,
    Post,
    Put,
}

/// Parses a pipe-delimited string of domains into a vector of domain entries with negation flags.
/// Splits the input string by '|', strips '~' prefixes to mark negated domains,
/// and filters out entries that are regex patterns.
fn parse_pipe_delimited_domains<'a>(
    value: &'a str,
) -> Result<Vec<(bool, &'a str)>, NetworkFilterError> {
    let mut domains = Vec::new();
    for entry in value.split('|') {
        if entry.is_empty() {
            return Err(NetworkFilterError::InvalidSourceDomainEntry);
        }
        let (included, domain) = match entry.strip_prefix('~') {
            Some(domain) => (false, domain),
            None => (true, entry),
        };
        if domain.is_empty() {
            return Err(NetworkFilterError::InvalidSourceDomainEntry);
        }

        // Positive regex entries were historically skipped by this host-hash matcher. Keep
        // that behavior for compatibility; a negated unsupported entry is unsafe to ignore
        // because doing so removes an exclusion and can broaden a blocking rule.
        let is_slash_regex = domain.starts_with('/') && domain.ends_with('/');
        if is_slash_regex {
            if !included {
                return Err(NetworkFilterError::InvalidSourceDomainEntry);
            }
            continue;
        }
        if domain.contains('*') {
            // The only supported wildcard-shaped source term is uBO's entity
            // form: a nonempty hostname prefix followed by `.*`. A bare `.*`
            // has ambiguous universal semantics and remains fail-closed.
            let Some(prefix) = domain.strip_suffix(".*") else {
                return Err(NetworkFilterError::InvalidSourceDomainEntry);
            };
            if prefix.is_empty() || !is_valid_source_hostname(prefix) {
                return Err(NetworkFilterError::InvalidSourceDomainEntry);
            }
        } else if !is_valid_source_hostname(domain) {
            return Err(NetworkFilterError::InvalidSourceDomainEntry);
        }
        domains.push((included, domain));
    }
    if domains.is_empty() {
        return Err(NetworkFilterError::NoSupportedDomains);
    }
    Ok(domains)
}

fn is_valid_source_hostname(domain: &str) -> bool {
    if domain.is_empty() || domain.starts_with('.') || domain.ends_with('.') {
        return false;
    }
    if domain.starts_with('[') && domain.ends_with(']') {
        return domain[1..domain.len() - 1]
            .parse::<std::net::Ipv6Addr>()
            .is_ok();
    }
    if domain.parse::<std::net::Ipv4Addr>().is_ok() {
        return true;
    }
    let Ok(ascii) = super::network::decode_hostname(domain.as_bytes()) else {
        return false;
    };
    !ascii.is_empty()
        && ascii.len() <= 253
        && ascii.split('.').all(|label| {
            !label.is_empty()
                && label.len() <= 63
                && !label.starts_with('-')
                && !label.ends_with('-')
                && label
                    .bytes()
                    .all(|byte| byte.is_ascii_alphanumeric() || byte == b'-')
        })
}

fn parse_denyallow_domains(value: &str) -> Result<Vec<String>, NetworkFilterError> {
    if value.is_empty() {
        return Err(NetworkFilterError::EmptyDenyallow);
    }

    value
        .split('|')
        .map(|domain| {
            if domain.is_empty()
                || domain.starts_with('~')
                || domain.starts_with('.')
                || domain.ends_with('.')
                || domain.contains('*')
                || domain.starts_with('/')
                || domain.ends_with('/')
            {
                return Err(NetworkFilterError::InvalidDenyallowDomain);
            }

            let ascii = if domain.starts_with('[') && domain.ends_with(']') {
                let ipv6 = domain[1..domain.len() - 1]
                    .parse::<std::net::Ipv6Addr>()
                    .map_err(|_| NetworkFilterError::InvalidDenyallowDomain)?;
                format!("[{ipv6}]")
            } else if let Ok(ipv4) = domain.parse::<std::net::Ipv4Addr>() {
                ipv4.to_string()
            } else {
                super::network::decode_hostname(domain.as_bytes())?.into_owned()
            };
            if ascii.is_empty()
                || ascii.len() > 253
                || (!ascii.starts_with('[')
                    && ascii.split('.').any(|label| {
                        label.is_empty()
                            || label.len() > 63
                            || label.starts_with('-')
                            || label.ends_with('-')
                            || !label
                                .bytes()
                                .all(|byte| byte.is_ascii_alphanumeric() || byte == b'-')
                    }))
            {
                return Err(NetworkFilterError::InvalidDenyallowDomain);
            }
            Ok(ascii)
        })
        .collect()
}

/// Parse the bounded hostname and entity subset of `$to=`. Unlike `domain=`, these
/// restrictions match the request destination. Regex and non-terminal wildcard forms
/// are rejected rather than silently omitted.
fn parse_to_domains(value: &str) -> Result<Vec<(bool, &str)>, NetworkFilterError> {
    if value.is_empty() {
        return Err(NetworkFilterError::EmptyTo);
    }

    value
        .split('|')
        .map(|entry| {
            let (include, domain) = match entry.strip_prefix('~') {
                Some(domain) => (false, domain),
                None => (true, entry),
            };
            if domain.is_empty()
                || domain.starts_with('.')
                || domain.starts_with('/')
                || domain.ends_with('/')
            {
                return Err(NetworkFilterError::InvalidToDomain);
            }

            let entity_prefix = domain.strip_suffix(".*");
            let value = entity_prefix.unwrap_or(domain);
            if value.is_empty()
                || value.contains('*')
                || value.ends_with('.')
                || !is_valid_source_hostname(value)
            {
                return Err(NetworkFilterError::InvalidToDomain);
            }

            let is_ipv6 = value.starts_with('[') && value.ends_with(']');
            let canonical = if is_ipv6 {
                value[1..value.len() - 1]
                    .parse::<std::net::Ipv6Addr>()
                    .map_err(|_| NetworkFilterError::InvalidToDomain)?
                    .to_string()
            } else if let Ok(ipv4) = value.parse::<std::net::Ipv4Addr>() {
                ipv4.to_string()
            } else {
                super::network::decode_hostname(value.as_bytes())?.into_owned()
            };
            if canonical.is_empty()
                || canonical.len() > 253
                || (!is_ipv6
                    && canonical.split('.').any(|label| {
                        label.is_empty()
                            || label.len() > 63
                            || label.starts_with('-')
                            || label.ends_with('-')
                            || !label
                                .bytes()
                                .all(|byte| byte.is_ascii_alphanumeric() || byte == b'-')
                    }))
            {
                return Err(NetworkFilterError::InvalidToDomain);
            }
            Ok((include, domain))
        })
        .collect()
}

/// Any option that appears on the right side of a network filter as initiated by a `$` character.
/// All `bool` arguments below are `true` if the option stands alone, or `false` if the option is
/// negated using a prepended `~`.
#[derive(Clone)]
pub(crate) enum NetworkFilterOption<'a> {
    Domain(Vec<(bool, &'a str)>),
    To(Vec<(bool, &'a str)>),
    Denyallow(Vec<String>),
    Badfilter,
    Important,
    MatchCase,
    ThirdParty(bool),
    FirstParty(bool),
    /// Requires request hostname equality (strict1p) or inequality (strict3p).
    StrictParty(bool),
    Tag(&'a str),
    /// Block the matching request and redirect it to the packaged empty resource.
    /// This is the uBO `$empty` shorthand and is valid only on blocking filters.
    Empty,
    Redirect(&'a str),
    RedirectRule(&'a str),
    Csp(Option<&'a str>),
    Removeparam(&'a str),
    Generichide,
    Specifichide,
    Elemhide,
    /// Exception-only modifier for matching an original document URL in a
    /// CNAME alias check. This is not a network request content type.
    Cname,
    Document,
    Image(bool),
    Media(bool),
    Object(bool),
    Other(bool),
    Ping(bool),
    Popup(bool),
    InlineFont(bool),
    InlineScript(bool),
    Script(bool),
    Stylesheet(bool),
    Subdocument(bool),
    XmlHttpRequest(bool),
    Websocket(bool),
    Font(bool),
    All,
    Method(Vec<(bool, HttpMethod)>),
}

impl NetworkFilterOption<'_> {
    pub fn is_content_type(&self) -> bool {
        matches!(
            self,
            Self::Document
                | Self::Image(..)
                | Self::Media(..)
                | Self::Object(..)
                | Self::Other(..)
                | Self::Ping(..)
                | Self::Popup(..)
                | Self::InlineFont(..)
                | Self::Script(..)
                | Self::Stylesheet(..)
                | Self::Subdocument(..)
                | Self::XmlHttpRequest(..)
                | Self::Websocket(..)
                | Self::Font(..)
                | Self::All
                | Self::InlineScript(..)
        )
    }

    pub fn is_redirection(&self) -> bool {
        matches!(
            self,
            Self::Empty | Self::Redirect(..) | Self::RedirectRule(..)
        )
    }
}

/// Abstract syntax representation of a network filter. This representation can fully specify the
/// string representation of a filter as written, with the exception of aliased options like `1p`
/// or `ghide`. This allows separation of concerns between parsing and interpretation.
pub(crate) struct AbstractNetworkFilter<'a> {
    pub(crate) exception: bool,
    pub(crate) pattern: NetworkFilterPattern,
    pub(crate) options: Option<Vec<NetworkFilterOption<'a>>>,
}

impl AbstractNetworkFilter<'_> {
    pub(crate) fn parse<'a>(
        line: &'a str,
    ) -> Result<AbstractNetworkFilter<'a>, NetworkFilterError> {
        let mut filter_index_start: usize = 0;
        let mut filter_index_end: usize = line.len();

        let mut exception = false;
        if line.starts_with("@@") {
            filter_index_start += 2;
            exception = true;
        }

        let mut options = None;
        if let Some((options_index, _)) = line.match_indices('$').next_back() {
            let raw_options = &line[options_index + 1..];
            match parse_filter_options(raw_options) {
                Ok(parsed_options) => {
                    filter_index_end = options_index;
                    options = Some(parsed_options);
                }
                Err(original_error) => {
                    // A final `$` followed by `/` (or `/i`) can be the end anchor inside
                    // `$removeparam=/...$/[i]`. Recover only that specific grammar. Do not
                    // reinterpret arbitrary malformed option suffixes as filter text.
                    if raw_options == "/"
                        || raw_options == "/i"
                        || raw_options.starts_with("/,")
                        || raw_options.starts_with("/i,")
                    {
                        let mut recovered = None;
                        for (candidate_index, _) in line.match_indices('$') {
                            if candidate_index >= options_index {
                                break;
                            }
                            let Ok(candidate_options) =
                                parse_filter_options(&line[candidate_index + 1..])
                            else {
                                continue;
                            };
                            let has_anchored_removeparam = candidate_options.iter().any(|option| {
                                matches!(option, NetworkFilterOption::Removeparam(value)
                                    if (value.starts_with('/') || value.starts_with("~/"))
                                        && (value.ends_with("$/") || value.ends_with("$/i")))
                            });
                            if has_anchored_removeparam {
                                recovered = Some((candidate_index, candidate_options));
                                break;
                            }
                        }
                        if let Some((candidate_index, candidate_options)) = recovered {
                            filter_index_end = candidate_index;
                            options = Some(candidate_options);
                        } else {
                            return Err(original_error);
                        }
                    } else {
                        return Err(original_error);
                    }
                }
            }
        }

        let left_anchor = if line[filter_index_start..].starts_with("||") {
            filter_index_start += 2;
            Some(NetworkFilterLeftAnchor::DoublePipe)
        } else if line[filter_index_start..].starts_with('|') {
            filter_index_start += 1;
            Some(NetworkFilterLeftAnchor::SinglePipe)
        } else {
            None
        };

        let right_anchor = if filter_index_end > 0
            && filter_index_end > filter_index_start
            && line[..filter_index_end].ends_with('|')
        {
            filter_index_end -= 1;
            Some(NetworkFilterRightAnchor::SinglePipe)
        } else {
            None
        };

        Ok(AbstractNetworkFilter {
            exception,
            pattern: NetworkFilterPattern {
                left_anchor,
                start: filter_index_start,
                end: filter_index_end,
                right_anchor,
            },
            options,
        })
    }
}

fn parse_filter_options<'a>(
    raw_options: &'a str,
) -> Result<Vec<NetworkFilterOption<'a>>, NetworkFilterError> {
    let mut result = vec![];

    for raw_option in raw_options.split(',') {
        // uBlock Origin uses underscore-only padding between modifiers in long rules.
        // Check the raw token so negated, valued and unknown options still fail closed.
        if !raw_option.is_empty() && raw_option.bytes().all(|b| b == b'_') {
            continue;
        }

        // Check for negation: ~option
        let negation = raw_option.starts_with('~');
        let maybe_negated_option = raw_option.trim_start_matches('~');

        // Check for options: option=value1|value2
        let mut option_and_values = maybe_negated_option.splitn(2, '=');
        let option = option_and_values.next().unwrap();
        let maybe_value = option_and_values.next();
        let has_value = maybe_value.is_some();
        let value = maybe_value.unwrap_or_default();

        result.push(match (option, negation) {
            ("domain", _) | ("from", _) => {
                NetworkFilterOption::Domain(parse_pipe_delimited_domains(value)?)
            }
            ("to", true) => return Err(NetworkFilterError::NegatedTo),
            ("to", false) => NetworkFilterOption::To(parse_to_domains(value)?),
            ("denyallow", true) => return Err(NetworkFilterError::NegatedDenyallow),
            ("denyallow", false) => NetworkFilterOption::Denyallow(parse_denyallow_domains(value)?),
            ("badfilter", true) => return Err(NetworkFilterError::NegatedBadFilter),
            ("badfilter", false) => NetworkFilterOption::Badfilter,
            ("important", true) => return Err(NetworkFilterError::NegatedImportant),
            ("important", false) => NetworkFilterOption::Important,
            ("match-case", true) => return Err(NetworkFilterError::NegatedOptionMatchCase),
            ("match-case", false) => NetworkFilterOption::MatchCase,
            ("third-party", negated) | ("3p", negated) => NetworkFilterOption::ThirdParty(!negated),
            ("first-party", negated) | ("1p", negated) => NetworkFilterOption::FirstParty(!negated),
            ("strict1p", true)
            | ("strict-first-party", true)
            | ("strict3p", true)
            | ("strict-third-party", true) => {
                return Err(NetworkFilterError::NegatedStrictParty);
            }
            ("strict1p", false) | ("strict-first-party", false) if !has_value => {
                NetworkFilterOption::StrictParty(true)
            }
            ("strict3p", false) | ("strict-third-party", false) if !has_value => {
                NetworkFilterOption::StrictParty(false)
            }
            ("strict1p", false)
            | ("strict-first-party", false)
            | ("strict3p", false)
            | ("strict-third-party", false) => {
                return Err(NetworkFilterError::StrictPartyValueUnsupported);
            }
            ("tag", true) => return Err(NetworkFilterError::NegatedTag),
            ("tag", false) => NetworkFilterOption::Tag(value),
            ("empty", true) => return Err(NetworkFilterError::NegatedRedirection),
            ("empty", false) if !has_value => NetworkFilterOption::Empty,
            ("empty", false) => return Err(NetworkFilterError::EmptyValueUnsupported),
            // `rewrite` is the ABP-syntax alias for `redirect`. The `abp-resource:`-prefixed
            // values it uses are shipped by uBO as aliases of the corresponding redirect
            // resources, so no further translation is needed here.
            ("redirect", true) | ("rewrite", true) => {
                return Err(NetworkFilterError::NegatedRedirection);
            }
            ("redirect", false) | ("rewrite", false) => {
                // Ignore this filter if no redirection resource is specified
                if value.is_empty() {
                    return Err(NetworkFilterError::EmptyRedirection);
                }

                NetworkFilterOption::Redirect(value)
            }
            ("redirect-rule", true) => return Err(NetworkFilterError::NegatedRedirection),
            ("redirect-rule", false) => {
                if value.is_empty() {
                    return Err(NetworkFilterError::EmptyRedirection);
                }

                NetworkFilterOption::RedirectRule(value)
            }
            ("csp", _) => {
                NetworkFilterOption::Csp(if !value.is_empty() { Some(value) } else { None })
            }
            ("removeparam", true) => return Err(NetworkFilterError::NegatedRemoveparam),
            ("removeparam", false) => {
                // An empty ordinary value removes all query parameters. The empty
                // exception form is handled as a modifier-wide cancellation below.
                let valid_value = if let Some(negated) = value.strip_prefix('~') {
                    // Consume one negation prefix. Repeated `~` is rejected; a following
                    // slash-delimited regex uses the same strict size/syntax limits as a positive regex.
                    !negated.starts_with('~')
                        && if negated.starts_with('/') {
                            is_valid_removeparam_regex(negated)
                        } else {
                            negated.is_empty() || VALID_PARAM.is_match(negated)
                        }
                } else {
                    value.is_empty()
                        || VALID_PARAM.is_match(value)
                        || is_valid_removeparam_regex(value)
                };
                if !valid_value {
                    return Err(NetworkFilterError::RemoveparamRegexUnsupported);
                }
                NetworkFilterOption::Removeparam(value)
            }
            ("generichide", true) | ("ghide", true) => {
                return Err(NetworkFilterError::NegatedGenericHide);
            }
            ("generichide", false) | ("ghide", false) if value.is_empty() => {
                NetworkFilterOption::Generichide
            }
            ("generichide", false) | ("ghide", false) => {
                return Err(NetworkFilterError::CosmeticHideValueUnsupported);
            }
            ("specifichide", true) | ("shide", true) => {
                return Err(NetworkFilterError::NegatedSpecificHide);
            }
            ("specifichide", false) | ("shide", false) if value.is_empty() => {
                NetworkFilterOption::Specifichide
            }
            ("specifichide", false) | ("shide", false) => {
                return Err(NetworkFilterError::CosmeticHideValueUnsupported);
            }
            ("elemhide", true) | ("ehide", true) => {
                return Err(NetworkFilterError::NegatedSpecificHide);
            }
            ("elemhide", false) | ("ehide", false) if value.is_empty() => {
                NetworkFilterOption::Elemhide
            }
            ("elemhide", false) | ("ehide", false) => {
                return Err(NetworkFilterError::CosmeticHideValueUnsupported);
            }
            ("cname", true) => return Err(NetworkFilterError::NegatedCname),
            ("cname", false) if value.is_empty() => NetworkFilterOption::Cname,
            ("cname", false) => return Err(NetworkFilterError::CnameValueUnsupported),
            ("document", true) | ("doc", true) => return Err(NetworkFilterError::NegatedDocument),
            ("document", false) | ("doc", false) => NetworkFilterOption::Document,
            ("image", negated) => NetworkFilterOption::Image(!negated),
            ("media", negated) => NetworkFilterOption::Media(!negated),
            ("object", negated) | ("object-subrequest", negated) => {
                NetworkFilterOption::Object(!negated)
            }
            ("other", negated) => NetworkFilterOption::Other(!negated),
            ("ping", negated) | ("beacon", negated) => NetworkFilterOption::Ping(!negated),
            ("popup", negated) => NetworkFilterOption::Popup(!negated),
            ("inline-font", true) => return Err(NetworkFilterError::UnrecognisedOption),
            ("inline-font", false) if !has_value => NetworkFilterOption::InlineFont(true),
            ("inline-font", false) => return Err(NetworkFilterError::UnrecognisedOption),
            ("inline-script", true) => return Err(NetworkFilterError::UnrecognisedOption),
            ("inline-script", false) if !has_value => NetworkFilterOption::InlineScript(true),
            ("inline-script", false) => return Err(NetworkFilterError::UnrecognisedOption),
            ("script", negated) => NetworkFilterOption::Script(!negated),
            ("stylesheet", negated) | ("css", negated) => NetworkFilterOption::Stylesheet(!negated),
            ("subdocument", negated) | ("frame", negated) => {
                NetworkFilterOption::Subdocument(!negated)
            }
            ("xmlhttprequest", negated) | ("xhr", negated) => {
                NetworkFilterOption::XmlHttpRequest(!negated)
            }
            ("websocket", negated) => NetworkFilterOption::Websocket(!negated),
            ("font", negated) => NetworkFilterOption::Font(!negated),
            ("all", true) => return Err(NetworkFilterError::NegatedAll),
            ("all", false) if !has_value => NetworkFilterOption::All,
            ("all", false) => return Err(NetworkFilterError::AllValueUnsupported),
            ("method", true) => return Err(NetworkFilterError::UnrecognisedOption),
            ("method", false) => {
                if value.is_empty() {
                    return Err(NetworkFilterError::UnrecognisedOption);
                }
                let methods: Vec<(bool, HttpMethod)> = value
                    .split('|')
                    .filter_map(|method| {
                        if method.is_empty() || method == "~" {
                            return None;
                        }
                        let (enabled, name) = if let Some(negated) = method.strip_prefix('~') {
                            (false, negated)
                        } else {
                            (true, method)
                        };
                        let method = if name.eq_ignore_ascii_case("connect") {
                            Some(HttpMethod::Connect)
                        } else if name.eq_ignore_ascii_case("delete") {
                            Some(HttpMethod::Delete)
                        } else if name.eq_ignore_ascii_case("get") {
                            Some(HttpMethod::Get)
                        } else if name.eq_ignore_ascii_case("head") {
                            Some(HttpMethod::Head)
                        } else if name.eq_ignore_ascii_case("options") {
                            Some(HttpMethod::Options)
                        } else if name.eq_ignore_ascii_case("patch") {
                            Some(HttpMethod::Patch)
                        } else if name.eq_ignore_ascii_case("post") {
                            Some(HttpMethod::Post)
                        } else if name.eq_ignore_ascii_case("put") {
                            Some(HttpMethod::Put)
                        } else {
                            None
                        };
                        method.map(|method| (enabled, method))
                    })
                    .collect();
                // Ignore unknown tokens when at least one standard method resolves,
                // matching uBO's method map. Reject all-unknown and empty entries:
                // treating a syntactically present but empty method set as no
                // restriction could unexpectedly broaden a blocking rule.
                let has_empty_entry = value
                    .split('|')
                    .any(|method| method.is_empty() || method == "~");
                if methods.is_empty() || has_empty_entry {
                    return Err(NetworkFilterError::UnrecognisedOption);
                }
                NetworkFilterOption::Method(methods)
            }
            (_, _) => return Err(NetworkFilterError::UnrecognisedOption),
        });
    }
    Ok(result)
}

#[cfg(test)]
#[path = "../../tests/unit/filters/abstract_network.rs"]
mod unit_tests;
