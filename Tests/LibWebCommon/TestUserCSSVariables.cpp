/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibTest/TestCase.h>
#include <LibWebCommon/Customization/UserCSSMetadata.h>
#include <LibWebCommon/Customization/UserCSSVariables.h>

using namespace Web::Customization;

static Vector<UserCSSVariable> parse_variables(StringView source)
{
    auto parsed = parse_usercss_metadata(source);
    VERIFY(parsed.is_valid());
    return move(parsed.metadata->variables);
}

static String variable_fixture()
{
    return "/* ==UserStyle==\n"
           "@name Variables\n@namespace example.test\n@version 1\n"
           "@var text size \"Text size\" 16px\n"
           "@var color accent \"Accent\" #123456\n"
           "@var checkbox enabled \"Enabled\" 1\n"
           "@var select font \"Font\" {\n * \"system:System font\": \"Arial, sans-serif\",\n * \"mono:Monospace*\": \"monospace\"\n * }\n"
           "@var number opacity \"Opacity\" [0.5, 0, 1, 0.1]\n"
           "@var range spacing \"Spacing\" [10, 0, 20, 2, \"px\"]\n"
           "==/UserStyle== */"_string;
}

TEST_CASE(usercss_variables_resolve_defaults_select_values_numeric_units_and_css)
{
    auto variables = parse_variables(variable_fixture());
    Vector<UserCSSVariableOverride> overrides {
        { "size"_string, "18px"_string },
        { "accent"_string, "#abcdef"_string },
        { "enabled"_string, "0"_string },
        { "font"_string, "system"_string },
        { "opacity"_string, "0.8"_string },
        { "spacing"_string, "14"_string },
    };
    auto resolved = MUST(resolve_usercss_variable_values(variables, overrides));
    EXPECT_EQ(resolved.variables.size(), 6u);
    EXPECT_EQ(resolved.variables[0].value, "18px"sv);
    EXPECT_EQ(resolved.variables[1].value, "#abcdef"sv);
    EXPECT_EQ(resolved.variables[2].value, "0"sv);
    EXPECT_EQ(resolved.variables[3].value, "Arial, sans-serif"sv);
    EXPECT_EQ(resolved.variables[4].value, "0.8"sv);
    EXPECT_EQ(resolved.variables[5].value, "14px"sv);
    EXPECT(resolved.css_custom_properties.contains("--font: Arial, sans-serif;"sv));
    EXPECT(resolved.css_custom_properties.contains("--spacing: 14px;"sv));
}

TEST_CASE(usercss_variables_use_defaults_and_accept_quoted_separator_as_one_value)
{
    Vector<UserCSSVariable> variables;
    variables.append({
        .type = UserCSSVariableType::Text,
        .name = "content"_string,
        .label = "Content"_string,
        .default_value = "\"a;b\""_string,
        .source_range = {},
    });
    variables.append({
        .type = UserCSSVariableType::Select,
        .name = "mode"_string,
        .label = "Mode"_string,
        .default_value = "compact"_string,
        .options = {
            { "compact"_string, "Compact"_string, "0.8em"_string, true, 1 },
            { "comfortable"_string, "Comfortable"_string, "1.1em"_string, false, 2 },
        },
        .source_range = {},
    });
    auto resolved = MUST(resolve_usercss_variable_values(variables));
    EXPECT_EQ(resolved.variables[0].value, "\"a;b\""sv);
    EXPECT_EQ(resolved.variables[1].value, "0.8em"sv);
}

TEST_CASE(usercss_variables_reject_unknown_duplicate_and_invalid_overrides)
{
    auto variables = parse_variables(variable_fixture());
    Vector<UserCSSVariableOverride> unknown { { "missing"_string, "1"_string } };
    EXPECT(resolve_usercss_variable_values(variables, unknown).is_error());

    Vector<UserCSSVariableOverride> duplicate {
        { "opacity"_string, "0.2"_string },
        { "opacity"_string, "0.4"_string },
    };
    EXPECT(resolve_usercss_variable_values(variables, duplicate).is_error());

    Vector<UserCSSVariableOverride> invalid {
        { "enabled"_string, "true"_string },
    };
    EXPECT(resolve_usercss_variable_values(variables, invalid).is_error());

    Vector<UserCSSVariableOverride> bad_select { { "font"_string, "missing"_string } };
    EXPECT(resolve_usercss_variable_values(variables, bad_select).is_error());

    Vector<UserCSSVariableOverride> out_of_range { { "opacity"_string, "1.2"_string } };
    EXPECT(resolve_usercss_variable_values(variables, out_of_range).is_error());

    Vector<UserCSSVariableOverride> wrong_step { { "spacing"_string, "13"_string } };
    EXPECT(resolve_usercss_variable_values(variables, wrong_step).is_error());
}

TEST_CASE(usercss_variables_reject_css_escape_attempts_and_unsupported_resource_values)
{
    Vector<UserCSSVariable> variable {
        { .type = UserCSSVariableType::Text, .name = "text"_string, .label = "Text"_string, .default_value = "safe"_string, .source_range = {} },
    };
    Vector<UserCSSVariableOverride> injection { { "text"_string, "red; --owned: yes"_string } };
    EXPECT(resolve_usercss_variable_values(variable, injection).is_error());
    Vector<UserCSSVariableOverride> url { { "text"_string, "url(https://example.test/image.png)"_string } };
    EXPECT(resolve_usercss_variable_values(variable, url).is_error());
    Vector<UserCSSVariableOverride> image_set { { "text"_string, "image-set(\"a.png\" 1x)"_string } };
    EXPECT(resolve_usercss_variable_values(variable, image_set).is_error());

    Vector<UserCSSVariable> too_many_options {
        { .type = UserCSSVariableType::Select, .name = "mode"_string, .label = "Mode"_string, .default_value = "ok"_string, .options = { { "ok"_string, "OK"_string, "ok"_string, true, 1 }, { "ok"_string, "Duplicate"_string, "bad"_string, false, 2 } }, .source_range = {} },
    };
    EXPECT(resolve_usercss_variable_values(too_many_options).is_error());
}
