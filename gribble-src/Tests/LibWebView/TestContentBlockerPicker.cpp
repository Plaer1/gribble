/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <LibTest/TestCase.h>
#include <LibWebView/ContentBlocking/PickedFilter.h>
#include <LibWebView/ContentBlocking/ResourcePack.h>

using namespace WebView::ContentBlocking;

TEST_CASE(picked_filter_is_appended_once_and_scoped_to_the_page_host)
{
    auto filters = MUST(append_picked_cosmetic_filter(""sv, "example.com##.ad"sv, "example.com"sv));
    EXPECT_EQ(filters, "example.com##.ad\n"sv);

    filters = MUST(append_picked_cosmetic_filter("||ads.example^"sv, "example.com##div > .banner"sv, "example.com"sv));
    EXPECT_EQ(filters, "||ads.example^\nexample.com##div > .banner\n"sv);

    // An identical rule is not duplicated.
    EXPECT_EQ(MUST(append_picked_cosmetic_filter(filters, "example.com##div > .banner"sv, "example.com"sv)), filters);
}

TEST_CASE(picked_filter_rejects_untrusted_shapes)
{
    // Another site, or a broader/global scope.
    EXPECT(append_picked_cosmetic_filter(""sv, "other.example##.ad"sv, "example.com"sv).is_error());
    EXPECT(append_picked_cosmetic_filter(""sv, "##.ad"sv, "example.com"sv).is_error());
    EXPECT(append_picked_cosmetic_filter(""sv, "com##.ad"sv, "example.com"sv).is_error());
    // Not cosmetic, multiple lines, or filter syntax smuggled into the selector.
    EXPECT(append_picked_cosmetic_filter(""sv, "||example.com^"sv, "example.com"sv).is_error());
    EXPECT(append_picked_cosmetic_filter(""sv, "example.com##.a\n||evil.example^"sv, "example.com"sv).is_error());
    EXPECT(append_picked_cosmetic_filter(""sv, "example.com##+js(set, a, b)"sv, "example.com"sv).is_error());
    EXPECT(append_picked_cosmetic_filter(""sv, "example.com##.a##.b"sv, "example.com"sv).is_error());
    EXPECT(append_picked_cosmetic_filter(""sv, "example.com##^script"sv, "example.com"sv).is_error());
    EXPECT(append_picked_cosmetic_filter(""sv, "example.com##.a { color: red }"sv, "example.com"sv).is_error());
    EXPECT(append_picked_cosmetic_filter(""sv, "example.com#@#.a"sv, "example.com"sv).is_error());
    EXPECT(append_picked_cosmetic_filter(""sv, "example.com##   "sv, "example.com"sv).is_error());
    EXPECT(append_picked_cosmetic_filter(""sv, "example.com##.a"sv, ""sv).is_error());
}

TEST_CASE(resource_packs_merge_in_order)
{
    auto redirect = R"({"version":1,"resources":[{"name":"empty","kind":{"mime":"application/javascript"},"content":""}]})"sv;
    auto scriptlets = R"({"version":1,"resources":[{"name":"set-constant.js","aliases":["set.js"],"kind":{"mime":"application/javascript"},"content":"ZnVuY3Rpb24gYSgpIHt9","dependencies":[]}]})"sv;
    auto merged = MUST(merge_resource_packs(redirect.bytes(), scriptlets.bytes()));
    auto value = MUST(JsonValue::from_string(StringView { merged.bytes() }));
    EXPECT(value.is_object());
    EXPECT_EQ(value.as_object().get_u64("version"sv), 1u);
    auto resources = value.as_object().get_array("resources"sv);
    EXPECT(resources.has_value());
    EXPECT_EQ(resources->size(), 2u);
    EXPECT_EQ(resources->at(0).as_object().get_string("name"sv), "empty"_string);
    EXPECT_EQ(resources->at(1).as_object().get_string("name"sv), "set-constant.js"_string);
}

TEST_CASE(malformed_resource_packs_do_not_merge)
{
    auto good = R"({"version":1,"resources":[]})"sv;
    EXPECT(merge_resource_packs(good.bytes(), "not json"sv.bytes()).is_error());
    EXPECT(merge_resource_packs(good.bytes(), R"({"version":2,"resources":[]})"sv.bytes()).is_error());
    EXPECT(merge_resource_packs(good.bytes(), R"({"version":1,"resources":[],"extra":true})"sv.bytes()).is_error());
    EXPECT(merge_resource_packs(good.bytes(), R"({"version":1,"resources":{}})"sv.bytes()).is_error());
    EXPECT(merge_resource_packs("[]"sv.bytes(), good.bytes()).is_error());
}
