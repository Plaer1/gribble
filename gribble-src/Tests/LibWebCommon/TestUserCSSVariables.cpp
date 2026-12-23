/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibTest/TestCase.h>
#include <LibWebCommon/Customization/UserCSSMetadata.h>
#include <LibWebCommon/Customization/UserCSSSections.h>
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

TEST_CASE(usercss_dropdown_is_the_stylus_option_backed_select_alias)
{
    auto source = "/* ==UserStyle==\n"
                  "@name Dropdown compatibility\n@namespace example.test\n@version 1\n"
                  "@var dropdown density \"Density\" {\n"
                  " * \"compact:Compact\": \"0.8em\",\n"
                  " * \"comfortable:Comfortable*\": \"1.1em\"\n"
                  " * }\n"
                  "==/UserStyle== */"sv;
    auto parsed = parse_usercss_metadata(source);
    EXPECT(parsed.is_valid());
    EXPECT_EQ(parsed.metadata->variables.size(), 1u);
    auto const& variable = parsed.metadata->variables[0];
    EXPECT_EQ(variable.type, UserCSSVariableType::Select);
    EXPECT_EQ(variable.default_value, "comfortable"sv);
    EXPECT_EQ(variable.options.size(), 2u);

    Vector<UserCSSVariableOverride> overrides { { "density"_string, "compact"_string } };
    auto resolved = MUST(resolve_usercss_variable_values(parsed.metadata->variables, overrides));
    EXPECT_EQ(resolved.variables.size(), 1u);
    EXPECT_EQ(resolved.variables[0].value, "0.8em"sv);
    EXPECT(resolved.css_custom_properties.contains("--density: 0.8em;"sv));
}

TEST_CASE(usercss_image_options_resolve_only_safe_png_components)
{
    auto source = "/* ==UserStyle==\n@name Image variable\n@namespace example.test\n@version 1\n"
                  "@var image logo \"Logo\" {\n"
                  " * \"first:First\": \"url(\\\"data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGP4z8DwHwAFAAH/iZk9HQAAAABJRU5ErkJggg==\\\")\",\n"
                  " * \"second:Second*\": \"url(\\\"data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGNgYGD4DwABBAEAX+XDSwAAAABJRU5ErkJggg==\\\")\"\n"
                  " * }\n==/UserStyle== */"sv;
    auto parsed = parse_usercss_metadata(source);
    VERIFY(parsed.is_valid());
    auto resolved = MUST(resolve_usercss_variable_values(parsed.metadata->variables));
    EXPECT_EQ(resolved.variables[0].value, "url(\"data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGNgYGD4DwABBAEAX+XDSwAAAABJRU5ErkJggg==\")"sv);
    EXPECT(resolved.css_custom_properties.contains("--logo: url(\"data:image/png;base64,"sv));
    Vector<UserCSSVariableOverride> selected_override { { "logo"_string, "first"_string } };
    EXPECT(MUST(resolve_usercss_variable_values(parsed.metadata->variables, selected_override)).variables[0].value != resolved.variables[0].value);

    Vector<UserCSSVariable> image_variable {
        { .type = UserCSSVariableType::Image, .name = "logo"_string, .label = "Logo"_string, .default_value = "safe"_string,
            .options = { { "safe"_string, "Safe"_string, "url(\"data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGNgYGD4DwABBAEAX+XDSwAAAABJRU5ErkJggg==\")"_string, true, 1 } }, .source_range = {} },
    };
    for (auto unsafe : {
             "url(https://example.test/image.png)"sv,
             "url(\"data:image/svg+xml,%3Csvg%3E\")"sv,
             "url(\"data:image/png;base64,AAAA\")"sv,
             "url(\"data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGNgYGD4DwABBAEAX+XDSwAAAABJRU5ErkJggg==\"); color: red"sv,
         }) {
        image_variable[0].options[0].value = MUST(String::from_utf8(unsafe));
        EXPECT(resolve_usercss_variable_values(image_variable).is_error());
    }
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
    Vector<UserCSSVariableOverride> escaped_url { { "text"_string, "u\\72l(https://example.test/image.png)"_string } };
    EXPECT(resolve_usercss_variable_values(variable, escaped_url).is_error());
    Vector<UserCSSVariableOverride> image_set { { "text"_string, "image-set(\"a.png\" 1x)"_string } };
    EXPECT(resolve_usercss_variable_values(variable, image_set).is_error());

    Vector<UserCSSVariable> too_many_options {
        { .type = UserCSSVariableType::Select, .name = "mode"_string, .label = "Mode"_string, .default_value = "ok"_string, .options = { { "ok"_string, "OK"_string, "ok"_string, true, 1 }, { "ok"_string, "Duplicate"_string, "bad"_string, false, 2 } }, .source_range = {} },
    };
    EXPECT(resolve_usercss_variable_values(too_many_options).is_error());
}

TEST_CASE(usercss_uso_preprocessing_resolves_snippets_selects_colors_and_cycles)
{
    auto source = R"(/* ==UserStyle==
@name USO preprocessing
@namespace example.test
@version 1
@preprocessor uso
@var text rule "Rule" "color: red;"
@var select wrapper "Wrapper" {
 * "first:First*": ".probe { /*[[rule]]*\/ }"
 * }
@var color accent "Accent" #123456
@var color faded "Faded" #345678
@var text accent-rgb "Explicit RGB" explicit-rgb
@var text literal "Literal" "x/*[[b]]*\/"
@var select a "Cycle A" {
 * "chosen:Chosen*": "x/*[[b]]*\/"
 * }
@var select b "Cycle B" {
 * "chosen:Chosen*": "y/*[[a]]*\/"
 * }
@var number opacity "Opacity" [0.5, 0, 1, 0.1]
@var range spacing "Spacing" [14, 0, 20, 2, "px"]
@var checkbox enabled "Enabled" 1
==/UserStyle== */
/*[[wrapper]]*/
.rgb-fallback { color: /*[[faded-rgb]]*/; }
.rgb-explicit { content: "/*[[accent-rgb]]*/"; }
.rgb-explicit-suffix { content: "/*[[accent-rgb]]*/ab"; }
.alpha { color: /*[[accent]]*/80; }
.cycle { content: "/*[[a]]*/"; }
.literal { content: "/*[[literal]]*/"; }
.unknown { content: "/*[[Missing]]*/"; }
.unknown-suffix { content: "/*[[Missing]]*/ab"; }
.case-sensitive { content: "/*[[Rule]]*/"; }
.typed { opacity: /*[[opacity]]*/; padding-left: /*[[spacing]]*/; content: "/*[[enabled]]*/"; }
)"sv;

    auto cooked = MUST(preprocess_usercss_uso(source));
    EXPECT(!cooked.contains("==UserStyle=="sv));
    EXPECT(cooked.contains(".probe { color: red; }"sv));
    EXPECT(cooked.contains(".rgb-fallback { color: 52, 86, 120; }"sv));
    EXPECT(cooked.contains(".rgb-explicit { content: \"explicit-rgb\"; }"sv));
    EXPECT(cooked.contains(".rgb-explicit-suffix { content: \"explicit-rgb\"; }"sv));
    EXPECT(cooked.contains(".alpha { color: #12345680; }"sv));
    EXPECT(cooked.contains(".cycle { content: \"xy\"; }"sv));
    EXPECT(cooked.contains(".literal { content: \"x/*[[b]]*/\"; }"sv));
    EXPECT(cooked.contains(".unknown { content: \"/*[[Missing]]*/\"; }"sv));
    EXPECT(cooked.contains(".unknown-suffix { content: \"/*[[Missing]]*/ab\"; }"sv));
    EXPECT(cooked.contains(".case-sensitive { content: \"/*[[Rule]]*/\"; }"sv));
    EXPECT(cooked.contains(".typed { opacity: 0.5; padding-left: 14px; content: \"1\"; }"sv));

    Vector<UserCSSVariableOverride> translucent_color { { "accent"_string, "#000aff22"_string } };
    auto recolored = MUST(preprocess_usercss_uso(source, translucent_color));
    EXPECT(recolored.contains(".alpha { color: #000aff80; }"sv));

    auto ambiguous_rgb_alpha_source = MUST(MUST(String::from_utf8(source)).replace(".rgb-fallback { color: /*[[faded-rgb]]*/; }"sv, ".rgb-fallback { color: /*[[faded-rgb]]*/80; }"sv, ReplaceMode::FirstOnly));
    EXPECT(preprocess_usercss_uso(ambiguous_rgb_alpha_source).is_error());
    Vector<UserCSSVariableOverride> invalid_color { { "accent"_string, "not-a-color"_string } };
    EXPECT(preprocess_usercss_uso(source, invalid_color).is_error());
    Vector<UserCSSVariableOverride> invalid_number { { "opacity"_string, "1.2"_string } };
    EXPECT(preprocess_usercss_uso(source, invalid_number).is_error());
    Vector<UserCSSVariableOverride> invalid_checkbox { { "enabled"_string, "true"_string } };
    EXPECT(preprocess_usercss_uso(source, invalid_checkbox).is_error());

    auto parsed = parse_usercss_metadata(source);
    VERIFY(parsed.is_valid());
    EXPECT(resolve_usercss_variable_values(parsed.metadata->variables).is_error());
}

TEST_CASE(usercss_uso_preprocessing_rejects_invalid_values_and_final_policy_bypasses)
{
    auto source = R"(/* ==UserStyle==
@name USO policy
@namespace example.test
@version 1
@preprocessor uso
@var text snippet "Snippet" "color: red;"
@var select choice "Choice" {
 * "safe:Safe*": "safe"
 * }
==/UserStyle== */
.probe { /*[[snippet]]*/ }
)"sv;
    auto parsed = parse_usercss_metadata(source);
    VERIFY(parsed.is_valid());

    Vector<UserCSSVariableOverride> unknown { { "missing"_string, "value"_string } };
    EXPECT(preprocess_usercss_uso(source, unknown).is_error());
    Vector<UserCSSVariableOverride> invalid_select { { "choice"_string, "absent"_string } };
    EXPECT(preprocess_usercss_uso(source, invalid_select).is_error());

    for (auto unsafe_snippet : {
             "background: url(https://example.test/remote.png);"sv,
             "@import url(https://example.test/remote.css);"sv,
             "color: var(--page-controlled);"sv,
         }) {
        Vector<UserCSSVariableOverride> unsafe { { "snippet"_string, MUST(String::from_utf8(unsafe_snippet)) } };
        EXPECT(preprocess_usercss_uso(source, unsafe).is_error());
    }

    auto invalid_sections = MUST(MUST(String::from_utf8(source)).replace(".probe { /*[[snippet]]*/ }"sv, "@-moz-document domain(\"example.test\") { /*[[snippet]]*/"sv, ReplaceMode::FirstOnly));
    EXPECT(preprocess_usercss_uso(invalid_sections).is_error());
    EXPECT(preprocess_usercss_uso("/* ==UserStyle==\n@name Not USO\n@namespace example.test\n@version 1\n==/UserStyle== */\nbody { color: red; }"sv).is_error());
}

TEST_CASE(usercss_uso_preprocessing_enforces_source_output_work_and_cache_bounds)
{
    auto header = "/* ==UserStyle==\n@name USO bounds\n@namespace example.test\n@version 1\n@preprocessor uso\n"_string;
    auto source_prefix = "==/UserStyle== */\n"_string;
    StringBuilder large_source;
    large_source.append(header);
    large_source.append("@var text large \"Large\" \""sv);
    for (size_t i = 0; i < 4096; ++i)
        large_source.append('x');
    large_source.append("\"\n"sv);
    large_source.append(source_prefix);
    for (size_t i = 0; i < 513; ++i)
        large_source.append("/*[[large]]*/"sv);
    auto over_output = MUST(large_source.to_string());
    VERIFY(parse_usercss_metadata(over_output).is_valid());
    auto output_result = preprocess_usercss_uso(over_output);
    VERIFY(output_result.is_error());
    EXPECT_EQ(output_result.error().string_literal(), "USO output exceeds 2 MiB"sv);

    StringBuilder too_many_tokens;
    too_many_tokens.append("/* ==UserStyle==\n@name USO tokens\n@namespace example.test\n@version 1\n@preprocessor uso\n==/UserStyle== */\n"sv);
    for (size_t i = 0; i < 65'537; ++i)
        too_many_tokens.append("/*[[unknown]]*/"sv);
    auto over_work = MUST(too_many_tokens.to_string());
    VERIFY(parse_usercss_metadata(over_work).is_valid());
    auto work_result = preprocess_usercss_uso(over_work);
    VERIFY(work_result.is_error());
    EXPECT_EQ(work_result.error().string_literal(), "USO placeholder work exceeds 65,536 tokens"sv);

    StringBuilder malformed_openers;
    malformed_openers.append("/* ==UserStyle==\n@name USO malformed openers\n@namespace example.test\n@version 1\n@preprocessor uso\n==/UserStyle== */\n"sv);
    for (size_t i = 0; i < 65'537; ++i)
        malformed_openers.append("/*[["sv);
    malformed_openers.append("*/"sv);
    auto over_malformed_work = MUST(malformed_openers.to_string());
    VERIFY(parse_usercss_metadata(over_malformed_work).is_valid());
    auto malformed_work_result = preprocess_usercss_uso(over_malformed_work);
    VERIFY(malformed_work_result.is_error());
    EXPECT_EQ(malformed_work_result.error().string_literal(), "USO placeholder work exceeds 65,536 tokens"sv);

    StringBuilder exponential;
    exponential.append(header);
    exponential.append("@var select v0 \"Base\" { \"base:Base*\": \""sv);
    for (size_t i = 0; i < 4096; ++i)
        exponential.append('x');
    exponential.append("\" }\n"sv);
    for (size_t i = 1; i <= 11; ++i) {
        exponential.appendff("@var select v{} \"Value {}\" {{ \"value:Value*\": \"", i, i);
        exponential.appendff("/*[[v{}]]*\\/", i - 1);
        exponential.appendff("/*[[v{}]]*\\/", i - 1);
        exponential.append("\" }\n"sv);
    }
    exponential.append(source_prefix);
    exponential.append("/*[[v11]]*/"sv);
    auto over_cache = MUST(exponential.to_string());
    auto cache_metadata = parse_usercss_metadata(over_cache);
    VERIFY(cache_metadata.is_valid());
    Optional<StringView> v11_option_value;
    for (auto const& variable : cache_metadata.metadata->variables) {
        if (variable.name == "v11"sv) {
            VERIFY(variable.options.size() == 1);
            v11_option_value = variable.options[0].value;
        }
    }
    VERIFY(v11_option_value.has_value());
    EXPECT_EQ(*v11_option_value, "/*[[v10]]*//*[[v10]]*/"sv);
    auto cache_result = preprocess_usercss_uso(over_cache);
    VERIFY(cache_result.is_error());
    EXPECT_EQ(cache_result.error().string_literal(), "USO expanded variable cache exceeds 8 MiB"sv);

    StringBuilder over_source;
    for (size_t i = 0; i <= UserCSSSectionSet::maximum_source_bytes; ++i)
        over_source.append('x');
    auto too_large_source = MUST(over_source.to_string());
    EXPECT(preprocess_usercss_uso(too_large_source).is_error());
}
