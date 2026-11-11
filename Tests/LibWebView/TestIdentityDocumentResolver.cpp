/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/StringBuilder.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebCommon/Loader/DocumentIdentity.h>
#include <LibWebView/Identity/DocumentIdentityResolver.h>
#include <LibWebView/Identity/Service.h>
#include <LibWebView/Identity/PolicyStore.h>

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
            .product_sub = {},
            .build_id = {},
            .user_agent = {},
            .deleted_properties = {},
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
        .match_kind = IdentitySiteRuleMatchKind::HostAndPath,
        .selector = {},
        .ordering = IdentitySiteRuleOrdering::NativeSpecificity,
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

TEST_CASE(identity_service_drops_tab_override_when_view_is_closed)
{
    auto configuration = base_configuration();
    auto store = MUST(IdentityPolicyStore::create_private_memory(move(configuration)));
    auto service = MUST(IdentityService::create_with_store(move(store)));
    auto url = URL::Parser::basic_parse("https://identity.test/page"sv).value();

    auto set_override = service->set_tab_override(402, IdentityOverride {
        .context_id = 0,
        .action = IdentityPolicyAction::Profile,
        .profile_id = "tab"_string,
    });
    EXPECT(!set_override.is_error());
    EXPECT(service->tab_override(402).has_value());
    auto resolved_with_override = service->resolve(402, url);
    EXPECT(!resolved_with_override.is_error());
    EXPECT_EQ(resolved_with_override.value().snapshot.user_agent, Optional<String> { "TabUA"_string });

    service->forget_tab(402);
    EXPECT(!service->tab_override(402).has_value());
    auto resolved_after_close = service->resolve(402, url);
    EXPECT(!resolved_after_close.is_error());
    EXPECT_EQ(resolved_after_close.value().snapshot.user_agent, Optional<String> { "DefaultUA"_string });
}

TEST_CASE(identity_service_rejects_invalid_tab_override_without_discarding_current_override)
{
    auto store = MUST(IdentityPolicyStore::create_private_memory(base_configuration()));
    auto service = MUST(IdentityService::create_with_store(move(store)));
    constexpr u64 view_id = 509;

    MUST(service->set_tab_override(view_id, IdentityOverride {
        .context_id = 0,
        .action = IdentityPolicyAction::Profile,
        .profile_id = "tab"_string,
    }));
    auto revision = service->revision();

    Vector<IdentityOverride> invalid_overrides;
    invalid_overrides.append({ .context_id = 0, .action = IdentityPolicyAction::Profile, .profile_id = "missing"_string });
    invalid_overrides.append({ .context_id = 0, .action = IdentityPolicyAction::Profile, .profile_id = {} });
    invalid_overrides.append({ .context_id = 0, .action = IdentityPolicyAction::Native, .profile_id = "tab"_string });
    invalid_overrides.append({ .context_id = 0, .action = IdentityPolicyAction::Exclude, .profile_id = {} });

    for (auto& invalid_override : invalid_overrides) {
        auto result = service->set_tab_override(view_id, invalid_override);
        EXPECT(result.is_error());
        EXPECT_EQ(service->revision(), revision);
        auto current = service->tab_override(view_id);
        EXPECT(current.has_value());
        EXPECT_EQ(current->action, IdentityPolicyAction::Profile);
        EXPECT_EQ(current->profile_id, Optional<String> { "tab"_string });
    }
}

TEST_CASE(identity_service_rejects_invalid_window_override_during_atomic_policy_replace)
{
    auto store = MUST(IdentityPolicyStore::create_private_memory(base_configuration()));
    auto service = MUST(IdentityService::create_with_store(move(store)));
    auto revision = service->revision();
    auto candidate = service->configuration();
    candidate.window_overrides.append({
        .context_id = 17,
        .action = IdentityPolicyAction::Profile,
        .profile_id = "missing"_string,
    });

    auto result = service->replace_configuration(move(candidate), revision);
    EXPECT(result.is_error());
    EXPECT_EQ(service->revision(), revision);
    EXPECT(service->configuration().window_overrides.is_empty());
}

TEST_CASE(identity_service_rejects_stale_whole_policy_save)
{
    auto store = MUST(IdentityPolicyStore::create_private_memory(base_configuration()));
    auto service = MUST(IdentityService::create_with_store(move(store)));
    auto expected_revision = service->revision();

    auto first_editor = service->configuration();
    auto stale_editor = service->configuration();
    first_editor.default_profile_id = "tab"_string;
    stale_editor.default_profile_id = "window"_string;

    auto first_save = service->replace_configuration(move(first_editor), expected_revision);
    EXPECT(!first_save.is_error());
    auto accepted_revision = service->revision();
    EXPECT(accepted_revision > expected_revision);

    auto stale_save = service->replace_configuration(move(stale_editor), expected_revision);
    EXPECT(stale_save.is_error());
    EXPECT_EQ(service->revision(), accepted_revision);
    EXPECT_EQ(service->configuration().default_profile_id, Optional<String> { "tab"_string });
}

TEST_CASE(identity_service_private_copy_isolated_from_normal_policy_and_tab_overrides)
{
    auto normal_store = MUST(IdentityPolicyStore::create_private_memory(base_configuration()));
    auto normal_service = MUST(IdentityService::create_with_store(move(normal_store)));
    auto normal_default = normal_service->configuration().default_profile_id;
    MUST(normal_service->set_tab_override(77, IdentityOverride {
        .context_id = 0,
        .action = IdentityPolicyAction::Profile,
        .profile_id = "tab"_string,
    }));

    auto private_service = MUST(IdentityService::create_private_copy(*normal_service));
    EXPECT_EQ(private_service->configuration().default_profile_id, normal_default);
    EXPECT(private_service->configuration().tab_overrides.is_empty());
    EXPECT(!private_service->tab_override(77).has_value());

    auto url = URL::Parser::basic_parse("https://identity.test/page"sv).value();
    EXPECT_EQ(normal_service->resolve(77, url).value().snapshot.user_agent, Optional<String> { "TabUA"_string });
    EXPECT_EQ(private_service->resolve(77, url).value().snapshot.user_agent, Optional<String> { "DefaultUA"_string });
    MUST(private_service->set_tab_override(77, IdentityOverride {
        .context_id = 0,
        .action = IdentityPolicyAction::Native,
        .profile_id = {},
    }));
    EXPECT_EQ(normal_service->resolve(77, url).value().snapshot.user_agent, Optional<String> { "TabUA"_string });
    EXPECT_EQ(private_service->resolve(77, url).value().snapshot.mode, Web::Identity::DocumentIdentityMode::Native);

    auto normal_revision = normal_service->revision();
    auto private_revision = private_service->revision();
    auto private_configuration = private_service->configuration();
    private_configuration.default_profile_id = "window"_string;
    MUST(private_service->replace_configuration(move(private_configuration), private_revision));
    EXPECT(private_service->revision() > private_revision);
    EXPECT_EQ(normal_service->revision(), normal_revision);
    EXPECT_EQ(normal_service->configuration().default_profile_id, normal_default);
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
        .match_kind = IdentitySiteRuleMatchKind::HostAndPath,
        .selector = {},
        .ordering = IdentitySiteRuleOrdering::NativeSpecificity,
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

TEST_CASE(identity_service_encodes_about_blank_as_native_with_current_revision)
{
    auto store = MUST(IdentityPolicyStore::create_private_memory(base_configuration()));
    auto service = MUST(IdentityService::create_with_store(move(store)));
    auto url = URL::Parser::basic_parse("about:blank"sv).release_value();

    auto resolution = MUST(service->resolve({}, url));
    EXPECT_EQ(resolution.provenance, IdentityProvenance::NativeFallback);
    EXPECT_EQ(resolution.snapshot.mode, Web::Identity::DocumentIdentityMode::Native);
    EXPECT(!resolution.snapshot.user_agent.has_value());

    auto encoded = MUST(service->encoded_document_identity_for_view({}, url));
    auto decoded = MUST(Web::Identity::DocumentIdentityCodec::decode(encoded.bytes_as_string_view()));
    EXPECT_EQ(decoded.mode, Web::Identity::DocumentIdentityMode::Native);
    EXPECT_EQ(decoded.policy_revision, service->revision());
    EXPECT(!decoded.user_agent.has_value());
}

TEST_CASE(document_identity_custom_property_payload_enforces_name_depth_count_and_size_limits)
{
    Vector<Web::Identity::NavigatorCustomPropertyOverride> properties;
    properties.append({ "platform"_string, Web::Identity::NavigatorCustomPropertyAction::Empty, {} });
    EXPECT(Web::Identity::DocumentIdentityCodec::validate_custom_navigator_properties(properties.span()).is_error());

    properties.clear();
    for (size_t index = 0; index <= Web::Identity::DocumentIdentityCodec::maximum_custom_navigator_properties; ++index)
        properties.append({ MUST(String::formatted("property-{}", index)), Web::Identity::NavigatorCustomPropertyAction::Empty, {} });
    EXPECT(Web::Identity::DocumentIdentityCodec::validate_custom_navigator_properties(properties.span()).is_error());

    properties.clear();
    StringBuilder deep_json;
    deep_json.append_repeated('[', Web::Identity::DocumentIdentityCodec::maximum_custom_navigator_json_depth + 1);
    deep_json.append('0');
    deep_json.append_repeated(']', Web::Identity::DocumentIdentityCodec::maximum_custom_navigator_json_depth + 1);
    properties.append({ "deep"_string, Web::Identity::NavigatorCustomPropertyAction::Set, MUST(JsonValue::from_string(deep_json.string_view())) });
    EXPECT(Web::Identity::DocumentIdentityCodec::validate_custom_navigator_properties(properties.span()).is_error());

    StringBuilder oversized_json;
    oversized_json.append('"');
    oversized_json.append_repeated('x', Web::Identity::DocumentIdentityCodec::maximum_custom_navigator_properties_bytes);
    oversized_json.append('"');
    properties[0].property = "oversized"_string;
    properties[0].value = MUST(JsonValue::from_string(oversized_json.string_view()));
    EXPECT(Web::Identity::DocumentIdentityCodec::validate_custom_navigator_properties(properties.span()).is_error());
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
        .product_sub = {},
        .build_id = {},
        .user_agent = {},
        .deleted_properties = {},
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

TEST_CASE(document_identity_resolver_carries_custom_properties_through_identity_codec)
{
    auto configuration = base_configuration();
    configuration.profiles[0].navigator = IdentityNavigatorProperties {
        .app_version = {},
        .platform = {},
        .vendor = {},
        .product = {},
        .oscpu = {},
        .product_sub = {},
        .build_id = {},
        .user_agent = {},
        .deleted_properties = {},
        .custom_properties = {
            { "deviceMemory"_string, Web::Identity::NavigatorCustomPropertyAction::Set, JsonValue::from_string("8"sv).release_value() },
            { "emptyValue"_string, Web::Identity::NavigatorCustomPropertyAction::Empty, {} },
            { "removed"_string, Web::Identity::NavigatorCustomPropertyAction::Delete, {} },
        },
    };
    auto policy = create_policy(move(configuration));
    auto result = MUST(DocumentIdentityResolver::resolve(policy, input()));
    EXPECT_EQ(result.snapshot.navigator_custom_properties.size(), 3u);
    if (result.snapshot.navigator_custom_properties.size() != 3)
        return;
    EXPECT_EQ(result.snapshot.navigator_custom_properties[0].property, "deviceMemory"sv);
    EXPECT_EQ(result.snapshot.navigator_custom_properties[1].action, Web::Identity::NavigatorCustomPropertyAction::Empty);
    EXPECT_EQ(result.snapshot.navigator_custom_properties[2].action, Web::Identity::NavigatorCustomPropertyAction::Delete);
    auto encoded = MUST(Web::Identity::DocumentIdentityCodec::encode(result.snapshot));
    auto decoded = MUST(Web::Identity::DocumentIdentityCodec::decode(encoded));
    EXPECT_EQ(decoded.navigator_custom_properties.size(), 3u);
    if (decoded.navigator_custom_properties.size() != 3)
        return;
    EXPECT_EQ(decoded.navigator_custom_properties[0].value.get_integer<i32>().value(), 8);
    EXPECT_EQ(decoded.navigator_custom_properties[1].action, Web::Identity::NavigatorCustomPropertyAction::Empty);
}
TEST_CASE(document_identity_resolver_rejects_unrepresentable_or_oversized_profile_data)
{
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

TEST_CASE(document_identity_resolver_supports_explicit_space_separated_append)
{
    auto configuration = base_configuration();
    auto append = profile("spaced"sv, IdentityProfileMode::Append, "Suffix/1"_string);
    append.append_with_space = true;
    IdentityNavigatorProperties navigator;
    navigator.user_agent = "JavaScript-only UA"_string;
    append.navigator = move(navigator);
    configuration.profiles.append(move(append));
    configuration.tab_overrides.append({ .context_id = 10, .action = IdentityPolicyAction::Profile, .profile_id = "spaced"_string });
    auto policy = create_policy(move(configuration));

    auto tab_input = input();
    tab_input.tab_id = 10;
    auto result = MUST(DocumentIdentityResolver::resolve(policy, tab_input));
    EXPECT_EQ(result.snapshot.user_agent, "NativeUA/1 Suffix/1"sv);
    EXPECT_EQ(result.snapshot.navigator_overrides.size(), 1u);
    EXPECT_EQ(result.snapshot.navigator_overrides[0].value, "JavaScript-only UA"sv);

    auto no_native_input = input();
    no_native_input.native_user_agent = ""_string;
    no_native_input.tab_id = 10;
    auto no_native = MUST(DocumentIdentityResolver::resolve(policy, no_native_input));
    EXPECT_EQ(no_native.snapshot.user_agent, "Suffix/1"sv);

    auto empty_suffix_configuration = base_configuration();
    auto empty_suffix = profile("empty-suffix"sv, IdentityProfileMode::Append, ""_string);
    empty_suffix.append_with_space = true;
    empty_suffix_configuration.profiles.append(move(empty_suffix));
    empty_suffix_configuration.tab_overrides.append({ .context_id = 10, .action = IdentityPolicyAction::Profile, .profile_id = "empty-suffix"_string });
    auto empty_suffix_policy = create_policy(move(empty_suffix_configuration));
    auto empty_suffix_input = input();
    empty_suffix_input.tab_id = 10;
    auto no_extra_space = MUST(DocumentIdentityResolver::resolve(empty_suffix_policy, empty_suffix_input));
    EXPECT_EQ(no_extra_space.snapshot.user_agent, "NativeUA/1"sv);

    auto edge_space_configuration = base_configuration();
    auto edge_space = profile("edge-space"sv, IdentityProfileMode::Append, " Suffix/1"_string);
    edge_space.append_with_space = true;
    edge_space_configuration.profiles.append(move(edge_space));
    edge_space_configuration.tab_overrides.append({ .context_id = 10, .action = IdentityPolicyAction::Profile, .profile_id = "edge-space"_string });
    auto edge_space_policy = create_policy(move(edge_space_configuration));
    auto edge_space_input = input();
    edge_space_input.native_user_agent = "NativeUA/1 "_string;
    edge_space_input.tab_id = 10;
    auto preserved_edges = MUST(DocumentIdentityResolver::resolve(edge_space_policy, edge_space_input));
    EXPECT_EQ(preserved_edges.snapshot.user_agent, "NativeUA/1   Suffix/1"sv);

    auto boundary_configuration = base_configuration();
    StringBuilder boundary_suffix;
    boundary_suffix.append_repeated('s', Web::Identity::DocumentIdentityCodec::maximum_user_agent_bytes - 11);
    auto boundary_profile = profile("boundary"sv, IdentityProfileMode::Append, MUST(boundary_suffix.to_string()));
    boundary_profile.append_with_space = true;
    boundary_configuration.profiles.append(move(boundary_profile));
    boundary_configuration.tab_overrides.append({ .context_id = 10, .action = IdentityPolicyAction::Profile, .profile_id = "boundary"_string });
    auto boundary_policy = create_policy(move(boundary_configuration));
    auto boundary_input = input();
    StringBuilder ten_native_bytes;
    ten_native_bytes.append_repeated('n', 10);
    boundary_input.native_user_agent = MUST(ten_native_bytes.to_string());
    boundary_input.tab_id = 10;
    auto exact_limit = DocumentIdentityResolver::resolve(boundary_policy, boundary_input);
    EXPECT(!exact_limit.is_error());
    StringBuilder eleven_native_bytes;
    eleven_native_bytes.append_repeated('n', 11);
    boundary_input.native_user_agent = MUST(eleven_native_bytes.to_string());
    EXPECT(DocumentIdentityResolver::resolve(boundary_policy, boundary_input).is_error());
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
            .match_kind = IdentitySiteRuleMatchKind::HostAndPath,
            .selector = {},
            .ordering = IdentitySiteRuleOrdering::NativeSpecificity,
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
    EXPECT(*resolved.unresolved_site_compatibility_mode == Web::NavigatorCompatibilityMode::Gecko);
    EXPECT(resolved.diagnostic.has_value());
}

TEST_CASE(document_identity_resolver_completes_navigator_and_client_hints_from_profile_and_user_agent)
{
    auto configuration = base_configuration();
    configuration.profiles.append(profile("firefox"sv, IdentityProfileMode::Replace, "Mozilla/5.0 (Windows NT 10.0; Win64; x64; rv:140.0) Gecko/20100101 Firefox/140.0"_string));
    configuration.profiles.append(profile("chrome"sv, IdentityProfileMode::Replace, "Mozilla/5.0 (Macintosh; Intel Mac OS X 10_15_7) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/140.0.0.0 Safari/537.36"_string));
    auto explicit_profile = profile("explicit"sv, IdentityProfileMode::Replace, "Mozilla/5.0 (Linux; Android 14; Pixel 9) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/140.0.0.0 Mobile Safari/537.36"_string);
    IdentityClientHints hints;
    hints.brands = Vector<IdentityProfileBrand> { { "Chromium"_string, "140"_string }, { "Google Chrome"_string, "140"_string } };
    hints.platform = "Android"_string;
    hints.model = "Pixel 9"_string;
    hints.form_factors = Vector<String> { "Phone"_string, "Foldable"_string };
    explicit_profile.client_hints = move(hints);
    IdentityNavigatorProperties explicit_navigator { .app_version = {}, .platform = "Linux aarch64"_string, .vendor = {}, .product = {}, .oscpu = {}, .product_sub = {}, .build_id = {}, .user_agent = {}, .deleted_properties = {} };
    explicit_navigator.user_agent = "JS-only navigator UA"_string;
    explicit_navigator.product_sub = "custom-product-sub"_string;
    explicit_navigator.deleted_properties.append(IdentityNavigatorProperty::Vendor);
    explicit_profile.navigator = move(explicit_navigator);
    configuration.profiles.append(move(explicit_profile));
    auto omitted_profile = profile("omitted"sv, IdentityProfileMode::Replace, "Mozilla/5.0 Chrome/140.0.0.0"_string);
    omitted_profile.client_hints = IdentityClientHints {};
    omitted_profile.compatibility_mode = Web::NavigatorCompatibilityMode::WebKit;
    configuration.profiles.append(move(omitted_profile));
    configuration.tab_overrides.append({ .context_id = 20, .action = IdentityPolicyAction::Profile, .profile_id = "firefox"_string });
    configuration.tab_overrides.append({ .context_id = 21, .action = IdentityPolicyAction::Profile, .profile_id = "chrome"_string });
    configuration.tab_overrides.append({ .context_id = 22, .action = IdentityPolicyAction::Profile, .profile_id = "explicit"_string });
    configuration.tab_overrides.append({ .context_id = 23, .action = IdentityPolicyAction::Profile, .profile_id = "omitted"_string });
    auto policy = create_policy(move(configuration));

    auto resolve_tab = [&](i64 tab_id) {
        auto request = input();
        request.tab_id = tab_id;
        return MUST(DocumentIdentityResolver::resolve(policy, request)).snapshot;
    };

    auto firefox = resolve_tab(20);
    EXPECT(firefox.compatibility_mode == Web::NavigatorCompatibilityMode::Gecko);
    EXPECT_EQ(firefox.navigator_override(Web::Identity::NavigatorScalarProperty::Platform), "Win32"sv);
    EXPECT_EQ(firefox.client_hints.mode, Web::Identity::ClientHintsMode::Omit);

    auto chrome = resolve_tab(21);
    EXPECT(chrome.compatibility_mode == Web::NavigatorCompatibilityMode::Chrome);
    EXPECT_EQ(chrome.navigator_override(Web::Identity::NavigatorScalarProperty::Platform), "MacIntel"sv);
    EXPECT_EQ(chrome.client_hints.mode, Web::Identity::ClientHintsMode::Derive);

    auto explicit_identity = resolve_tab(22);
    EXPECT_EQ(explicit_identity.user_agent, "Mozilla/5.0 (Linux; Android 14; Pixel 9) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/140.0.0.0 Mobile Safari/537.36"sv);
    EXPECT_EQ(explicit_identity.navigator_override(Web::Identity::NavigatorScalarProperty::UserAgent), "JS-only navigator UA"sv);
    EXPECT_EQ(explicit_identity.navigator_override(Web::Identity::NavigatorScalarProperty::Platform), "Linux aarch64"sv);
    EXPECT_EQ(explicit_identity.navigator_override(Web::Identity::NavigatorScalarProperty::ProductSub), "custom-product-sub"sv);
    EXPECT(explicit_identity.deletes_navigator_property(Web::Identity::NavigatorScalarProperty::Vendor));
    EXPECT_EQ(explicit_identity.client_hints.mode, Web::Identity::ClientHintsMode::Explicit);
    EXPECT_EQ(explicit_identity.client_hints.brands.size(), 2u);
    EXPECT_EQ(explicit_identity.client_hints.brands[1].brand, "Google Chrome"sv);
    EXPECT(explicit_identity.client_hints.mobile);
    EXPECT_EQ(explicit_identity.client_hints.platform, "Android"sv);
    EXPECT_EQ(explicit_identity.client_hints.model, "Pixel 9"sv);
    EXPECT(explicit_identity.client_hints.form_factors.has_value());
    EXPECT_EQ(*explicit_identity.client_hints.form_factors, (Vector<String> { "Phone"_string, "Foldable"_string }));

    auto omitted = resolve_tab(23);
    EXPECT(omitted.compatibility_mode == Web::NavigatorCompatibilityMode::WebKit);
    EXPECT_EQ(omitted.client_hints.mode, Web::Identity::ClientHintsMode::Omit);
    EXPECT(!omitted.client_hints.form_factors.has_value());
}

TEST_CASE(identity_service_pool_choice_is_stable_rotates_and_clears_tab_overrides)
{
    auto configuration = base_configuration();
    configuration.profiles.append(profile("alternate"sv, IdentityProfileMode::Replace, "AlternateUA"_string));
    configuration.selector_mode = IdentitySelectorMode::Custom;
    configuration.custom_pools.append({
        .id = "shared"_string,
        .host_patterns = { "one.identity.test"_string, "two.identity.test"_string },
        .profile_ids = { "tab"_string, "alternate"_string },
    });
    auto store = MUST(IdentityPolicyStore::create_private_memory(move(configuration)));
    auto service = MUST(IdentityService::create_with_store(move(store)));
    auto first_url = URL::Parser::basic_parse("https://one.identity.test/page"sv).value();
    auto second_url = URL::Parser::basic_parse("https://two.identity.test/page"sv).value();

    auto first = MUST(service->resolve({}, first_url));
    auto same_group = MUST(service->resolve({}, second_url));
    EXPECT_EQ(first.snapshot.user_agent, same_group.snapshot.user_agent);
    auto unrelated_edit = service->configuration();
    unrelated_edit.protected_url_keywords.append("unrelated.test/path"_string);
    MUST(service->replace_configuration(move(unrelated_edit), service->revision()));
    auto after_unrelated_edit = MUST(service->resolve({}, first_url));
    EXPECT(after_unrelated_edit.snapshot.user_agent == "TabUA"sv || after_unrelated_edit.snapshot.user_agent == "AlternateUA"sv);
    auto same_revision = MUST(service->resolve({}, second_url));
    EXPECT_EQ(after_unrelated_edit.snapshot.user_agent, same_revision.snapshot.user_agent);
    auto old_snapshot_user_agent = first.snapshot.user_agent;
    auto before_rotation = after_unrelated_edit.snapshot.user_agent;
    auto reviewed_configuration = service->configuration();
    auto reviewed_revision = service->revision();
    MUST(service->rotate_custom_pool_choices());
    EXPECT_EQ(service->revision(), reviewed_revision + 1);
    auto stale_rotation_save = service->replace_configuration(move(reviewed_configuration), reviewed_revision);
    EXPECT(stale_rotation_save.is_error());
    auto after_rotation = MUST(service->resolve({}, first_url));
    EXPECT(after_rotation.snapshot.user_agent != before_rotation);
    EXPECT_EQ(first.snapshot.user_agent, old_snapshot_user_agent);

    MUST(service->set_tab_override(9901, IdentityOverride {
                                             .context_id = 0,
                                             .action = IdentityPolicyAction::Profile,
                                             .profile_id = "default"_string,
                                         }));
    MUST(service->set_tab_override(9902, IdentityOverride {
                                             .context_id = 0,
                                             .action = IdentityPolicyAction::Native,
                                             .profile_id = {},
                                         }));
    EXPECT(service->tab_override(9901).has_value());
    EXPECT(service->tab_override(9902).has_value());
    auto reviewed_before_clear = service->configuration();
    auto revision_before_clear = service->revision();
    MUST(service->clear_all_tab_overrides());
    EXPECT_EQ(service->revision(), revision_before_clear + 1);
    auto stale_clear_save = service->replace_configuration(move(reviewed_before_clear), revision_before_clear);
    EXPECT(stale_clear_save.is_error());
    EXPECT(!service->tab_override(9901).has_value());
    EXPECT(!service->tab_override(9902).has_value());
    auto revision_after_clear = service->revision();
    MUST(service->clear_all_tab_overrides());
    EXPECT_EQ(service->revision(), revision_after_clear);

    auto no_pool_store = MUST(IdentityPolicyStore::create_private_memory(base_configuration()));
    auto no_pool_service = MUST(IdentityService::create_with_store(move(no_pool_store)));
    auto revision_without_pool_rotation = no_pool_service->revision();
    MUST(no_pool_service->rotate_custom_pool_choices());
    EXPECT_EQ(no_pool_service->revision(), revision_without_pool_rotation);
}
