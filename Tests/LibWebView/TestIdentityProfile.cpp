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
    auto native_with_empty_app_version = native_profile();
    native_with_empty_app_version.id = "native-empty-app-version"_string;
    WebView::IdentityNavigatorProperties navigator;
    navigator.app_version = ""_string;
    native_with_empty_app_version.navigator = move(navigator);
    profiles.append(move(native_with_empty_app_version));

    WebView::IdentityProfile replace;
    replace.id = "replace-empty"_string;
    replace.label = "Empty replacement"_string;
    replace.group = "Custom"_string;
    replace.mode = WebView::IdentityProfileMode::Replace;
    replace.user_agent = ""_string;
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
    profiles.append(move(append));
    WebView::IdentityProfile empty;
    empty.id = "empty-ua"_string;
    empty.label = "Empty UA"_string;
    empty.group = "Custom"_string;
    empty.mode = WebView::IdentityProfileMode::Empty;
    profiles.append(move(empty));

    auto encoded = MUST(WebView::serialize_identity_profiles(profiles.span()));
    auto decoded = MUST(WebView::parse_identity_profiles(encoded));
    EXPECT_EQ(decoded.size(), profiles.size());
    EXPECT_EQ(decoded[0].mode, WebView::IdentityProfileMode::Native);
    EXPECT(!decoded[0].user_agent.has_value());
    EXPECT(decoded[1].navigator->app_version.has_value());
    EXPECT_EQ(decoded[1].navigator->app_version.value(), ""_string);
    EXPECT(decoded[2].user_agent.has_value());
    EXPECT_EQ(decoded[2].user_agent.value(), ""_string);
    EXPECT(decoded[2].client_hints->brands.has_value());
    EXPECT(decoded[2].client_hints->brands->is_empty());
    EXPECT_EQ(decoded[2].client_hints->full_version_list->size(), 2u);
    EXPECT_EQ(decoded[2].client_hints->full_version_list->at(0).name, "Second"_string);
    EXPECT_EQ(decoded[2].client_hints->platform.value(), ""_string);
    EXPECT_EQ(decoded[2].compatibility_mode.value(), Web::NavigatorCompatibilityMode::WebKit);
    EXPECT_EQ(decoded[3].mode, WebView::IdentityProfileMode::Append);
    EXPECT_EQ(decoded[3].user_agent.value(), " suffix"_string);
    EXPECT_EQ(decoded[4].mode, WebView::IdentityProfileMode::Empty);
    EXPECT(!decoded[4].user_agent.has_value());
}

TEST_CASE(identity_profile_documents_reject_unknown_or_invalid_data)
{
    EXPECT(WebView::parse_identity_profiles(R"({"version":2,"profiles":[]})"sv).is_error());
    EXPECT(WebView::parse_identity_profiles(R"({"version":1,"profiles":[],"future":true})"sv).is_error());
    EXPECT(WebView::parse_identity_profiles(R"({"version":1,"profiles":[{"id":"x","label":"X","group":"G","mode":"replace","userAgent":"x","future":true}]})"sv).is_error());
    EXPECT(WebView::parse_identity_profiles(R"({"version":1,"profiles":[{"id":"x","label":"X","group":"G","mode":"native","userAgent":"spoof"}]})"sv).is_error());
    EXPECT(WebView::parse_identity_profiles(R"({"version":1,"profiles":[{"id":"x","label":"X","group":"G","mode":"replace"}]})"sv).is_error());
    EXPECT(WebView::parse_identity_profiles(R"({"version":1,"profiles":[{"id":"x","label":"X","group":"G","mode":"replace","userAgent":"bad\r\nInjected: yes"}]})"sv).is_error());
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
