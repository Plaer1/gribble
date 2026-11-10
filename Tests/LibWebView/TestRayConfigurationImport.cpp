/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/StringBuilder.h>
#include <LibTest/TestCase.h>
#include <LibWebView/Identity/PolicyConfigurationCodec.h>
#include <LibWebView/Identity/RayConfigurationImport.h>

using namespace WebView;

static IdentityPolicyConfiguration policy_with(ReadonlySpan<IdentityProfile> profiles)
{
    IdentityPolicyConfiguration configuration;
    for (auto const& profile : profiles)
        configuration.profiles.append(profile);
    return configuration;
}

TEST_CASE(ray_import_converts_literal_ua_custom_and_exact_parser_metadata)
{
    auto source = R"json({
        "ua": "Ray/1",
        "custom": {"example.test": ["", "Custom/1", "Ray/1"]},
        "parser": {
            "Ray/1": {"platform":"Windows", "vendor":"Ray Vendor"},
            "ParserOnly/1": {"appVersion":"App/1", "product":"Gecko"}
        },
        "mode": "advanced", "blacklist": ["example.test"], "whitelist": [], "protected": [],
        "userAgentData": {}, "remote-address": "https://example.test/policy"
    })json"sv;
    auto preview = MUST(RayConfigurationImport::preview(source, IdentityPolicyConfiguration {}));
    EXPECT_EQ(preview.profiles.size(), 3u);
    if (preview.profiles.size() == 3) {
        EXPECT_EQ(preview.profiles[0].user_agent.value(), "Ray/1"_string);
        EXPECT_EQ(preview.profiles[0].navigator->platform.value(), "Windows"_string);
        EXPECT_EQ(preview.profiles[1].user_agent.value(), "Custom/1"_string);
        EXPECT_EQ(preview.profiles[2].user_agent.value(), "ParserOnly/1"_string);
        EXPECT_EQ(preview.profiles[2].navigator->app_version.value(), "App/1"_string);
        EXPECT_EQ(preview.profiles[0].group, "Ray import"_string);
    }
    EXPECT(any_of(preview.diagnostics, [](auto const& d) { return d.message.contains("Empty Ray User-Agent"sv); }));
    EXPECT(any_of(preview.diagnostics, [](auto const& d) { return d.path == "remote-address"_string; }));
    EXPECT(any_of(preview.diagnostics, [](auto const& d) { return d.message.contains("unlisted properties use Ladybird defaults"sv); }));
    EXPECT(any_of(preview.diagnostics, [](auto const& d) { return d.path == "custom"_string && d.message.contains("scope"sv); }));
    IdentityPolicyConfiguration combined;
    combined.profiles = preview.profiles;
    auto encoded = MUST(IdentityPolicyConfigurationCodec::encode(combined));
    auto decoded = MUST(IdentityPolicyConfigurationCodec::decode(encoded));
    EXPECT_EQ(decoded.profiles.size(), preview.profiles.size());
}

TEST_CASE(ray_import_maps_scalar_set_empty_delete_and_js_only_user_agent)
{
    auto source = R"json({"ua":"${platform}","custom":{"host":["empty","Bad/1","Mismatch/1","Delete/1","[delete]","Omit/1"]},
        "parser":{
            "Bad/1":{"platform":false},
            "Mismatch/1":{"userAgent":"Different/1"},
            "Delete/1":{"platform":"[delete]","productSub":"empty","buildID":"Build/1","vendor":"V","product":"Gecko","oscpu":"OS/1","appVersion":"App/1"},
            "Omit/1":{"userAgent":"JS/1","userAgentData":"[delete]"}
        }})json"sv;
    auto preview = MUST(RayConfigurationImport::preview(source, IdentityPolicyConfiguration {}));
    EXPECT_EQ(preview.profiles.size(), 3u);
    EXPECT(any_of(preview.diagnostics, [](auto const& d) { return d.message.contains("template expressions"sv); }));
    EXPECT(any_of(preview.diagnostics, [](auto const& d) { return d.message.contains("special runtime behavior"sv); }));
    EXPECT(any_of(preview.diagnostics, [](auto const& d) { return d.message.contains("unsupported property/value"sv); }));
    EXPECT(any_of(preview.diagnostics, [](auto const& d) { return d.message.contains("deletion sentinel"sv); }));
    auto deleted = find_if(preview.profiles.begin(), preview.profiles.end(), [](auto const& profile) { return profile.user_agent.has_value() && *profile.user_agent == "Delete/1"sv; });
    ASSERT(deleted != preview.profiles.end());
    ASSERT(deleted->navigator.has_value());
    EXPECT(any_of(deleted->navigator->deleted_properties, [](auto property) { return property == IdentityNavigatorProperty::Platform; }));
    EXPECT_EQ(deleted->navigator->product_sub.value(), ""_string);
    EXPECT_EQ(deleted->navigator->build_id.value(), "Build/1"_string);
    auto omitted = find_if(preview.profiles.begin(), preview.profiles.end(), [](auto const& profile) { return profile.user_agent.has_value() && *profile.user_agent == "Omit/1"sv; });
    ASSERT(omitted != preview.profiles.end());
    ASSERT(omitted->navigator.has_value());
    EXPECT_EQ(omitted->navigator->user_agent.value(), "JS/1"_string);
    ASSERT(omitted->client_hints.has_value());
    ASSERT(omitted->client_hints->brands.has_value());
    EXPECT(omitted->client_hints->brands->is_empty());
    IdentityPolicyConfiguration round_trip_input;
    round_trip_input.profiles = preview.profiles;
    auto round_trip = MUST(IdentityPolicyConfigurationCodec::decode(MUST(IdentityPolicyConfigurationCodec::encode(round_trip_input))));
    auto round_tripped_omitted = find_if(round_trip.profiles.begin(), round_trip.profiles.end(), [](auto const& profile) { return profile.user_agent.has_value() && *profile.user_agent == "Omit/1"sv; });
    ASSERT(round_tripped_omitted != round_trip.profiles.end());
    EXPECT_EQ(round_tripped_omitted->navigator->user_agent.value(), "JS/1"_string);
    EXPECT(round_tripped_omitted->client_hints->brands->is_empty());
    auto round_tripped_deleted = find_if(round_trip.profiles.begin(), round_trip.profiles.end(), [](auto const& profile) { return profile.user_agent.has_value() && *profile.user_agent == "Delete/1"sv; });
    ASSERT(round_tripped_deleted != round_trip.profiles.end());
    ASSERT(round_tripped_deleted->navigator.has_value());
    EXPECT(any_of(round_tripped_deleted->navigator->deleted_properties, [](auto property) { return property == IdentityNavigatorProperty::Platform; }));
}

TEST_CASE(ray_import_preserves_empty_supported_parser_properties_and_deduplicates_only_equivalent_personas)
{
    auto source = R"json({"ua":"Same/1","custom":{"host":["Same/1"]},"parser":{"Same/1":{"platform":"","vendor":"V"},"Other/1":{"platform":""}}})json"sv;
    IdentityProfile existing {
        .id = "existing"_string,
        .label = "Existing"_string,
        .group = "Existing"_string,
        .badge = {},
        .mode = IdentityProfileMode::Replace,
        .user_agent = "Same/1"_string,
        .navigator = IdentityNavigatorProperties { .app_version = {}, .platform = ""_string, .vendor = "V"_string, .product = {}, .oscpu = {}, .product_sub = {}, .build_id = {}, .user_agent = {}, .deleted_properties = {} },
        .client_hints = {},
        .compatibility_mode = {},
    };
    auto preview = MUST(RayConfigurationImport::preview(source, policy_with({ &existing, 1 })));
    EXPECT_EQ(preview.profiles.size(), 1u);
    if (preview.profiles.size() == 1) {
        EXPECT_EQ(preview.profiles[0].user_agent.value(), "Other/1"_string);
        EXPECT(preview.profiles[0].navigator->platform.has_value());
        EXPECT(preview.profiles[0].navigator->platform->is_empty());
    }
    EXPECT(any_of(preview.diagnostics, [](auto const& d) { return d.message.contains("Equivalent literal"sv); }));
}

TEST_CASE(ray_import_uses_collision_safe_ids_and_combined_profile_capacity)
{
    auto source = R"({"ua":"Agent/1","custom":{"host":["Agent/2"]}})"sv;
    IdentityProfile collision {
        .id = "ray-import-0"_string,
        .label = "Old"_string,
        .group = "Old"_string,
        .badge = {},
        .mode = IdentityProfileMode::Native,
        .user_agent = {},
        .navigator = {},
        .client_hints = {},
        .compatibility_mode = {},
    };
    auto preview = MUST(RayConfigurationImport::preview(source, policy_with({ &collision, 1 })));
    EXPECT_EQ(preview.profiles.size(), 2u);
    if (preview.profiles.size() == 2) {
        EXPECT_EQ(preview.profiles[0].id, "ray-import-0-2"_string);
        EXPECT_EQ(preview.profiles[1].id, "ray-import-1"_string);
    }
    Vector<IdentityProfile> full;
    full.ensure_capacity(RayConfigurationImport::maximum_profiles);
    for (size_t i = 0; i < RayConfigurationImport::maximum_profiles; ++i) {
        IdentityProfile profile;
        profile.id = MUST(String::formatted("existing-{}", i));
        profile.label = "Existing"_string;
        profile.group = "Existing"_string;
        full.append(move(profile));
    }
    auto full_preview = MUST(RayConfigurationImport::preview(source, policy_with(full)));
    EXPECT(full_preview.profiles.is_empty());
    EXPECT(any_of(full_preview.diagnostics, [](auto const& d) { return d.message.contains("Combined native profile limit"sv); }));
}

TEST_CASE(ray_import_rejects_bad_root_types_row_types_and_limits)
{
    EXPECT(RayConfigurationImport::preview("[]"sv, IdentityPolicyConfiguration {}).is_error());
    EXPECT(RayConfigurationImport::preview(R"({"ua":[]})"sv, IdentityPolicyConfiguration {}).is_error());
    EXPECT(RayConfigurationImport::preview(R"({"custom":{"host":4}})"sv, IdentityPolicyConfiguration {}).is_error());
    StringBuilder too_many;
    too_many.append("{\"custom\":{\"host\":["sv);
    for (size_t i = 0; i <= RayConfigurationImport::maximum_profiles; ++i) {
        if (i) too_many.append(',');
        too_many.append("\"A\""sv);
    }
    too_many.append("]}}"sv);
    EXPECT(RayConfigurationImport::preview(too_many.string_view(), IdentityPolicyConfiguration {}).is_error());
    StringBuilder too_large;
    too_large.append_repeated('x', RayConfigurationImport::maximum_document_bytes + 1);
    EXPECT(RayConfigurationImport::preview(too_large.string_view(), IdentityPolicyConfiguration {}).is_error());
}

TEST_CASE(ray_import_skips_oversized_and_control_values_and_malformed_parser_rows)
{
    StringBuilder document;
    document.append(R"({"ua":"Valid/1","custom":{"host":["Control\u0001Value","TooLong)"sv);
    document.append_repeated('x', 4097);
    document.append(R"("]},"parser":{"ParserOnly/1":false}})"sv);
    auto preview = MUST(RayConfigurationImport::preview(document.string_view(), IdentityPolicyConfiguration {}));
    EXPECT_EQ(preview.profiles.size(), 1u);
    EXPECT(any_of(preview.diagnostics, [](auto const& d) { return d.message.contains("Exact parser entry is not an object"sv); }));
    EXPECT(any_of(preview.diagnostics, [](auto const& d) { return d.message.contains("control bytes"sv); }));
    EXPECT(any_of(preview.diagnostics, [](auto const& d) { return d.message.contains("overlong"sv); }));
}

TEST_CASE(ray_import_does_not_deduplicate_same_user_agent_with_different_navigator)
{
    auto source = R"({"ua":"Same/1","parser":{"Same/1":{"platform":"RayOS"}}})"sv;
    IdentityProfile existing {
        .id = "different-existing"_string,
        .label = "Existing"_string,
        .group = "Existing"_string,
        .badge = {},
        .mode = IdentityProfileMode::Replace,
        .user_agent = "Same/1"_string,
        .navigator = IdentityNavigatorProperties { .app_version = {}, .platform = "OtherOS"_string, .vendor = {}, .product = {}, .oscpu = {}, .product_sub = {}, .build_id = {}, .user_agent = {}, .deleted_properties = {} },
        .client_hints = {},
        .compatibility_mode = {},
    };
    auto preview = MUST(RayConfigurationImport::preview(source, policy_with({ &existing, 1 })));
    EXPECT_EQ(preview.profiles.size(), 1u);
    if (preview.profiles.size() == 1)
        EXPECT_EQ(preview.profiles[0].navigator->platform.value(), "RayOS"_string);
}

TEST_CASE(ray_import_maps_pinned_empty_parser_sentinel_to_empty_native_property)
{
    auto source = R"({"ua":"Ray/1","parser":{"Ray/1":{"platform":"empty"}}})"sv;
    auto preview = MUST(RayConfigurationImport::preview(source, IdentityPolicyConfiguration {}));
    ASSERT(preview.profiles.size() == 1);
    ASSERT(preview.profiles[0].navigator.has_value());
    ASSERT(preview.profiles[0].navigator->platform.has_value());
    EXPECT(preview.profiles[0].navigator->platform->is_empty());
}

TEST_CASE(ray_import_dedupe_includes_deleted_properties_js_user_agent_and_ua_data_omission)
{
    auto source = R"({"ua":"Same/1","parser":{"Same/1":{"platform":"[delete]","userAgent":"JS/1","userAgentData":"[delete]"}}})"sv;
    IdentityProfile existing {
        .id = "same-http-ua-different-js"_string,
        .label = "Existing"_string,
        .group = "Existing"_string,
        .badge = {},
        .mode = IdentityProfileMode::Replace,
        .user_agent = "Same/1"_string,
        .navigator = IdentityNavigatorProperties { .app_version = {}, .platform = {}, .vendor = {}, .product = {}, .oscpu = {}, .product_sub = {}, .build_id = {}, .user_agent = "OtherJS/1"_string, .deleted_properties = {} },
        .client_hints = IdentityClientHints { .brands = Vector<IdentityProfileBrand> {}, .full_version_list = {}, .mobile = {}, .platform = {}, .platform_version = {}, .architecture = {}, .bitness = {}, .model = {}, .wow64 = {}, .form_factors = {} },
        .compatibility_mode = {},
    };
    existing.navigator->deleted_properties.append(IdentityNavigatorProperty::Platform);
    auto preview = MUST(RayConfigurationImport::preview(source, policy_with({ &existing, 1 })));
    EXPECT_EQ(preview.profiles.size(), 1u);
    if (preview.profiles.size() == 1) {
        EXPECT_EQ(preview.profiles[0].navigator->user_agent.value(), "JS/1"_string);
        EXPECT_EQ(preview.profiles[0].client_hints->brands->size(), 0u);
        EXPECT_EQ(preview.profiles[0].navigator->deleted_properties.size(), 1u);
    }

    existing.navigator->user_agent = "JS/1"_string;
    existing.client_hints->mobile = true;
    auto different_hints = MUST(RayConfigurationImport::preview(source, policy_with({ &existing, 1 })));
    EXPECT_EQ(different_hints.profiles.size(), 1u);

    existing.client_hints->mobile = {};
    auto exact_match = MUST(RayConfigurationImport::preview(source, policy_with({ &existing, 1 })));
    EXPECT(exact_match.profiles.is_empty());

    existing.navigator->deleted_properties.clear();
    auto different_deleted_fields = MUST(RayConfigurationImport::preview(source, policy_with({ &existing, 1 })));
    EXPECT_EQ(different_deleted_fields.profiles.size(), 1u);
}

TEST_CASE(ray_import_validates_appended_profiles_with_full_current_policy)
{
    IdentityPolicyConfiguration current;
    current.default_profile_id = "missing-profile"_string;
    auto result = RayConfigurationImport::preview(R"({"ua":"New/1"})"sv, current);
    EXPECT(result.is_error());
}
