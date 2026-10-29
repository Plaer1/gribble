/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/HashMap.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <LibWebView/Export.h>
#include <LibWebView/Identity/Profile.h>

namespace WebView {

enum class IdentityPolicyAction : u8 {
    Native,
    Exclude,
    Profile,
};

enum class IdentityProvenance : u8 {
    SiteExclusion,
    TabOverride,
    WindowOverride,
    SiteRule,
    ProfileDefault,
    NativeFallback,
    EvaluationLimit,
};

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
};

struct WEBVIEW_API IdentityPolicyConfiguration {
    Vector<IdentityProfile> profiles;
    Optional<String> default_profile_id;
    Vector<IdentityOverride> window_overrides;
    Vector<IdentityOverride> tab_overrides;
    Vector<IdentitySiteRule> site_rules;
    bool google_site_rules_override_context { false };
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
    static constexpr size_t maximum_resolution_url_bytes = 16 * 1024;
    static constexpr size_t maximum_glob_comparisons_per_resolution = 4 * 1024 * 1024;

    static ErrorOr<IdentityPolicy> create(IdentityPolicyConfiguration);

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
    bool m_google_site_rules_override_context { false };
    u64 m_revision { 0 };
};

}
