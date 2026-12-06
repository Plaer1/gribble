/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/StringBuilder.h>
#include <LibTest/TestCase.h>
#include <LibWebView/Identity/PolicyConfigurationCodec.h>

using namespace WebView;

static IdentityPolicyConfiguration sample_policy_configuration()
{
    IdentityPolicyConfiguration configuration;
    configuration.profiles = seed_identity_profiles();
    configuration.default_profile_id = configuration.profiles[0].id;
    configuration.revision = 87;
    configuration.google_site_rules_override_context = true;
    configuration.selector_mode = IdentitySelectorMode::Custom;
    configuration.blacklist_hosts.append("blocked.example.test"_string);
    configuration.whitelist_hosts.append("allowed.example.test"_string);
    configuration.custom_pools.append({
        .id = "desktop-group"_string,
        .host_patterns = { "one.example.test"_string, "two.example.test"_string },
        .profile_ids = { configuration.profiles[1].id, configuration.profiles[2].id },
    });
    configuration.custom_pools.append({
        .id = "wildcard"_string,
        .host_patterns = { "*"_string },
        .profile_ids = { configuration.profiles[3].id },
    });
    configuration.custom_fallback_profile_ids.append(configuration.profiles[0].id);
    configuration.protected_url_keywords.append("account.example.test/login"_string);
    configuration.window_overrides.append({ .context_id = 11, .action = IdentityPolicyAction::Profile, .profile_id = configuration.profiles[1].id });
    configuration.tab_overrides.append({ .context_id = 22, .action = IdentityPolicyAction::Native, .profile_id = {} });
    configuration.site_rules.append({
        .id = "site-rule-one"_string,
        .order = 1,
        .enabled = true,
        .host_pattern = "*.example.test"_string,
        .scheme = "https"_string,
        .port = 8443,
        .path_glob = "/account/*"_string,
        .action = IdentityPolicyAction::Exclude,
        .profile_id = {},
        .match_kind = IdentitySiteRuleMatchKind::HostAndPath,
        .selector = {},
        .ordering = IdentitySiteRuleOrdering::NativeSpecificity,
    });
    configuration.site_rules.append({
        .id = "site-rule-two"_string,
        .order = 2,
        .enabled = false,
        .host_pattern = "specific.example.test"_string,
        .scheme = {},
        .port = {},
        .path_glob = "*"_string,
        .action = IdentityPolicyAction::Profile,
        .profile_id = configuration.profiles[2].id,
        .match_kind = IdentitySiteRuleMatchKind::HostAndPath,
        .selector = {},
        .ordering = IdentitySiteRuleOrdering::NativeSpecificity,
    });
    return configuration;
}
TEST_CASE(identity_policy_configuration_codec_round_trips_all_policy_fields)
{
    auto configuration = sample_policy_configuration();
    auto encoded = MUST(IdentityPolicyConfigurationCodec::encode(configuration));
    auto decoded = MUST(IdentityPolicyConfigurationCodec::decode(encoded.bytes_as_string_view()));
    EXPECT_EQ(decoded.revision, 87u);
    EXPECT_EQ(decoded.profiles.size(), configuration.profiles.size());
    EXPECT_EQ(decoded.default_profile_id, configuration.default_profile_id);
    EXPECT(decoded.google_site_rules_override_context);
    EXPECT_EQ(decoded.selector_mode, IdentitySelectorMode::Custom);
    EXPECT_EQ(decoded.blacklist_hosts, configuration.blacklist_hosts);
    EXPECT_EQ(decoded.whitelist_hosts, configuration.whitelist_hosts);
    EXPECT_EQ(decoded.custom_pools.size(), 2u);
    EXPECT_EQ(decoded.custom_pools[0].host_patterns, configuration.custom_pools[0].host_patterns);
    EXPECT_EQ(decoded.custom_pools[0].profile_ids, configuration.custom_pools[0].profile_ids);
    EXPECT_EQ(decoded.custom_fallback_profile_ids, configuration.custom_fallback_profile_ids);
    EXPECT_EQ(decoded.protected_url_keywords, configuration.protected_url_keywords);
    EXPECT_EQ(decoded.window_overrides.size(), 1u);
    EXPECT_EQ(decoded.window_overrides[0].context_id, 11);
    EXPECT_EQ(decoded.window_overrides[0].action, IdentityPolicyAction::Profile);
    EXPECT_EQ(decoded.window_overrides[0].profile_id, configuration.window_overrides[0].profile_id);
    EXPECT_EQ(decoded.tab_overrides.size(), 1u);
    EXPECT_EQ(decoded.tab_overrides[0].action, IdentityPolicyAction::Native);
    EXPECT_EQ(decoded.site_rules.size(), 2u);
    EXPECT_EQ(decoded.site_rules[0].action, IdentityPolicyAction::Exclude);
    EXPECT_EQ(decoded.site_rules[0].host_pattern, "*.example.test"sv);
    EXPECT_EQ(decoded.site_rules[0].port, 8443);
    EXPECT(!decoded.site_rules[1].enabled);
    EXPECT_EQ(decoded.site_rules[1].profile_id, configuration.site_rules[1].profile_id);
    (void)MUST(IdentityPolicy::create(decoded));
}

TEST_CASE(identity_policy_configuration_codec_round_trips_exact_and_regex_selectors)
{
    auto configuration = sample_policy_configuration();
    auto exact = configuration.site_rules[1];
    exact.id = "exact-selector"_string;
    exact.order = 3;
    exact.host_pattern = "*"_string;
    exact.path_glob = "*"_string;
    exact.match_kind = IdentitySiteRuleMatchKind::ExactURL;
    exact.selector = "https://example.test/Case?Q=1"_string;
    exact.ordering = IdentitySiteRuleOrdering::ImportedSourceOrder;
    configuration.site_rules.append(move(exact));
    auto regex = configuration.site_rules[1];
    regex.id = "regex-selector"_string;
    regex.order = 4;
    regex.host_pattern = "*"_string;
    regex.path_glob = "*"_string;
    regex.match_kind = IdentitySiteRuleMatchKind::RegularExpression;
    regex.selector = R"(^https://example\.test/.*$)"_string;
    configuration.site_rules.append(move(regex));

    auto encoded = MUST(IdentityPolicyConfigurationCodec::encode(configuration));
    EXPECT(encoded.bytes_as_string_view().contains("\"version\":2"sv));
    auto decoded = MUST(IdentityPolicyConfigurationCodec::decode(encoded.bytes_as_string_view()));
    EXPECT_EQ(decoded.site_rules.size(), 4u);
    if (decoded.site_rules.size() == 4) {
        EXPECT_EQ(decoded.site_rules[2].match_kind, IdentitySiteRuleMatchKind::ExactURL);
        EXPECT_EQ(decoded.site_rules[2].selector.value(), "https://example.test/Case?Q=1"_string);
        EXPECT_EQ(decoded.site_rules[2].ordering, IdentitySiteRuleOrdering::ImportedSourceOrder);
        EXPECT_EQ(decoded.site_rules[3].match_kind, IdentitySiteRuleMatchKind::RegularExpression);
        EXPECT_EQ(decoded.site_rules[3].selector.value(), R"(^https://example\.test/.*$)"_string);
    }
    (void)MUST(IdentityPolicy::create(decoded));
}

TEST_CASE(identity_policy_configuration_codec_preserves_absent_default_and_native_fallback_actions)
{
    auto configuration = sample_policy_configuration();
    configuration.default_profile_id = {};
    configuration.window_overrides.clear();
    configuration.tab_overrides.clear();
    configuration.site_rules.clear();
    auto encoded = MUST(IdentityPolicyConfigurationCodec::encode(configuration));
    auto decoded = MUST(IdentityPolicyConfigurationCodec::decode(encoded.bytes_as_string_view()));
    EXPECT(!decoded.default_profile_id.has_value());
    EXPECT(decoded.window_overrides.is_empty());
    EXPECT(decoded.tab_overrides.is_empty());
    EXPECT(decoded.site_rules.is_empty());
}

TEST_CASE(identity_policy_configuration_codec_rejects_invalid_documents_atomically)
{
    auto valid = MUST(IdentityPolicyConfigurationCodec::encode(sample_policy_configuration()));
    EXPECT(!IdentityPolicyConfigurationCodec::decode(valid.bytes_as_string_view()).is_error());
    EXPECT(IdentityPolicyConfigurationCodec::decode(R"json({"version":1,"revision":1,"profiles":[],"googleSiteRulesOverrideContext":false,"windowOverrides":[],"tabOverrides":[],"siteRules":[],"future":0})json"sv).is_error());
    EXPECT(IdentityPolicyConfigurationCodec::decode(R"json({"version":1,"version":1,"revision":1,"profiles":[],"googleSiteRulesOverrideContext":false,"windowOverrides":[],"tabOverrides":[],"siteRules":[]})json"sv).is_error());
    EXPECT(IdentityPolicyConfigurationCodec::decode(R"json({"version":1,"revision":1,"profiles":[],"googleSiteRulesOverrideContext":false,"windowOverrides":[{"contextId":1,"action":"native","action":"exclude"}],"tabOverrides":[],"siteRules":[]})json"sv).is_error());

    auto dangling = sample_policy_configuration();
    dangling.default_profile_id = "missing-profile"_string;
    EXPECT(IdentityPolicyConfigurationCodec::encode(dangling).is_error());
    auto bad_action = sample_policy_configuration();
    bad_action.site_rules[0].action = static_cast<IdentityPolicyAction>(255);
    EXPECT(IdentityPolicyConfigurationCodec::encode(bad_action).is_error());

    StringBuilder oversized;
    oversized.append_repeated(' ', IdentityPolicyConfigurationCodec::maximum_document_bytes + 1);
    auto too_large = MUST(oversized.to_string());
    EXPECT(IdentityPolicyConfigurationCodec::decode(too_large.bytes_as_string_view()).is_error());
}

TEST_CASE(identity_policy_configuration_codec_keeps_legacy_structured_defaults)
{
    auto legacy = MUST(IdentityPolicyConfigurationCodec::decode(R"json({"version":1,"revision":1,"profiles":[],"googleSiteRulesOverrideContext":false,"windowOverrides":[],"tabOverrides":[],"siteRules":[]})json"sv));
    EXPECT_EQ(legacy.selector_mode, IdentitySelectorMode::Structured);
    EXPECT(legacy.site_rules.is_empty());
    EXPECT(legacy.protected_url_keywords == default_protected_url_keywords());

    auto explicit_empty = MUST(IdentityPolicyConfigurationCodec::decode(R"json({"version":1,"revision":1,"profiles":[],"googleSiteRulesOverrideContext":false,"windowOverrides":[],"tabOverrides":[],"siteRules":[],"protectedUrlKeywords":[]})json"sv));
    EXPECT(explicit_empty.protected_url_keywords.is_empty());
}

TEST_CASE(identity_policy_configuration_codec_reads_version_one_site_rules_as_host_path)
{
    auto legacy = MUST(IdentityPolicyConfigurationCodec::decode(R"json({"version":1,"revision":1,"profiles":[],"googleSiteRulesOverrideContext":false,"windowOverrides":[],"tabOverrides":[],"siteRules":[{"id":"legacy","order":0,"enabled":true,"hostPattern":"*.example.test","pathGlob":"/account/*","action":"native"}]})json"sv));
    EXPECT_EQ(legacy.site_rules.size(), 1u);
    if (!legacy.site_rules.is_empty()) {
        EXPECT_EQ(legacy.site_rules[0].match_kind, IdentitySiteRuleMatchKind::HostAndPath);
        EXPECT(!legacy.site_rules[0].selector.has_value());
    }
}
