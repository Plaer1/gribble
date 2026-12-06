//! Host registrable-domain resolution using a pinned Public Suffix List.
//!
//! `public_suffix_list.dat` is the MPL-2.0 Mozilla PSL snapshot
//! 2026-10-22_08-36-41_UTC (upstream commit
//! 8437e5262f13305f94087abe699b4fe2be1d1de8). Keep this table shared by URL
//! third-party checks, source-entity matching, and standard cosmetic entity
//! matching through `url_parser::get_host_domain`.
//!
//! The table is parsed once into exact, wildcard, and exception sets. No build
//! or runtime network access is used. Updating the snapshot requires replacing
//! the tracked data file and its provenance together.

use std::collections::HashSet;
use std::net::IpAddr;
use std::sync::OnceLock;

const PINNED_PSL: &str = include_str!("public_suffix_list.dat");
const MAX_HOST_BYTES: usize = 253;
const MAX_LABEL_BYTES: usize = 63;

#[derive(Default)]
struct Rules {
    exact: HashSet<String>,
    wildcard: HashSet<String>,
    exception: HashSet<String>,
}

fn rules() -> &'static Rules {
    static RULES: OnceLock<Rules> = OnceLock::new();
    RULES.get_or_init(|| {
        let mut rules = Rules::default();
        for line in PINNED_PSL.lines() {
            let line = line.trim();
            if line.is_empty() || line.starts_with("//") {
                continue;
            }

            let (set, rule) = if let Some(rule) = line.strip_prefix('!') {
                (&mut rules.exception, rule)
            } else if let Some(rule) = line.strip_prefix("*.") {
                (&mut rules.wildcard, rule)
            } else {
                (&mut rules.exact, line)
            };
            if rule == "*" {
                continue;
            }

            // PSL Unicode rules are stored as U-labels. Convert them with the
            // same IDNA implementation already used by this crate's URL and
            // filter parsers; invalid data is ignored fail-closed.
            if let Ok(rule) = idna::domain_to_ascii(rule) {
                set.insert(rule.to_ascii_lowercase());
            }
        }
        rules
    })
}

fn is_ip_literal(host: &str) -> bool {
    let unbracketed = host
        .strip_prefix('[')
        .and_then(|host| host.strip_suffix(']'))
        .unwrap_or(host);
    unbracketed.parse::<IpAddr>().is_ok()
}

/// Returns byte offsets of the registrable domain in `host`.
///
/// For IP literals and single-label/unknown names, the whole host is returned.
/// Invalid host text also remains whole rather than broadening a rule to a
/// parent domain.
pub(crate) fn registrable_domain_range(host: &str) -> (usize, usize) {
    if host.is_empty() || is_ip_literal(host) {
        return (0, host.len());
    }

    let without_root_dot = host.strip_suffix('.').unwrap_or(host);
    if without_root_dot.is_empty() || without_root_dot.len() > MAX_HOST_BYTES {
        return (0, host.len());
    }

    let mut labels = Vec::new();
    let mut offset = 0;
    for label in without_root_dot.split('.') {
        if label.is_empty() || label.len() > MAX_LABEL_BYTES {
            return (0, host.len());
        }
        let Ok(ascii) = idna::domain_to_ascii(label) else {
            return (0, host.len());
        };
        labels.push((ascii.to_ascii_lowercase(), offset));
        offset += label.len() + 1;
    }

    let count = labels.len();
    if count <= 1 {
        return (0, host.len());
    }

    let labels_joined = |start: usize| -> String {
        labels[start..]
            .iter()
            .map(|(label, _)| label.as_str())
            .collect::<Vec<_>>()
            .join(".")
    };

    let rules = rules();
    let mut exception_len = 0;
    let mut suffix_len = 1; // PSL prevailing rule `*`.
    for start in 0..count {
        let candidate = labels_joined(start);
        let candidate_len = count - start;
        if rules.exception.contains(&candidate) {
            exception_len = exception_len.max(candidate_len);
        }
        if rules.exact.contains(&candidate) {
            suffix_len = suffix_len.max(candidate_len);
        }
        if start > 0 && rules.wildcard.contains(&labels_joined(start)) {
            // A wildcard consumes one additional label to the left.
            suffix_len = suffix_len.max(candidate_len + 1);
        }
    }

    if exception_len > 0 {
        suffix_len = exception_len - 1;
    }
    let registrable_start = count.saturating_sub(suffix_len.saturating_add(1));
    (labels[registrable_start].1, host.len())
}

#[cfg(test)]
mod tests {
    use super::registrable_domain_range;

    fn domain(host: &str) -> &str {
        let (start, end) = registrable_domain_range(host);
        &host[start..end]
    }

    #[test]
    fn pinned_rules_and_precedence() {
        assert_eq!(domain("x.torlock2.book.online"), "torlock2.book.online");
        assert_eq!(domain("x.tenant.aivencloud.com"), "tenant.aivencloud.com");
        assert_eq!(domain("x.api.stdlib.com"), "stdlib.com");
        assert_eq!(domain("a.shop.co.uk"), "shop.co.uk");
        assert_eq!(domain("a.blogspot.com"), "a.blogspot.com");
        assert_eq!(domain("x.www.ck"), "www.ck");
        assert_eq!(domain("www.xn--bcher-kva.de"), "xn--bcher-kva.de");
        assert_eq!(domain("www.食狮.公司.cn"), "食狮.公司.cn");
        assert_eq!(domain("foo.bar."), "foo.bar.");
    }

    #[test]
    fn ip_unknown_and_invalid_hosts_are_not_parented() {
        assert_eq!(domain("127.0.0.1"), "127.0.0.1");
        assert_eq!(domain("[2001:db8::1]"), "[2001:db8::1]");
        assert_eq!(domain("localhost"), "localhost");
        assert_eq!(domain("bad..example"), "bad..example");
        assert_eq!(registrable_domain_range(&"a".repeat(254)), (0, 254));
    }
}
