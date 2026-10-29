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
