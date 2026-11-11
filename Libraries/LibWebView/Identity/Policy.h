/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/HashMap.h>
#include <AK/Optional.h>
#include <AK/OwnPtr.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <LibRegex/ECMAScriptRegex.h>
#include <LibWebView/Export.h>
#include <LibWebView/Identity/Profile.h>

namespace WebView {

enum class IdentityPolicyAction : u8 {
    Native,
    Exclude,
    Profile,
};

enum class IdentitySiteRuleMatchKind : u8 {
    HostAndPath,
    ExactURL,
    RegularExpression,
};

enum class IdentitySiteRuleOrdering : u8 {
    NativeSpecificity,
    ImportedSourceOrder,
};

enum class IdentityProvenance : u8 {
    SiteExclusion,
    TabOverride,
    WindowOverride,
    SiteRule,
    ProfileDefault,
    NativeFallback,
    EvaluationLimit,
    ProtectedUrl,
    SelectorMode,
    ManagedPolicy,
};

enum class IdentitySelectorMode : u8 {
    Structured,
    Blacklist,
    Whitelist,
    Custom,
};

struct WEBVIEW_API IdentityCustomPool {
    String id;
    Vector<String> host_patterns;
    Vector<String> profile_ids;
};

struct WEBVIEW_API IdentityPoolChoice {
    String pool_id;
    String profile_id;
};

WEBVIEW_API Vector<String> default_protected_url_keywords();

struct WEBVIEW_API IdentityOverride {
    i64 context_id { 0 };
    IdentityPolicyAction action { IdentityPolicyAction::Native };
    Optional<String> profile_id;
};

struct WEBVIEW_API IdentitySiteRule {
    String id;
    u32 order { 0 };
    bool enabled { true };
    String host_pattern;
    Optional<String> scheme;
    Optional<u16> port;
    String path_glob { "*"_string };
    IdentityPolicyAction action { IdentityPolicyAction::Native };
    Optional<String> profile_id;
    IdentitySiteRuleMatchKind match_kind { IdentitySiteRuleMatchKind::HostAndPath };
    Optional<String> selector;
    IdentitySiteRuleOrdering ordering { IdentitySiteRuleOrdering::NativeSpecificity };
};

struct WEBVIEW_API IdentityPolicyConfiguration {
    Vector<IdentityProfile> profiles;
    Optional<String> default_profile_id;
    Vector<IdentityOverride> window_overrides;
    Vector<IdentityOverride> tab_overrides;
    Vector<IdentitySiteRule> site_rules;
    bool google_site_rules_override_context { false };
    IdentitySelectorMode selector_mode { IdentitySelectorMode::Structured };
    Vector<String> blacklist_hosts;
    Vector<String> whitelist_hosts;
    Vector<IdentityCustomPool> custom_pools;
    Vector<String> custom_fallback_profile_ids;
    Vector<String> protected_url_keywords;
    u64 revision { 0 };
};

struct WEBVIEW_API IdentityResolution {
    IdentityProfile profile;
    IdentityProvenance provenance { IdentityProvenance::NativeFallback };
    Optional<String> matched_rule_id;
    u64 revision { 0 };
    Optional<String> diagnostic;
};

class WEBVIEW_API IdentityPolicy {
public:
    static constexpr size_t maximum_profiles = 4096;
    static constexpr size_t maximum_overrides_per_scope = 10'000;
    static constexpr size_t maximum_site_rules = 10'000;
    static constexpr size_t maximum_rule_id_bytes = 128;
    static constexpr size_t maximum_host_pattern_bytes = 512;
    static constexpr size_t maximum_path_glob_bytes = 512;
    static constexpr size_t maximum_exact_url_selector_bytes = 16 * 1024;
    static constexpr size_t maximum_regex_selector_bytes = 512;
    static constexpr size_t maximum_regex_site_rules = 16;
    static constexpr size_t maximum_resolution_url_bytes = 16 * 1024;
    static constexpr size_t maximum_glob_comparisons_per_resolution = 4 * 1024 * 1024;
    static constexpr size_t maximum_selector_hosts = 1024;
    static constexpr size_t maximum_custom_pools = 256;
    static constexpr size_t maximum_pool_profiles = 256;
    static constexpr size_t maximum_protected_keywords = 256;

    static ErrorOr<IdentityPolicy> create(IdentityPolicyConfiguration, Vector<IdentityPoolChoice> pool_choices = {});

    IdentityPolicy(IdentityPolicy&&) = default;
    IdentityPolicy& operator=(IdentityPolicy&&) = default;

    // The returned profile is an owned snapshot and remains valid independently of this policy.
    IdentityResolution resolve(StringView url, Optional<i64> window_id = {}, Optional<i64> tab_id = {}) const;

    // Compiled with canonical host keys and precomputed comparison metadata during create().
    struct CompiledSiteRule {
        IdentitySiteRule rule;
        String canonical_host;
        u8 host_kind { 0 };
        size_t host_specificity { 0 };
        size_t path_specificity { 0 };
        OwnPtr<regex::ECMAScriptRegex> regex;
    };

    struct CompiledCustomPool {
        IdentityCustomPool pool;
        Vector<CompiledSiteRule> host_patterns;
        Optional<String> selected_profile_id;
    };

private:
    IdentityPolicy() = default;

    Optional<IdentityProfile> profile(StringView id) const;
    IdentityResolution resolve_action(IdentityPolicyAction, Optional<String> const&, IdentityProvenance, Optional<String> matched_rule_id = {}) const;

    Vector<IdentityProfile> m_profiles;
    HashMap<String, size_t> m_profile_indexes;
    Optional<String> m_default_profile_id;
    HashMap<i64, IdentityOverride> m_window_overrides;
    HashMap<i64, IdentityOverride> m_tab_overrides;
    Vector<CompiledSiteRule> m_site_rules;
    bool m_has_exact_url_rules { false };
    bool m_has_regex_rules { false };
    bool m_google_site_rules_override_context { false };
    IdentitySelectorMode m_selector_mode { IdentitySelectorMode::Structured };
    Vector<CompiledSiteRule> m_blacklist_hosts;
    Vector<CompiledSiteRule> m_whitelist_hosts;
    Vector<CompiledCustomPool> m_custom_pools;
    Vector<String> m_custom_fallback_profile_ids;
    Optional<String> m_selected_fallback_profile_id;
    Vector<String> m_protected_url_keywords;
    u64 m_revision { 0 };
};

}
