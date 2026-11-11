/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <AK/StringBuilder.h>
#include <LibTest/TestCase.h>
#include <LibWebView/Identity/Policy.h>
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
            "Ray/1": {"platform":"Windows", "vendor":"Ray Vendor", "deviceMemory":8, "__proto__":{"safe":[true,2]}, "emptyValue":"empty", "removed":"[delete]"},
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
        EXPECT(preview.profiles[0].navigator.has_value());
        if (!preview.profiles[0].navigator.has_value())
            return;
        auto const& custom = preview.profiles[0].navigator->custom_properties;
        EXPECT_EQ(custom.size(), 4u);
        if (custom.size() != 4)
            return;
        EXPECT_EQ(custom[0].property, "deviceMemory"sv);
        EXPECT_EQ(custom[0].value.get_integer<i32>().value(), 8);
        EXPECT_EQ(custom[1].property, "__proto__"sv);
        EXPECT(custom[1].value.is_object());
        EXPECT_EQ(custom[2].action, Web::Identity::NavigatorCustomPropertyAction::Empty);
        EXPECT_EQ(custom[3].action, Web::Identity::NavigatorCustomPropertyAction::Delete);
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

TEST_CASE(
    ray_backup_preview_applies_representable_selectors_and_preserves_native_context)
{
    auto source = R"json({"ua":"Ray/1","mode":"custom","blacklist":["ads.example"],"whitelist":["shop.example"],"protected":["/protected/"],"custom":{"news.example":["News/1","News/2"]},"parser":{"Ray/1":{"platform":"RayOS"}},"remote-address":"https://remote.invalid/prefs","managed":{"mode":"whitelist"}})json"sv;
    auto current = IdentityPolicyConfiguration {};
    current.selector_mode = IdentitySelectorMode::Whitelist;
    current.whitelist_hosts.append("existing.example"_string);
    current.site_rules.append({ .id = "existing-native"_string,
        .order = 0,
        .enabled = true,
        .host_pattern = "keep.example"_string,
        .scheme = {},
        .port = {},
        .path_glob = "*"_string,
        .action = IdentityPolicyAction::Native,
        .profile_id = {},
        .selector = {},
    });

    auto preview = MUST(RayConfigurationImport::preview_backup(source, current));
    auto const& candidate = preview.proposed_configuration;
    EXPECT_EQ(candidate.selector_mode, IdentitySelectorMode::Custom);
    EXPECT_EQ(candidate.blacklist_hosts.size(), 1u);
    EXPECT_EQ(candidate.whitelist_hosts.size(), 1u);
    EXPECT_EQ(candidate.whitelist_hosts[0], "shop.example"_string);
    EXPECT_EQ(candidate.protected_url_keywords.size(), 1u);
    EXPECT_EQ(candidate.custom_pools.size(), 1u);
    EXPECT_EQ(candidate.default_profile_id.value(), "ray-import-0"_string);
    ASSERT(candidate.site_rules.size() == 1u);
    EXPECT_EQ(candidate.site_rules[0].id, "existing-native"_string);
    EXPECT(any_of(preview.diagnostics, [](auto const& item) {
        return item.path == "remote-address"_string;
    }));
    EXPECT(any_of(preview.diagnostics, [](auto const& item) {
        return item.path == "preferences"_string;
    }));
    EXPECT(any_of(preview.diagnostics, [](auto const& item) {
        return item.message.contains("keeps the selected member until policy changes or explicit rotation"sv);
    }));
    auto encoded = MUST(IdentityPolicyConfigurationCodec::encode(candidate));
    auto decoded = MUST(IdentityPolicyConfigurationCodec::decode(encoded));
    EXPECT_EQ(decoded.selector_mode, candidate.selector_mode);
    EXPECT_EQ(decoded.custom_pools.size(), candidate.custom_pools.size());
    ASSERT(decoded.site_rules.size() == 1u);
    EXPECT_EQ(decoded.site_rules[0].id, "existing-native"_string);
}

TEST_CASE(ray_backup_supported_export_preserves_multi_candidate_pools_and_fallback)
{
    IdentityPolicyConfiguration policy;
    IdentityProfile first { .id = "first"_string,
        .label = "First"_string,
        .group = "Test"_string,
        .badge = {},
        .mode = IdentityProfileMode::Replace,
        .user_agent = "First/1"_string,
        .navigator = {},
        .client_hints = {},
        .compatibility_mode = {} };
    IdentityProfile second { .id = "second"_string,
        .label = "Second"_string,
        .group = "Test"_string,
        .badge = {},
        .mode = IdentityProfileMode::Replace,
        .user_agent = "Second/1"_string,
        .navigator = {},
        .client_hints = {},
        .compatibility_mode = {} };
    policy.profiles.append(move(first));
    policy.profiles.append(move(second));
    policy.selector_mode = IdentitySelectorMode::Custom;
    policy.custom_fallback_profile_ids.append("first"_string);
    policy.custom_fallback_profile_ids.append("second"_string);
    policy.custom_pools.append({ "news"_string,
        { "news.example"_string },
        { "first"_string, "second"_string } });

    auto exported = MUST(RayConfigurationImport::export_supported_backup(policy));
    EXPECT_EQ(exported.profile_count, 2u);
    auto json = MUST(JsonValue::from_string(exported.json));
    auto custom = json.as_object().get_object("custom"sv);
    EXPECT(custom.has_value());
    if (!custom.has_value())
        return;
    auto fallback = custom->get_array("*"sv);
    EXPECT(fallback.has_value());
    if (!fallback.has_value())
        return;
    EXPECT_EQ(fallback->size(), 2u);
    if (fallback->size() != 2)
        return;
    EXPECT_EQ(fallback->at(0).as_string(), "First/1"_string);
    EXPECT_EQ(fallback->at(1).as_string(), "Second/1"_string);
    auto news = custom->get_array("news.example"sv);
    EXPECT(news.has_value());
    if (!news.has_value())
        return;
    EXPECT_EQ(news->size(), 2u);
    if (news->size() != 2)
        return;
    EXPECT_EQ(news->at(0).as_string(), "First/1"_string);
    EXPECT_EQ(news->at(1).as_string(), "Second/1"_string);

    auto round_trip = MUST(RayConfigurationImport::preview_backup(exported.json, {}));
    EXPECT_EQ(round_trip.proposed_configuration.custom_fallback_profile_ids.size(), 2u);
    EXPECT_EQ(round_trip.proposed_configuration.custom_pools.size(), 1u);
    if (round_trip.proposed_configuration.custom_fallback_profile_ids.size() != 2
        || round_trip.proposed_configuration.custom_pools.size() != 1)
        return;
    EXPECT_EQ(round_trip.proposed_configuration.custom_pools[0].profile_ids.size(), 2u);
    if (round_trip.proposed_configuration.custom_pools[0].profile_ids.size() != 2)
        return;
    EXPECT_EQ(round_trip.proposed_configuration.custom_fallback_profile_ids[0], round_trip.proposed_configuration.custom_pools[0].profile_ids[0]);
    EXPECT_EQ(round_trip.proposed_configuration.custom_fallback_profile_ids[1], round_trip.proposed_configuration.custom_pools[0].profile_ids[1]);
    auto profile_for_id = [&](String const& id) -> Optional<String> {
        auto profile = round_trip.proposed_configuration.profiles.first_matching([&](auto const& item) { return item.id == id; });
        if (!profile.has_value())
            return {};
        return profile->user_agent;
    };
    auto first_round_trip_ua = profile_for_id(round_trip.proposed_configuration.custom_fallback_profile_ids[0]);
    auto second_round_trip_ua = profile_for_id(round_trip.proposed_configuration.custom_fallback_profile_ids[1]);
    EXPECT(first_round_trip_ua.has_value());
    EXPECT(second_round_trip_ua.has_value());
    if (!first_round_trip_ua.has_value() || !second_round_trip_ua.has_value())
        return;
    EXPECT_EQ(*first_round_trip_ua, "First/1"_string);
    EXPECT_EQ(*second_round_trip_ua, "Second/1"_string);
}

TEST_CASE(ray_backup_unsupported_multi_candidate_group_does_not_leak_persona_metadata)
{
    IdentityProfile supported { .id = "supported"_string,
        .label = "Supported"_string,
        .group = "Test"_string,
        .badge = {},
        .mode = IdentityProfileMode::Replace,
        .user_agent = "Supported/1"_string,
        .navigator = {},
        .client_hints = {},
        .compatibility_mode = {} };
    IdentityProfile unsupported { .id = "unsupported"_string,
        .label = "Unsupported"_string,
        .group = "Test"_string,
        .badge = {},
        .mode = IdentityProfileMode::Replace,
        .user_agent = "Unsupported/1"_string,
        .navigator = {},
        .client_hints = IdentityClientHints {},
        .compatibility_mode = {} };
    auto policy = policy_with({ &supported, 1 });
    policy.profiles.append(move(unsupported));
    policy.selector_mode = IdentitySelectorMode::Custom;
    policy.custom_pools.append({ "mixed"_string,
        { "mixed.example"_string },
        { "supported"_string, "unsupported"_string } });

    auto exported = MUST(RayConfigurationImport::export_supported_backup(policy));
    EXPECT_EQ(exported.profile_count, 0u);
    auto json = MUST(JsonValue::from_string(exported.json));
    auto custom = json.as_object().get_object("custom"sv);
    EXPECT(custom.has_value());
    if (!custom.has_value())
        return;
    EXPECT(!custom->has("mixed.example"sv));
    auto parser = json.as_object().get_object("parser"sv);
    EXPECT(!parser.has_value() || !parser->has("Supported/1"sv));
    EXPECT(any_of(exported.diagnostics, [](auto const& item) {
        return item.path == "mixed"_string && item.message.contains("not an exact Ray literal replacement"sv);
    }));
}

TEST_CASE(ray_import_existing_persona_mapping_survives_full_profile_capacity)
{
    Vector<IdentityProfile> profiles;
    profiles.ensure_capacity(IdentityPolicy::maximum_profiles);
    IdentityProfile existing {
        .id = "ray-existing"_string,
        .label = "Ray existing"_string,
        .group = "Existing"_string,
        .badge = {},
        .mode = IdentityProfileMode::Replace,
        .user_agent = "Ray/Existing"_string,
        .navigator = {},
        .client_hints = {},
        .compatibility_mode = {},
    };
    profiles.append(existing);
    for (size_t index = 1; index < IdentityPolicy::maximum_profiles; ++index) {
        profiles.append({
            .id = MUST(String::formatted("full-{}", index)),
            .label = "Full"_string,
            .group = "Existing"_string,
            .badge = {},
            .mode = IdentityProfileMode::Replace,
            .user_agent = MUST(String::formatted("Existing/{}", index)),
            .navigator = {},
            .client_hints = {},
            .compatibility_mode = {},
        });
    }
    auto preview = MUST(RayConfigurationImport::preview(
        R"({"ua":"Ray/Existing"})"sv,
        policy_with({ profiles.data(), profiles.size() })));
    EXPECT(preview.profiles.is_empty());
    ASSERT(preview.profile_mappings.size() == 1u);
    EXPECT_EQ(preview.profile_mappings[0].profile_id, "ray-existing"_string);
}

TEST_CASE(
    ray_backup_unrepresentable_custom_row_preserves_existing_custom_family)
{
    IdentityProfile existing {
        .id = "kept-profile"_string,
        .label = "Kept"_string,
        .group = "Existing"_string,
        .badge = {},
        .mode = IdentityProfileMode::Replace,
        .user_agent = "Kept/1"_string,
        .navigator = {},
        .client_hints = {},
        .compatibility_mode = {},
    };
    auto current = policy_with({ &existing, 1 });
    current.selector_mode = IdentitySelectorMode::Blacklist;
    current.blacklist_hosts.append("existing-block.example"_string);
    current.custom_pools.append(
        { "kept-pool"_string, { "kept.example"_string }, { "kept-profile"_string } });
    auto preview = MUST(RayConfigurationImport::preview_backup(
        R"({"mode":"custom","custom":{"new.example":"New/1","bad/path":"Skipped/1"}})"sv,
        current));
    EXPECT_EQ(preview.proposed_configuration.custom_pools.size(), 1u);
    EXPECT_EQ(preview.proposed_configuration.custom_pools[0].id,
        "kept-pool"_string);
    EXPECT_EQ(preview.proposed_configuration.selector_mode,
        IdentitySelectorMode::Blacklist);
    EXPECT_EQ(preview.proposed_configuration.blacklist_hosts[0],
        "existing-block.example"_string);
    EXPECT_EQ(preview.proposed_configuration.profiles.size(), 1u);
    EXPECT_EQ(preview.appended_profile_count, 0u);
    EXPECT(!preview.has_changes);
    EXPECT(any_of(preview.diagnostics, [](auto const& item) {
        return item.message.contains(
            "complete custom family is preserved unchanged"sv);
    }));
}

TEST_CASE(ray_backup_single_candidate_custom_rules_round_trip_through_supported_export)
{
    auto imported = MUST(RayConfigurationImport::preview_backup(
        R"({"ua":"Default/1","mode":"custom","custom":{"shop.example":"Shop/2"}})"sv,
        IdentityPolicyConfiguration {}));
    auto exported = MUST(RayConfigurationImport::export_supported_backup(imported.proposed_configuration));
    auto round_trip = MUST(RayConfigurationImport::preview_backup(exported.json, IdentityPolicyConfiguration {}));
    auto before = MUST(IdentityPolicy::create(imported.proposed_configuration));
    auto after = MUST(IdentityPolicy::create(round_trip.proposed_configuration));
    EXPECT_EQ(before.resolve("https://shop.example/item"sv).profile.user_agent.value(), "Shop/2"_string);
    EXPECT_EQ(after.resolve("https://shop.example/item"sv).profile.user_agent.value(), "Shop/2"_string);
    EXPECT_EQ(before.resolve("https://other.example/item"sv).profile.user_agent.value(), "Default/1"_string);
    EXPECT_EQ(after.resolve("https://other.example/item"sv).profile.user_agent.value(), "Default/1"_string);
}
