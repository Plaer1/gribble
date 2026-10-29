/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Array.h>
#include <AK/CharacterTypes.h>
#include <AK/HashTable.h>
#include <AK/QuickSort.h>
#include <LibURL/Parser.h>
#include <LibWebView/Identity/Policy.h>

namespace WebView {

static Error invalid_identity_policy()
{
    return Error::from_string_literal("Invalid identity policy configuration");
}

static bool valid_identifier(StringView id, size_t maximum_bytes)
{
    if (id.is_empty() || id.bytes().size() > maximum_bytes)
        return false;
    for (auto byte : id.bytes()) {
        if ((!is_ascii_alphanumeric(byte) && byte != '-') || (byte >= 'A' && byte <= 'Z'))
            return false;
    }
    return true;
}

static bool has_controls(StringView value)
{
    for (auto byte : value.bytes()) {
        if (byte < 0x20 || byte == 0x7f)
            return true;
    }
    return false;
}

static bool has_forbidden_host_delimiters(StringView value)
{
    for (auto byte : value.bytes()) {
        if (byte == '*' || byte == '%' || byte == '/' || byte == '?' || byte == '#' || byte == '@' || byte <= 0x20 || byte == 0x7f)
            return true;
    }
    return false;
}

static ErrorOr<IdentityPolicy::CompiledSiteRule> compile_site_rule(IdentitySiteRule rule)
{
    if (!valid_identifier(rule.id, IdentityPolicy::maximum_rule_id_bytes)
        || rule.host_pattern.is_empty() || rule.host_pattern.bytes().size() > IdentityPolicy::maximum_host_pattern_bytes
        || has_controls(rule.host_pattern) || rule.path_glob.is_empty() || rule.path_glob.bytes().size() > IdentityPolicy::maximum_path_glob_bytes
        || has_controls(rule.path_glob))
        return invalid_identity_policy();

    IdentityPolicy::CompiledSiteRule compiled;
    compiled.rule = move(rule);
    auto pattern = compiled.rule.host_pattern.bytes_as_string_view();
    if (pattern == "*"sv) {
        compiled.host_kind = 0;
        compiled.canonical_host = "*"_string;
    } else if (pattern.starts_with("*."sv)) {
        auto suffix = pattern.substring_view(2);
        if (suffix.is_empty() || suffix.contains('*') || suffix.contains('%') || suffix.length() > 253)
            return invalid_identity_policy();
        auto host = URL::Parser::parse_host(suffix);
        if (!host.has_value() || !host->is_domain() || has_forbidden_host_delimiters(host->serialize()))
            return invalid_identity_policy();
        compiled.host_kind = 2;
        compiled.canonical_host = host->serialize();
        compiled.host_specificity = compiled.canonical_host.bytes().size();
    } else {
        if (pattern.contains('*') || pattern.contains('%'))
            return invalid_identity_policy();
        auto host = URL::Parser::parse_host(pattern);
        if (!host.has_value() || host->is_empty_host() || (!host->is_domain() && !host->has<IPv4Address>() && !host->has<IPv6Address>())
            || has_forbidden_host_delimiters(host->serialize()))
            return invalid_identity_policy();
        compiled.host_kind = 3;
        compiled.canonical_host = host->serialize();
        compiled.host_specificity = compiled.canonical_host.bytes().size();
    }

    if (compiled.rule.scheme.has_value() && compiled.rule.scheme.value() != "http"sv && compiled.rule.scheme.value() != "https"sv)
        return invalid_identity_policy();
    if (compiled.rule.path_glob != "*"sv) {
        auto path = compiled.rule.path_glob.bytes_as_string_view();
        if (!path.starts_with('/') || path.contains('?') || path.contains('#'))
            return invalid_identity_policy();
        for (auto byte : path.bytes()) {
            if (byte == '*')
                continue;
            ++compiled.path_specificity;
        }
    }

    switch (compiled.rule.action) {
    case IdentityPolicyAction::Native:
    case IdentityPolicyAction::Exclude:
        if (compiled.rule.profile_id.has_value())
            return invalid_identity_policy();
        break;
    case IdentityPolicyAction::Profile:
        if (!compiled.rule.profile_id.has_value() || !valid_identifier(*compiled.rule.profile_id, IdentityPolicy::maximum_rule_id_bytes))
            return invalid_identity_policy();
        break;
    default:
        return invalid_identity_policy();
    }

    // Store canonical host spelling for deterministic export-like inspection and matching.
    if (compiled.host_kind == 2)
        compiled.rule.host_pattern = MUST(String::formatted("*.{}", compiled.canonical_host));
    else
        compiled.rule.host_pattern = compiled.canonical_host;
    return compiled;
}

enum class GlobMatchResult {
    Match,
    NoMatch,
    BudgetExceeded,
};

static GlobMatchResult glob_matches(StringView pattern, StringView value, size_t& remaining_comparisons)
{
    if (pattern == "*"sv)
        return GlobMatchResult::Match;

    auto consume_comparison = [&] {
        if (remaining_comparisons == 0)
            return false;
        --remaining_comparisons;
        return true;
    };

    size_t pattern_index = 0;
    size_t value_index = 0;
    Optional<size_t> last_star;
    size_t retry_value_index = 0;
    while (value_index < value.length()) {
        if (pattern_index < pattern.length()) {
            if (!consume_comparison())
                return GlobMatchResult::BudgetExceeded;
            if (pattern[pattern_index] == value[value_index]) {
                ++pattern_index;
                ++value_index;
                continue;
            }
        }
        if (pattern_index < pattern.length()) {
            if (!consume_comparison())
                return GlobMatchResult::BudgetExceeded;
            if (pattern[pattern_index] == '*') {
                last_star = pattern_index++;
                retry_value_index = value_index;
                continue;
            }
        }
        if (!last_star.has_value())
            return GlobMatchResult::NoMatch;
        if (!consume_comparison())
            return GlobMatchResult::BudgetExceeded;
        pattern_index = last_star.value() + 1;
        value_index = ++retry_value_index;
    }
    while (pattern_index < pattern.length()) {
        if (!consume_comparison())
            return GlobMatchResult::BudgetExceeded;
        if (pattern[pattern_index] != '*')
            break;
        ++pattern_index;
    }
    return pattern_index == pattern.length() ? GlobMatchResult::Match : GlobMatchResult::NoMatch;
}

static bool host_matches(IdentityPolicy::CompiledSiteRule const& rule, StringView host)
{
    if (rule.host_kind == 0)
        return true;
    if (rule.host_kind == 3)
        return host == rule.canonical_host;
    auto suffix = rule.canonical_host.bytes_as_string_view();
    if (host == suffix)
        return true;
    return host.length() > suffix.length() && host.ends_with(suffix) && host[host.length() - suffix.length() - 1] == '.';
}

static bool rule_is_more_specific(IdentityPolicy::CompiledSiteRule const& left, IdentityPolicy::CompiledSiteRule const& right)
{
    if (left.host_kind != right.host_kind)
        return left.host_kind > right.host_kind;
    if (left.host_specificity != right.host_specificity)
        return left.host_specificity > right.host_specificity;
    if (left.rule.scheme.has_value() != right.rule.scheme.has_value())
        return left.rule.scheme.has_value();
    if (left.rule.port.has_value() != right.rule.port.has_value())
        return left.rule.port.has_value();
    if (left.path_specificity != right.path_specificity)
        return left.path_specificity > right.path_specificity;
    return left.rule.order < right.rule.order;
}

ErrorOr<IdentityPolicy> IdentityPolicy::create(IdentityPolicyConfiguration configuration)
{
    if (configuration.profiles.size() > maximum_profiles || configuration.window_overrides.size() > maximum_overrides_per_scope
        || configuration.tab_overrides.size() > maximum_overrides_per_scope || configuration.site_rules.size() > maximum_site_rules)
        return invalid_identity_policy();

    (void)TRY(serialize_identity_profiles(configuration.profiles.span()));

    IdentityPolicy policy;
    policy.m_profiles = move(configuration.profiles);
    policy.m_default_profile_id = move(configuration.default_profile_id);
    policy.m_google_site_rules_override_context = configuration.google_site_rules_override_context;
    policy.m_revision = configuration.revision;

    TRY(policy.m_profile_indexes.try_ensure_capacity(policy.m_profiles.size()));
    for (size_t index = 0; index < policy.m_profiles.size(); ++index) {
        auto const& profile = policy.m_profiles[index];
        if (policy.m_profile_indexes.contains(profile.id))
            return invalid_identity_policy();
        TRY(policy.m_profile_indexes.try_set(profile.id, index));
    }
    if (policy.m_default_profile_id.has_value() && !policy.m_profile_indexes.contains(*policy.m_default_profile_id))
        return invalid_identity_policy();

    auto add_overrides = [&](Vector<IdentityOverride>& overrides, HashMap<i64, IdentityOverride>& output) -> ErrorOr<void> {
        TRY(output.try_ensure_capacity(overrides.size()));
        for (auto& override_entry : overrides) {
            if (override_entry.context_id <= 0 || output.contains(override_entry.context_id))
                return invalid_identity_policy();
            if (override_entry.action == IdentityPolicyAction::Profile) {
                if (!override_entry.profile_id.has_value() || !policy.m_profile_indexes.contains(*override_entry.profile_id))
                    return invalid_identity_policy();
            } else if (override_entry.action != IdentityPolicyAction::Native || override_entry.profile_id.has_value()) {
                return invalid_identity_policy();
            }
            TRY(output.try_set(override_entry.context_id, move(override_entry)));
        }
        return {};
    };
    TRY(add_overrides(configuration.window_overrides, policy.m_window_overrides));
    TRY(add_overrides(configuration.tab_overrides, policy.m_tab_overrides));

    HashTable<String> rule_ids;
    HashTable<u32> rule_orders;
    TRY(rule_ids.try_ensure_capacity(configuration.site_rules.size()));
    TRY(rule_orders.try_ensure_capacity(configuration.site_rules.size()));
    TRY(policy.m_site_rules.try_ensure_capacity(configuration.site_rules.size()));
    for (auto& rule : configuration.site_rules) {
        if (rule_ids.contains(rule.id) || rule_orders.contains(rule.order))
            return invalid_identity_policy();
        TRY(rule_ids.try_set(rule.id));
        TRY(rule_orders.try_set(rule.order));
        auto compiled = TRY(compile_site_rule(move(rule)));
        if (compiled.rule.action == IdentityPolicyAction::Profile && !policy.m_profile_indexes.contains(*compiled.rule.profile_id))
            return invalid_identity_policy();
        policy.m_site_rules.append(move(compiled));
    }
    AK::quick_sort(policy.m_site_rules, rule_is_more_specific);
    return policy;
}

Optional<IdentityProfile> IdentityPolicy::profile(StringView id) const
{
    auto index = m_profile_indexes.find(id);
    if (index == m_profile_indexes.end())
        return {};
    return m_profiles[index->value];
}

IdentityResolution IdentityPolicy::resolve_action(IdentityPolicyAction action, Optional<String> const& profile_id, IdentityProvenance provenance, Optional<String> matched_rule_id) const
{
    if (action == IdentityPolicyAction::Profile && profile_id.has_value()) {
        if (auto selected_profile = profile(*profile_id); selected_profile.has_value())
            return { selected_profile.release_value(), provenance, move(matched_rule_id), m_revision, {} };
    }

    IdentityProfile native_profile;
    native_profile.id = "native-default"_string;
    native_profile.label = "Native"_string;
    native_profile.group = "Native"_string;
    native_profile.mode = IdentityProfileMode::Native;
    return { move(native_profile), provenance, move(matched_rule_id), m_revision, {} };
}

IdentityResolution IdentityPolicy::resolve(StringView serialized_url, Optional<i64> window_id, Optional<i64> tab_id) const
{
    auto native = [&] { return resolve_action(IdentityPolicyAction::Native, {}, IdentityProvenance::NativeFallback); };
    if (serialized_url.is_empty() || serialized_url.bytes().size() > maximum_resolution_url_bytes
        || (window_id.has_value() && window_id.value() <= 0) || (tab_id.has_value() && tab_id.value() <= 0))
        return native();
    auto url = URL::Parser::basic_parse(serialized_url);
    if (!url.has_value() || (url->scheme() != "http"sv && url->scheme() != "https"sv) || !url->host().has_value() || url->host()->is_empty_host())
        return native();

    auto host = url->host()->serialize();
    auto path = url->serialize_path();
    CompiledSiteRule const* matched_site_rule = nullptr;
    CompiledSiteRule const* matched_exclusion = nullptr;
    size_t remaining_glob_comparisons = maximum_glob_comparisons_per_resolution;
    for (auto const& compiled : m_site_rules) {
        auto const& rule = compiled.rule;
        if (!rule.enabled || !host_matches(compiled, host))
            continue;
        if (rule.scheme.has_value() && *rule.scheme != url->scheme())
            continue;
        if (rule.port.has_value() && *rule.port != url->port_or_default())
            continue;
        auto glob_result = glob_matches(rule.path_glob, path, remaining_glob_comparisons);
        if (glob_result == GlobMatchResult::BudgetExceeded) {
            auto result = resolve_action(IdentityPolicyAction::Native, {}, IdentityProvenance::EvaluationLimit);
            result.diagnostic = "Identity site-rule matching comparison budget exceeded"_string;
            return result;
        }
        if (glob_result == GlobMatchResult::NoMatch)
            continue;
        if (rule.action == IdentityPolicyAction::Exclude) {
            if (!matched_exclusion)
                matched_exclusion = &compiled;
        } else if (!matched_site_rule) {
            matched_site_rule = &compiled;
        }
        if (matched_exclusion && matched_site_rule)
            break;
    }

    if (matched_exclusion)
        return resolve_action(IdentityPolicyAction::Native, {}, IdentityProvenance::SiteExclusion, matched_exclusion->rule.id);

    auto resolve_site_rule = [&]() -> IdentityResolution {
        if (!matched_site_rule)
            return native();
        return resolve_action(matched_site_rule->rule.action, matched_site_rule->rule.profile_id, IdentityProvenance::SiteRule, matched_site_rule->rule.id);
    };
    if (m_google_site_rules_override_context && matched_site_rule)
        return resolve_site_rule();

    if (tab_id.has_value()) {
        auto override_entry = m_tab_overrides.find(tab_id.value());
        if (override_entry != m_tab_overrides.end())
            return resolve_action(override_entry->value.action, override_entry->value.profile_id, IdentityProvenance::TabOverride);
    }
    if (window_id.has_value()) {
        auto override_entry = m_window_overrides.find(window_id.value());
        if (override_entry != m_window_overrides.end())
            return resolve_action(override_entry->value.action, override_entry->value.profile_id, IdentityProvenance::WindowOverride);
    }
    if (matched_site_rule)
        return resolve_site_rule();
    if (m_default_profile_id.has_value())
        return resolve_action(IdentityPolicyAction::Profile, m_default_profile_id, IdentityProvenance::ProfileDefault);
    return native();
}

}
