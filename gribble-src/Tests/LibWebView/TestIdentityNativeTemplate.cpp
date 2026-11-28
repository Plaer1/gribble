/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/StringBuilder.h>
#include <LibTest/TestCase.h>
#include <LibWebView/Identity/NativeTemplate.h>

using namespace WebView::Identity;

static String text(StringView value)
{
    return MUST(String::from_utf8(value));
}

static NativeTemplateProperties native_properties()
{
    return {
        .user_agent = text("NativeUA/1"sv),
        .navigator = {
            .app_version = text("5.0 Native"sv),
            .platform = text("Linux x86_64"sv),
            .vendor = text(""sv),
            .product = text("Gecko"sv),
            .oscpu = text("Linux x86_64"sv),
            .product_sub = {},
            .build_id = {},
            .user_agent = {},
            .deleted_properties = {},
        },
    };
}

TEST_CASE(native_template_expands_only_allowlisted_scalar_properties)
{
    auto result = MUST(NativeTemplate::expand("${userAgent} ${platform} ${vendor} ${product} ${appVersion} ${oscpu}"sv, native_properties()));
    EXPECT_EQ(result.mode, NativeTemplateMode::Expanded);
    EXPECT_EQ(result.user_agent, "NativeUA/1 Linux x86_64  Gecko 5.0 Native Linux x86_64"sv);

    auto no_recursion_properties = native_properties();
    no_recursion_properties.navigator.vendor = text("${platform}"sv);
    auto no_recursion = MUST(NativeTemplate::expand("${vendor}"sv, no_recursion_properties));
    EXPECT_EQ(no_recursion.user_agent, "${platform}"sv);
}

TEST_CASE(native_template_preserves_malformed_unclosed_and_empty_markers_literally)
{
    auto result = MUST(NativeTemplate::expand("prefix ${} ${platform"sv, native_properties()));
    EXPECT_EQ(result.user_agent, "prefix ${} ${platform"sv);

    auto no_placeholders = MUST(NativeTemplate::expand("literal $ and ${"sv, native_properties()));
    EXPECT_EQ(no_placeholders.user_agent, "literal $ and ${"sv);
}

TEST_CASE(native_template_unknown_or_computed_placeholders_fail_explicitly)
{
    EXPECT(NativeTemplate::expand("${navigator.platform}"sv, native_properties()).is_error());
    EXPECT(NativeTemplate::expand("${browser.version|ua-parser}"sv, native_properties()).is_error());
    EXPECT(NativeTemplate::expand("${userAgent}"sv, {}).is_error());
}

TEST_CASE(native_template_empty_keyword_is_an_explicit_mode)
{
    auto empty = MUST(NativeTemplate::expand("empty"sv, native_properties()));
    EXPECT_EQ(empty.mode, NativeTemplateMode::Empty);
    EXPECT(empty.user_agent.is_empty());

    auto literal = MUST(NativeTemplate::expand("Empty"sv, native_properties()));
    EXPECT_EQ(literal.mode, NativeTemplateMode::Expanded);
    EXPECT_EQ(literal.user_agent, "Empty"sv);
    auto intentionally_empty_value = MUST(NativeTemplate::expand("${vendor}"sv, native_properties()));
    EXPECT_EQ(intentionally_empty_value.mode, NativeTemplateMode::Expanded);
    EXPECT(intentionally_empty_value.user_agent.is_empty());
}

TEST_CASE(native_template_enforces_placeholder_and_output_budgets)
{
    StringBuilder repeated_placeholder;
    for (size_t i = 0; i <= NativeTemplate::maximum_placeholders; ++i)
        repeated_placeholder.append("${platform}"sv);
    auto too_many_placeholders = MUST(repeated_placeholder.to_string());
    EXPECT(NativeTemplate::expand(too_many_placeholders.bytes_as_string_view(), native_properties()).is_error());

    auto large_properties = native_properties();
    StringBuilder large_value_builder;
    large_value_builder.append_repeated('x', NativeTemplate::maximum_property_bytes);
    large_properties.user_agent = MUST(large_value_builder.to_string());
    StringBuilder expanding_template;
    for (size_t i = 0; i < 17; ++i)
        expanding_template.append("${userAgent}"sv);
    auto output_overflow = MUST(expanding_template.to_string());
    EXPECT(NativeTemplate::expand(output_overflow.bytes_as_string_view(), large_properties).is_error());

    StringBuilder oversized_template;
    oversized_template.append_repeated('x', NativeTemplate::maximum_template_bytes + 1);
    auto template_overflow = MUST(oversized_template.to_string());
    EXPECT(NativeTemplate::expand(template_overflow.bytes_as_string_view(), native_properties()).is_error());
}

TEST_CASE(native_template_rejects_header_controls_in_template_and_properties)
{
    EXPECT(NativeTemplate::expand("bad\r\nvalue"sv, native_properties()).is_error());
    auto invalid_properties = native_properties();
    invalid_properties.user_agent = text("bad\nvalue"sv);
    EXPECT(NativeTemplate::expand("${userAgent}"sv, invalid_properties).is_error());
}
