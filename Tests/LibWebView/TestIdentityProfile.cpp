/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonValue.h>
#include <AK/StringBuilder.h>
#include <LibTest/TestCase.h>
#include <LibWebView/Identity/Profile.h>
#include <LibWebView/UserAgent.h>

static WebView::IdentityProfile native_profile()
{
    WebView::IdentityProfile profile;
    profile.id = "native-default"_string;
    profile.label = "Native default"_string;
    profile.group = "Native"_string;
    profile.mode = WebView::IdentityProfileMode::Native;
    return profile;
}

TEST_CASE(seed_profiles_match_existing_presets)
{
    auto profiles = WebView::seed_identity_profiles();
    EXPECT_EQ(profiles.size(), WebView::user_agents.size());
    EXPECT_EQ(profiles.size(), 8u);
    size_t index = 0;
    for (auto const& user_agent : WebView::user_agents) {
        EXPECT_EQ(profiles[index].label, MUST(String::from_utf8(user_agent.key)));
        EXPECT_EQ(profiles[index].user_agent.value(), MUST(String::from_utf8(user_agent.value)));
        EXPECT_EQ(profiles[index].mode, WebView::IdentityProfileMode::Replace);
        EXPECT(!profiles[index].navigator.has_value());
        EXPECT(!profiles[index].client_hints.has_value());
        EXPECT(!profiles[index].compatibility_mode.has_value());
        ++index;
    }
}

TEST_CASE(identity_profile_modes_and_presence_round_trip)
{
    Vector<WebView::IdentityProfile> profiles;
    profiles.append(native_profile());

    WebView::IdentityProfile replace;
    replace.id = "replace-empty"_string;
    replace.label = "Empty replacement"_string;
    replace.group = "Custom"_string;
    replace.mode = WebView::IdentityProfileMode::Replace;
    replace.user_agent = ""_string;
    WebView::IdentityNavigatorProperties navigator;
    navigator.app_version = ""_string;
    navigator.platform = "Fixture JS platform"_string;
    navigator.user_agent = "JS-only navigator UA"_string;
    navigator.product_sub = "Fixture product sub"_string;
    navigator.deleted_properties.append(WebView::IdentityNavigatorProperty::Vendor);
    navigator.deleted_properties.append(WebView::IdentityNavigatorProperty::BuildID);
    replace.navigator = move(navigator);
    WebView::IdentityClientHints hints;
    hints.brands = Vector<WebView::IdentityProfileBrand> {};
    hints.full_version_list = Vector<WebView::IdentityProfileBrand> {
        { "Second"_string, "2.0"_string },
        { "First"_string, "1.0"_string },
    };
    hints.mobile = false;
    hints.platform = ""_string;
    hints.platform_version = "17.0"_string;
    hints.architecture = "arm"_string;
    hints.bitness = "64"_string;
    hints.model = "Phone"_string;
    hints.wow64 = false;
    replace.client_hints = move(hints);
    replace.compatibility_mode = Web::NavigatorCompatibilityMode::WebKit;
    profiles.append(move(replace));

    WebView::IdentityProfile append;
    append.id = "append-suffix"_string;
    append.label = "Append suffix"_string;
    append.group = "Custom"_string;
    append.mode = WebView::IdentityProfileMode::Append;
    append.user_agent = " suffix"_string;
    append.append_with_space = true;
    profiles.append(move(append));
    WebView::IdentityProfile literal_append;
    literal_append.id = "append-literal"_string;
    literal_append.label = "Literal append"_string;
    literal_append.group = "Custom"_string;
    literal_append.mode = WebView::IdentityProfileMode::Append;
    literal_append.user_agent = "suffix"_string;
    profiles.append(move(literal_append));
    WebView::IdentityProfile empty;
    empty.id = "empty-ua"_string;
    empty.label = "Empty UA"_string;
    empty.group = "Custom"_string;
    empty.mode = WebView::IdentityProfileMode::Empty;
    profiles.append(move(empty));

    auto encoded = MUST(WebView::serialize_identity_profiles(profiles.span()));
    auto decoded = MUST(WebView::parse_identity_profiles(encoded));
    EXPECT_EQ(decoded.size(), profiles.size());
    EXPECT(encoded.contains("\"appendWithSpace\":true"sv));
    EXPECT_EQ(decoded[0].mode, WebView::IdentityProfileMode::Native);
    EXPECT(!decoded[0].user_agent.has_value());
    EXPECT(decoded[1].navigator->app_version.has_value());
    EXPECT_EQ(decoded[1].navigator->app_version.value(), ""_string);
    EXPECT_EQ(decoded[1].navigator->user_agent.value(), "JS-only navigator UA"_string);
    EXPECT_EQ(decoded[1].navigator->product_sub.value(), "Fixture product sub"_string);
    EXPECT(decoded[1].navigator->deleted_properties.contains_slow(WebView::IdentityNavigatorProperty::Vendor));
    EXPECT(decoded[1].navigator->deleted_properties.contains_slow(WebView::IdentityNavigatorProperty::BuildID));
    EXPECT(decoded[1].user_agent.has_value());
    EXPECT_EQ(decoded[1].user_agent.value(), ""_string);
    EXPECT(decoded[1].client_hints->brands.has_value());
    EXPECT(decoded[1].client_hints->brands->is_empty());
    EXPECT_EQ(decoded[1].client_hints->full_version_list->size(), 2u);
    EXPECT_EQ(decoded[1].client_hints->full_version_list->at(0).name, "Second"_string);
    EXPECT_EQ(decoded[1].client_hints->platform.value(), ""_string);
    EXPECT_EQ(decoded[1].compatibility_mode.value(), Web::NavigatorCompatibilityMode::WebKit);
    EXPECT_EQ(decoded[2].mode, WebView::IdentityProfileMode::Append);
    EXPECT_EQ(decoded[2].user_agent.value(), " suffix"_string);
    EXPECT(decoded[2].append_with_space);
    EXPECT_EQ(decoded[3].mode, WebView::IdentityProfileMode::Append);
    EXPECT(!decoded[3].append_with_space);
    EXPECT_EQ(decoded[4].mode, WebView::IdentityProfileMode::Empty);
    EXPECT(!decoded[4].user_agent.has_value());
    EXPECT(!decoded[4].append_with_space);
    auto legacy_append = MUST(WebView::parse_identity_profiles(R"({"version":1,"profiles":[{"id":"legacy","label":"Legacy","group":"G","mode":"append","userAgent":"suffix"}]})"sv));
    EXPECT_EQ(legacy_append[0].mode, WebView::IdentityProfileMode::Append);
    EXPECT(!legacy_append[0].append_with_space);
    Vector<WebView::IdentityProfile> literal_append_profiles { decoded[3] };
    auto literal_append_json = MUST(WebView::serialize_identity_profiles(literal_append_profiles.span()));
    EXPECT(!literal_append_json.contains("appendWithSpace"sv));
}

TEST_CASE(identity_profile_roundtrips_bounded_custom_navigator_values)
{
    auto source = R"json({"version":1,"profiles":[{"id":"custom","label":"Custom","group":"Test","mode":"replace","userAgent":"Custom/1","navigator":{"customProperties":{"deviceMemory":{"action":"set","value":8},"__proto__":{"action":"set","value":{"safe":[null,true,2]}},"emptyValue":{"action":"empty"},"removed":{"action":"delete"}}}}]})json"sv;
    auto profiles = MUST(WebView::parse_identity_profiles(source));
    EXPECT(profiles[0].navigator.has_value());
    if (!profiles[0].navigator.has_value())
        return;
    auto const& properties = profiles[0].navigator->custom_properties;
    EXPECT_EQ(properties.size(), 4u);
    if (properties.size() != 4)
        return;
    EXPECT_EQ(properties[0].property, "deviceMemory"sv);
    EXPECT_EQ(properties[0].action, Web::Identity::NavigatorCustomPropertyAction::Set);
    EXPECT_EQ(properties[0].value.get_integer<i32>().value(), 8);
    EXPECT_EQ(properties[1].property, "__proto__"sv);
    EXPECT(properties[1].value.is_object());
    EXPECT_EQ(properties[2].action, Web::Identity::NavigatorCustomPropertyAction::Empty);
    EXPECT_EQ(properties[3].action, Web::Identity::NavigatorCustomPropertyAction::Delete);

    auto round_trip = MUST(WebView::parse_identity_profiles(MUST(WebView::serialize_identity_profiles(profiles.span()))));
    EXPECT(!round_trip.is_empty());
    if (round_trip.is_empty())
        return;
    EXPECT(round_trip[0].navigator.has_value());
    if (!round_trip[0].navigator.has_value())
        return;
    EXPECT_EQ(round_trip[0].navigator->custom_properties.size(), 4u);
    if (round_trip[0].navigator->custom_properties.size() != 4)
        return;
    EXPECT_EQ(round_trip[0].navigator->custom_properties[1].property, "__proto__"sv);
    EXPECT_EQ(round_trip[0].navigator->custom_properties[2].action, Web::Identity::NavigatorCustomPropertyAction::Empty);

    EXPECT(WebView::parse_identity_profiles(R"json({"version":1,"profiles":[{"id":"bad","label":"Bad","group":"Test","mode":"replace","userAgent":"UA","navigator":{"customProperties":{"platform":{"action":"set","value":1}}}}]})json"sv).is_error());
    EXPECT(WebView::parse_identity_profiles(R"json({"version":1,"profiles":[{"id":"bad","label":"Bad","group":"Test","mode":"replace","userAgent":"UA","navigator":{"customProperties":{"x":{"action":"set","value":1,"extra":2}}}}]})json"sv).is_error());
}
TEST_CASE(identity_profile_documents_reject_unknown_or_invalid_data)
{
    EXPECT(WebView::parse_identity_profiles(R"({"version":2,"profiles":[]})"sv).is_error());
    EXPECT(WebView::parse_identity_profiles(R"({"version":1,"profiles":[],"future":true})"sv).is_error());
    EXPECT(WebView::parse_identity_profiles(R"({"version":1,"profiles":[{"id":"x","label":"X","group":"G","mode":"replace","userAgent":"x","future":true}]})"sv).is_error());
    EXPECT(WebView::parse_identity_profiles(R"({"version":1,"profiles":[{"id":"x","label":"X","group":"G","mode":"native","userAgent":"spoof"}]})"sv).is_error());
    EXPECT(WebView::parse_identity_profiles(R"({"version":1,"profiles":[{"id":"x","label":"X","group":"G","mode":"replace"}]})"sv).is_error());
    EXPECT(WebView::parse_identity_profiles(R"({"version":1,"profiles":[{"id":"x","label":"X","group":"G","mode":"replace","userAgent":"bad\r\nInjected: yes"}]})"sv).is_error());
    EXPECT(WebView::parse_identity_profiles(R"({"version":1,"profiles":[{"id":"x","label":"X","group":"G","mode":"replace","userAgent":"x","appendWithSpace":true}]})"sv).is_error());
    EXPECT(WebView::parse_identity_profiles(R"({"version":1,"profiles":[{"id":"x","label":"X","group":"G","mode":"append","userAgent":"x","appendWithSpace":"true"}]})"sv).is_error());
    EXPECT(WebView::parse_identity_profiles(R"({"version":1,"profiles":[{"id":"duplicate","label":"A","group":"G","mode":"native"},{"id":"duplicate","label":"B","group":"G","mode":"empty"}]})"sv).is_error());

    StringBuilder oversized_profile;
    oversized_profile.append(R"({"version":1,"profiles":[{"id":"large","label":"Large","group":"G","mode":"replace","userAgent":")"sv);
    for (size_t i = 0; i < 65 * 1024; ++i)
        oversized_profile.append('a');
    oversized_profile.append(R"("}]})"sv);
    EXPECT(WebView::parse_identity_profiles(oversized_profile.string_view()).is_error());

    StringBuilder oversized_document;
    oversized_document.append(R"({"version":1,"profiles":[])"sv);
    for (size_t i = 0; i < 8 * 1024 * 1024; ++i)
        oversized_document.append(' ');
    oversized_document.append('}');
    EXPECT(WebView::parse_identity_profiles(oversized_document.string_view()).is_error());
}

TEST_CASE(identity_profile_serializer_rejects_duplicate_ids_and_controls)
{
    auto one = native_profile();
    Vector<WebView::IdentityProfile> duplicates { one, one };
    EXPECT(WebView::serialize_identity_profiles(duplicates.span()).is_error());

    one.id = "bad\nheader"_string;
    Vector<WebView::IdentityProfile> injected { move(one) };
    EXPECT(WebView::serialize_identity_profiles(injected.span()).is_error());
}

TEST_CASE(identity_profile_navigator_actions_distinguish_default_empty_delete_and_http_user_agent)
{
    auto profiles = MUST(WebView::parse_identity_profiles(R"json({"version":1,"profiles":[{"id":"actions","label":"Actions","group":"Test","mode":"replace","userAgent":"HTTP UA","navigator":{"appVersion":"","platform":"Set platform","vendor":null,"productSub":"20260101","buildID":null,"userAgent":"JS-only UA"}}]})json"sv));
    auto const& profile = profiles[0];
    EXPECT(!profile.navigator->oscpu.has_value());
    EXPECT(profile.navigator->app_version.has_value());
    EXPECT_EQ(profile.navigator->app_version.value(), ""_string);
    EXPECT(profile.navigator->deleted_properties.contains_slow(WebView::IdentityNavigatorProperty::Vendor));
    EXPECT(profile.navigator->deleted_properties.contains_slow(WebView::IdentityNavigatorProperty::BuildID));
    EXPECT_EQ(profile.user_agent.value(), "HTTP UA"_string);
    EXPECT_EQ(profile.navigator->user_agent.value(), "JS-only UA"_string);

    auto round_trip = MUST(WebView::parse_identity_profiles(MUST(WebView::serialize_identity_profiles(profiles.span()))));
    EXPECT_EQ(round_trip[0].navigator->user_agent.value(), "JS-only UA"_string);
    EXPECT(round_trip[0].navigator->deleted_properties.contains_slow(WebView::IdentityNavigatorProperty::Vendor));
}

TEST_CASE(identity_profile_rejects_ignored_or_conflicting_navigator_overrides)
{
    EXPECT(WebView::parse_identity_profiles(R"json({"version":1,"profiles":[{"id":"native","label":"Native","group":"Test","mode":"native","navigator":{"vendor":null}}]})json"sv).is_error());
    EXPECT(WebView::parse_identity_profiles(R"json({"version":1,"profiles":[{"id":"empty","label":"Empty","group":"Test","mode":"empty","navigator":{"appVersion":""}}]})json"sv).is_error());
    EXPECT(WebView::parse_identity_profiles(R"json({"version":1,"profiles":[{"id":"empty-template","label":"Empty template","group":"Test","mode":"replace","userAgent":"empty","navigator":{"userAgent":"JS UA"}}]})json"sv).is_error());
    EXPECT(WebView::parse_identity_profiles(R"json({"version":1,"profiles":[{"id":"duplicate","label":"Duplicate","group":"Test","mode":"replace","userAgent":"HTTP","navigator":{"vendor":"Set","vendor":null}}]})json"sv).is_error());
    EXPECT(WebView::parse_identity_profiles(R"json({"version":1,"profiles":[{"id":"type","label":"Type","group":"Test","mode":"replace","userAgent":"HTTP","navigator":{"vendor":false}}]})json"sv).is_error());
}

TEST_CASE(identity_profile_form_factors_preserve_absence_and_explicit_empty_and_reject_bad_values)
{
    auto legacy = WebView::parse_identity_profiles(R"json({"version":1,"profiles":[{"id":"legacy","label":"Legacy","group":"Test","mode":"replace","userAgent":"Chrome/1"}]})json"sv);
    EXPECT(!legacy.is_error());
    EXPECT(!legacy.value()[0].client_hints.has_value());

    auto explicit_empty = MUST(WebView::parse_identity_profiles(R"json({"version":1,"profiles":[{"id":"empty","label":"Empty","group":"Test","mode":"replace","userAgent":"Chrome/1","clientHints":{"brands":[{"name":"Chromium","version":"1"}],"formFactors":[]}}]})json"sv));
    EXPECT(explicit_empty[0].client_hints->form_factors.has_value());
    EXPECT(explicit_empty[0].client_hints->form_factors->is_empty());
    auto empty_round_trip = MUST(WebView::parse_identity_profiles(MUST(WebView::serialize_identity_profiles(explicit_empty.span()))));
    EXPECT(empty_round_trip[0].client_hints->form_factors.has_value());
    EXPECT(empty_round_trip[0].client_hints->form_factors->is_empty());
    auto explicit_values = MUST(WebView::parse_identity_profiles(R"json({"version":1,"profiles":[{"id":"factors","label":"Factors","group":"Test","mode":"replace","userAgent":"Chrome/1","clientHints":{"brands":[{"name":"Chromium","version":"1"}],"formFactors":["Phone","Foldable"]}}]})json"sv));
    auto values_round_trip = MUST(WebView::parse_identity_profiles(MUST(WebView::serialize_identity_profiles(explicit_values.span()))));
    EXPECT_EQ(values_round_trip[0].client_hints->form_factors->size(), 2u);
    EXPECT_EQ(values_round_trip[0].client_hints->form_factors->at(0), "Phone"_string);
    auto legacy_hints = WebView::parse_identity_profiles(R"json({"version":1,"profiles":[{"id":"legacy","label":"Legacy","group":"Test","mode":"replace","userAgent":"Chrome/1","clientHints":{"brands":[{"name":"Chromium","version":"1"}]}}]})json"sv);
    EXPECT(!legacy_hints.is_error());
    EXPECT(!legacy_hints.value()[0].client_hints->form_factors.has_value());
    EXPECT(WebView::parse_identity_profiles(R"json({"version":1,"profiles":[{"id":"bad","label":"Bad","group":"Test","mode":"replace","userAgent":"Chrome/1","clientHints":{"formFactors":[""]}}]})json"sv).is_error());
    EXPECT(WebView::parse_identity_profiles(R"json({"version":1,"profiles":[{"id":"bad","label":"Bad","group":"Test","mode":"replace","userAgent":"Chrome/1","clientHints":{"formFactors":["Phone"]}}]})json"sv).is_error());
    EXPECT(WebView::parse_identity_profiles(R"json({"version":1,"profiles":[{"id":"bad","label":"Bad","group":"Test","mode":"replace","userAgent":"Chrome/1","clientHints":{"formFactors":["bad\\value"]}}]})json"sv).is_error());
    StringBuilder long_factor;
    long_factor.append(R"({"version":1,"profiles":[{"id":"bad","label":"Bad","group":"Test","mode":"replace","userAgent":"Chrome/1","clientHints":{"formFactors":[")"sv);
    long_factor.append_repeated('x', 257);
    long_factor.append(R"("]}}]})"sv);
    EXPECT(WebView::parse_identity_profiles(long_factor.string_view()).is_error());
    StringBuilder too_many;
    too_many.append(R"({"version":1,"profiles":[{"id":"bad","label":"Bad","group":"Test","mode":"replace","userAgent":"Chrome/1","clientHints":{"formFactors":[)"sv);
    for (size_t i = 0; i <= 16; ++i) {
        if (i)
            too_many.append(',');
        too_many.append("\"F\""sv);
    }
    too_many.append("]}}]}"sv);
    EXPECT(WebView::parse_identity_profiles(too_many.string_view()).is_error());
}
