/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/StringBuilder.h>
#include <LibTest/TestCase.h>
#include <LibWebView/Identity/DocumentIdentityResolver.h>

using namespace WebView;
using namespace WebView::Identity;

static IdentityProfile profile(StringView id, IdentityProfileMode mode, Optional<String> user_agent = {})
{
    return {
        .id = MUST(String::from_utf8(id.bytes())),
        .label = MUST(String::from_utf8(id.bytes())),
        .group = "test"_string,
        .badge = {},
        .mode = mode,
        .user_agent = move(user_agent),
        .navigator = {},
        .client_hints = {},
        .compatibility_mode = {},
    };
}

static IdentityPolicyConfiguration base_configuration()
{
    IdentityPolicyConfiguration configuration;
    configuration.profiles.append(profile("default"sv, IdentityProfileMode::Replace, "DefaultUA"_string));
    configuration.profiles.append(profile("window"sv, IdentityProfileMode::Replace, "WindowUA"_string));
    configuration.profiles.append(profile("tab"sv, IdentityProfileMode::Replace, "TabUA"_string));
    configuration.profiles.append(profile("site"sv, IdentityProfileMode::Replace, "SiteUA"_string));
    configuration.default_profile_id = "default"_string;
    configuration.revision = 13;
    return configuration;
}

static DocumentIdentityResolverInput input(StringView url = "https://identity.test/page"sv)
{
    return {
        .url = url,
        .window_id = {},
        .tab_id = {},
        .native_user_agent = "NativeUA/1"_string,
        .native_navigator = {
            .app_version = "NativeApp"_string,
            .platform = "NativePlatform"_string,
            .vendor = "NativeVendor"_string,
            .product = "NativeProduct"_string,
            .oscpu = "NativeOS"_string,
        },
        .site_compatibility_mode = {},
    };
}

static IdentityPolicy create_policy(IdentityPolicyConfiguration configuration)
{
    return MUST(IdentityPolicy::create(move(configuration)));
}

TEST_CASE(document_identity_resolver_preserves_policy_precedence_and_context_isolation)
{
    auto configuration = base_configuration();
    configuration.window_overrides.append({ .context_id = 5, .action = IdentityPolicyAction::Profile, .profile_id = "window"_string });
    configuration.tab_overrides.append({ .context_id = 10, .action = IdentityPolicyAction::Profile, .profile_id = "tab"_string });
    configuration.site_rules.append({
        .id = "site-rule"_string,
        .order = 1,
        .enabled = true,
        .host_pattern = "identity.test"_string,
        .scheme = {},
        .port = {},
        .path_glob = "*"_string,
        .action = IdentityPolicyAction::Profile,
        .profile_id = "site"_string,
    });
    auto policy = create_policy(move(configuration));

    auto tab_input = input();
    tab_input.window_id = 5;
    tab_input.tab_id = 10;
    auto tab = MUST(DocumentIdentityResolver::resolve(policy, tab_input));
    EXPECT_EQ(tab.snapshot.user_agent, "TabUA"sv);
    EXPECT_EQ(tab.provenance, IdentityProvenance::TabOverride);
    EXPECT_EQ(tab.snapshot.policy_revision, 13u);

    auto window_input = input();
    window_input.window_id = 5;
    window_input.tab_id = 11;
    auto window = MUST(DocumentIdentityResolver::resolve(policy, window_input));
    EXPECT_EQ(window.snapshot.user_agent, "WindowUA"sv);
    EXPECT_EQ(window.provenance, IdentityProvenance::WindowOverride);

    auto other_context_input = input();
    other_context_input.window_id = 6;
    other_context_input.tab_id = 12;
    auto other_context = MUST(DocumentIdentityResolver::resolve(policy, other_context_input));
    EXPECT_EQ(other_context.snapshot.user_agent, "SiteUA"sv);
    EXPECT_EQ(other_context.provenance, IdentityProvenance::SiteRule);
    EXPECT_EQ(other_context.matched_rule_id, "site-rule"sv);
}

TEST_CASE(document_identity_resolver_maps_native_exclusion_and_fallback_without_global_values)
{
    auto configuration = base_configuration();
    configuration.tab_overrides.append({ .context_id = 10, .action = IdentityPolicyAction::Native, .profile_id = {} });
    configuration.site_rules.append({
        .id = "exclude"_string,
        .order = 1,
        .enabled = true,
        .host_pattern = "excluded.test"_string,
        .scheme = {},
        .port = {},
        .path_glob = "*"_string,
        .action = IdentityPolicyAction::Exclude,
        .profile_id = {},
    });
    auto policy = create_policy(move(configuration));

    auto native_input = input();
    native_input.tab_id = 10;
    auto native = MUST(DocumentIdentityResolver::resolve(policy, native_input));
    EXPECT_EQ(native.snapshot.mode, Web::Identity::DocumentIdentityMode::Native);
    EXPECT(!native.snapshot.user_agent.has_value());
    EXPECT_EQ(native.provenance, IdentityProvenance::TabOverride);

    auto excluded = MUST(DocumentIdentityResolver::resolve(policy, input("https://excluded.test/"sv)));
    EXPECT_EQ(excluded.snapshot.mode, Web::Identity::DocumentIdentityMode::Native);
    EXPECT_EQ(excluded.provenance, IdentityProvenance::SiteExclusion);

    auto fallback = MUST(DocumentIdentityResolver::resolve(policy, input("file:///tmp/page.html"sv)));
    EXPECT_EQ(fallback.snapshot.mode, Web::Identity::DocumentIdentityMode::Native);
    EXPECT_EQ(fallback.provenance, IdentityProvenance::NativeFallback);
}

TEST_CASE(document_identity_resolver_handles_replace_append_and_empty_modes)
{
    auto configuration = base_configuration();
    configuration.profiles[0].user_agent = "${platform} / ${userAgent}"_string;
    configuration.profiles[0].navigator = IdentityNavigatorProperties {
        .app_version = ""_string,
        .platform = {},
        .vendor = {},
        .product = {},
        .oscpu = {},
    };
    configuration.profiles.append(profile("append"sv, IdentityProfileMode::Append, " AddOn"_string));
    configuration.profiles.append(profile("empty"sv, IdentityProfileMode::Empty));
    configuration.tab_overrides.append({ .context_id = 10, .action = IdentityPolicyAction::Profile, .profile_id = "append"_string });
    configuration.tab_overrides.append({ .context_id = 11, .action = IdentityPolicyAction::Profile, .profile_id = "empty"_string });
    auto policy = create_policy(move(configuration));

    auto replace = MUST(DocumentIdentityResolver::resolve(policy, input()));
    EXPECT_EQ(replace.snapshot.user_agent, "NativePlatform / NativeUA/1"sv);
    EXPECT_EQ(replace.snapshot.navigator_overrides.size(), 1u);
    EXPECT(replace.snapshot.navigator_overrides[0].value.is_empty());

    auto append_input = input();
    append_input.tab_id = 10;
    auto append = MUST(DocumentIdentityResolver::resolve(policy, append_input));
    EXPECT_EQ(append.snapshot.user_agent, "NativeUA/1 AddOn"sv);

    auto empty_input = input();
    empty_input.tab_id = 11;
    auto empty = MUST(DocumentIdentityResolver::resolve(policy, empty_input));
    EXPECT_EQ(empty.snapshot.mode, Web::Identity::DocumentIdentityMode::Resolved);
    EXPECT(empty.snapshot.user_agent.has_value());
    EXPECT(empty.snapshot.user_agent->is_empty());
    EXPECT_EQ(empty.snapshot.navigator_overrides.size(), 5u);
    for (auto const& override : empty.snapshot.navigator_overrides) {
        EXPECT_EQ(override.action, Web::Identity::NavigatorScalarAction::Set);
        EXPECT(override.value.is_empty());
    }
}

TEST_CASE(document_identity_resolver_rejects_unrepresentable_or_oversized_profile_data)
{
    auto client_hints = base_configuration();
    IdentityClientHints hints;
    hints.mobile = false;
    client_hints.profiles[0].client_hints = move(hints);
    auto client_hints_policy = create_policy(move(client_hints));
    EXPECT(DocumentIdentityResolver::resolve(client_hints_policy, input()).is_error());

    auto compatibility = base_configuration();
    compatibility.profiles[0].compatibility_mode = Web::NavigatorCompatibilityMode::Chrome;
    auto compatibility_policy = create_policy(move(compatibility));
    EXPECT(DocumentIdentityResolver::resolve(compatibility_policy, input()).is_error());

    auto bad_template = base_configuration();
    bad_template.profiles[0].user_agent = "${navigator.platform}"_string;
    auto bad_template_policy = create_policy(move(bad_template));
    EXPECT(DocumentIdentityResolver::resolve(bad_template_policy, input()).is_error());

    auto append_overflow = base_configuration();
    StringBuilder suffix_builder;
    suffix_builder.append_repeated('x', 32);
    append_overflow.profiles.append(profile("long-suffix"sv, IdentityProfileMode::Append, MUST(suffix_builder.to_string())));
    append_overflow.tab_overrides.append({ .context_id = 10, .action = IdentityPolicyAction::Profile, .profile_id = "long-suffix"_string });
    auto append_overflow_policy = create_policy(move(append_overflow));
    auto long_native_input = input();
    StringBuilder native_builder;
    native_builder.append_repeated('n', Web::Identity::DocumentIdentityCodec::maximum_user_agent_bytes - 16);
    long_native_input.native_user_agent = MUST(native_builder.to_string());
    long_native_input.tab_id = 10;
    EXPECT(DocumentIdentityResolver::resolve(append_overflow_policy, long_native_input).is_error());
}

TEST_CASE(document_identity_resolver_preserves_policy_evaluation_diagnostic)
{
    auto configuration = base_configuration();
    StringBuilder pattern_builder;
    pattern_builder.append('/');
    pattern_builder.append_repeated('a', 64);
    pattern_builder.append('*');
    pattern_builder.append_repeated('a', 64);
    pattern_builder.append('b');
    auto pattern = MUST(pattern_builder.to_string());
    for (u32 index = 0; index < 12; ++index) {
        auto id = MUST(String::formatted("budget-{}", index));
        configuration.site_rules.append({
            .id = move(id),
            .order = index,
            .enabled = true,
            .host_pattern = "budget.test"_string,
            .scheme = {},
            .port = {},
            .path_glob = pattern,
            .action = IdentityPolicyAction::Profile,
            .profile_id = "site"_string,
        });
    }
    auto policy = create_policy(move(configuration));
    StringBuilder url_builder;
    url_builder.append("https://budget.test/"sv);
    url_builder.append_repeated('a', 8000);
    url_builder.append('c');
    auto long_url = MUST(url_builder.to_string());
    auto resolution = MUST(DocumentIdentityResolver::resolve(policy, input(long_url.bytes_as_string_view())));
    EXPECT_EQ(resolution.provenance, IdentityProvenance::EvaluationLimit);
    EXPECT_EQ(resolution.snapshot.mode, Web::Identity::DocumentIdentityMode::Fallback);
    EXPECT(resolution.diagnostic.has_value());
}

TEST_CASE(document_identity_resolver_carries_site_compatibility_as_unresolved_input)
{
    auto policy = create_policy(base_configuration());
    auto request = input();
    request.site_compatibility_mode = Web::NavigatorCompatibilityMode::Gecko;
    auto resolved = MUST(DocumentIdentityResolver::resolve(policy, request));
    EXPECT(resolved.unresolved_site_compatibility_mode.has_value());
    EXPECT_EQ(*resolved.unresolved_site_compatibility_mode, Web::NavigatorCompatibilityMode::Gecko);
    EXPECT(resolved.diagnostic.has_value());
}
