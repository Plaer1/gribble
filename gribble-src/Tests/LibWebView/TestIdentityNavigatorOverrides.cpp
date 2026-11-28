/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonValue.h>
#include <AK/StringBuilder.h>
#include <LibTest/TestCase.h>
#include <LibWebView/Identity/NavigatorOverrides.h>

using namespace WebView::Identity;

TEST_CASE(navigator_override_parser_map_preserves_supported_scalar_and_delete_semantics)
{
    auto parsed = MUST(NavigatorOverrides::parse(R"json({
        "ExampleUA": {
            "userAgent": "ReplacementUA",
            "appVersion": "empty",
            "platform": "Linux x86_64",
            "vendor": "",
            "productSub": "20030107",
            "buildID": "[delete]",
            "userAgentData": "[delete]"
        }
    })json"sv));
    EXPECT_EQ(parsed.size(), 1u);
    EXPECT_EQ(parsed[0].user_agent, "ExampleUA"sv);
    EXPECT_EQ(parsed[0].overrides.size(), 7u);
    EXPECT_EQ(parsed[0].overrides[0].property, NavigatorOverrideProperty::UserAgent);
    EXPECT_EQ(parsed[0].overrides[0].kind, NavigatorOverrideKind::Value);
    EXPECT_EQ(parsed[0].overrides[0].value, "ReplacementUA"sv);
    EXPECT_EQ(parsed[0].overrides[1].kind, NavigatorOverrideKind::Empty);
    EXPECT_EQ(parsed[0].overrides[3].kind, NavigatorOverrideKind::Value);
    EXPECT(parsed[0].overrides[3].value.is_empty());
    EXPECT_EQ(parsed[0].overrides[5].kind, NavigatorOverrideKind::Delete);
    EXPECT_EQ(parsed[0].overrides[6].property, NavigatorOverrideProperty::UserAgentData);
    EXPECT_EQ(parsed[0].overrides[6].kind, NavigatorOverrideKind::Delete);

    auto serialized = MUST(NavigatorOverrides::serialize(parsed));
    auto round_trip = MUST(NavigatorOverrides::parse(serialized.bytes_as_string_view()));
    EXPECT_EQ(round_trip.size(), parsed.size());
    EXPECT_EQ(round_trip[0].user_agent, parsed[0].user_agent);
    EXPECT_EQ(round_trip[0].overrides.size(), parsed[0].overrides.size());
    for (size_t i = 0; i < parsed[0].overrides.size(); ++i) {
        EXPECT_EQ(round_trip[0].overrides[i].property, parsed[0].overrides[i].property);
        EXPECT_EQ(round_trip[0].overrides[i].kind, parsed[0].overrides[i].kind);
        EXPECT_EQ(round_trip[0].overrides[i].value, parsed[0].overrides[i].value);
    }
}

TEST_CASE(navigator_override_parser_rejects_duplicate_member_keys_including_escaped_equivalents)
{
    EXPECT(NavigatorOverrides::parse(R"json({"UA":{"platform":"one","platform":"two"}})json"sv).is_error());
    EXPECT(NavigatorOverrides::parse(R"json({"UA":{"platform":"one","plat\u0066orm":"two"}})json"sv).is_error());
    EXPECT(NavigatorOverrides::parse(R"json({"UA":{},"UA":{}})json"sv).is_error());
}

TEST_CASE(navigator_override_parser_rejects_unknown_reserved_and_non_scalar_values)
{
    EXPECT(NavigatorOverrides::parse(R"json({"UA":{"navigator.platform":"x"}})json"sv).is_error());
    EXPECT(NavigatorOverrides::parse(R"json({"UA":{"__proto__":"x"}})json"sv).is_error());
    EXPECT(NavigatorOverrides::parse(R"json({"UA":{"constructor":"x"}})json"sv).is_error());
    EXPECT(NavigatorOverrides::parse(R"json({"UA":{"protected":"x"}})json"sv).is_error());
    EXPECT(NavigatorOverrides::parse(R"json({"UA":{"platform":42}})json"sv).is_error());
    EXPECT(NavigatorOverrides::parse(R"json({"UA":{"userAgentData":"not-a-delete-marker"}})json"sv).is_error());
}

TEST_CASE(navigator_override_parser_rejects_invalid_limits_and_controls)
{
    EXPECT(NavigatorOverrides::parse("{"sv).is_error());
    EXPECT(NavigatorOverrides::parse("{\"UA\":{\"platform\":\"bad\\nvalue\"}}"sv).is_error());
    StringBuilder oversized;
    oversized.append_repeated(' ', NavigatorOverrides::maximum_document_bytes + 1);
    auto oversized_json = MUST(oversized.to_string());
    EXPECT(NavigatorOverrides::parse(oversized_json.bytes_as_string_view()).is_error());

    Vector<NavigatorOverrideEntry> duplicate_entries;
    duplicate_entries.append({ .user_agent = "UA"_string, .overrides = {} });
    duplicate_entries.append({ .user_agent = "UA"_string, .overrides = {} });
    EXPECT(NavigatorOverrides::serialize(duplicate_entries).is_error());
}
