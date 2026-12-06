/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/StringBuilder.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebCommon/Customization/UserCSSSections.h>
#include <LibWebCommon/Customization/UserStyleBundle.h>

using namespace Web::Customization;

static URL::URL parse_url(StringView source)
{
    return URL::Parser::basic_parse(source).release_value();
}

static UserStyleBundleInput style(StringView id, i64 order, StringView source, bool enabled = true, bool approved = true, u32 revision = 1)
{
    return {
        .installation_id = MUST(String::from_utf8(id)),
        .revision = revision,
        .order = order,
        .enabled = enabled,
        .approved = approved,
        .source = MUST(String::from_utf8(source)),
    };
}

TEST_CASE(user_style_bundle_selects_matching_sections_and_preserves_install_order)
{
    auto inputs = Vector<UserStyleBundleInput> {
        style("late"sv, 20, "@-moz-document domain(example.test) { .late { color: blue; } }"sv),
        style("early"sv, 10, "body { color: red; }\n@-moz-document domain(example.test) { .scoped { color: green; } }"sv, true, true, 4),
    };
    auto bundle = MUST(build_user_style_bundle(inputs, parse_url("https://shop.example.test/page"sv)));
    EXPECT_EQ(bundle.styles.size(), 2u);
    EXPECT_EQ(bundle.styles[0].installation_id, "early"sv);
    EXPECT_EQ(bundle.styles[0].revision, 4u);
    EXPECT(bundle.styles[0].css_text.contains("body { color: red; }"sv));
    EXPECT(bundle.styles[0].css_text.contains(".scoped { color: green; }"sv));
    EXPECT_EQ(bundle.styles[1].installation_id, "late"sv);
    EXPECT(bundle.styles[1].css_text.contains(".late { color: blue; }"sv));

    // A concrete frame URL is matched independently; document matching never infers a parent URL.
    auto frame_bundle = MUST(build_user_style_bundle(inputs, parse_url("https://unrelated.test/frame"sv)));
    EXPECT_EQ(frame_bundle.styles.size(), 1u);
    EXPECT_EQ(frame_bundle.styles[0].installation_id, "early"sv);
    EXPECT(frame_bundle.styles[0].css_text.contains("body { color: red; }"sv));
    EXPECT(!frame_bundle.styles[0].css_text.contains(".scoped"sv));
}

TEST_CASE(user_style_bundle_omits_disabled_and_unmatched_styles)
{
    auto inputs = Vector<UserStyleBundleInput> {
        style("disabled"sv, 0, "body { color: black; }"sv, false),
        style("unmatched"sv, 1, "@-moz-document domain(other.test) { p {} }"sv),
    };
    auto bundle = MUST(build_user_style_bundle(inputs, parse_url("https://example.test/"sv)));
    EXPECT(bundle.styles.is_empty());
}

TEST_CASE(user_style_bundle_rejects_unapproved_or_invalid_enabled_style_atomically)
{
    auto unapproved = Vector<UserStyleBundleInput> {
        style("approved"sv, 0, "p { color: green; }"sv),
        style("unapproved"sv, 1, "p { color: red; }"sv, true, false),
    };
    EXPECT(build_user_style_bundle(unapproved, parse_url("https://example.test/"sv)).is_error());

    auto invalid = Vector<UserStyleBundleInput> {
        style("valid"sv, 0, "p { color: green; }"sv),
        style("invalid"sv, 1, "@-moz-document unknown(value) { p {} }"sv),
    };
    EXPECT(build_user_style_bundle(invalid, parse_url("https://example.test/"sv)).is_error());
}

TEST_CASE(user_style_bundle_rejects_duplicate_ids_and_source_limits)
{
    auto duplicate_ids = Vector<UserStyleBundleInput> {
        style("same"sv, 0, "p {}"sv),
        style("same"sv, 1, "q {}"sv),
    };
    EXPECT(build_user_style_bundle(duplicate_ids, parse_url("https://example.test/"sv)).is_error());

    StringBuilder oversized;
    oversized.append_repeated(' ', Web::Customization::UserCSSSectionSet::maximum_source_bytes + 1);
    auto too_large = Vector<UserStyleBundleInput> { style("large"sv, 0, oversized.string_view()) };
    EXPECT(build_user_style_bundle(too_large, parse_url("https://example.test/"sv)).is_error());
}

TEST_CASE(user_style_bundle_returns_owned_chunks_with_source_order_intact)
{
    auto source = "@-moz-document url-prefix(https://example.test/) {\n@import url(first.css);\n.a {}\n}\n@-moz-document domain(example.test) {\n@import url(second.css);\n.b {}\n}"sv;
    auto inputs = Vector<UserStyleBundleInput> { style("style"sv, 0, source) };
    auto bundle = MUST(build_user_style_bundle(inputs, parse_url("https://example.test/page"sv)));
    VERIFY(bundle.styles.size() == 1);
    auto css = bundle.styles[0].css_text.bytes_as_string_view();
    EXPECT(css.find("first.css"sv).value() < css.find("second.css"sv).value());
    EXPECT_EQ(bundle.styles[0].installation_id, "style"sv);
    EXPECT_EQ(bundle.styles[0].revision, 1u);

    inputs[0].source = "body { color: black; }"_string;
    EXPECT(bundle.styles[0].css_text.contains("first.css"sv));
    EXPECT(!bundle.styles[0].css_text.contains("color: black"sv));
}
