/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/StringBuilder.h>
#include <LibTest/TestCase.h>
#include <LibWebCommon/Customization/UserCSSMetadata.h>

using namespace Web::Customization;

static constexpr auto valid_prefix = "body { color: black; }\n/* ==UserStyle==\n"sv;

TEST_CASE(accepts_line_commented_userstyle_with_exact_bounds)
{
    constexpr auto source = "\xef\xbb\xbf  // ==UserStyle==\r\n"
                            "  // @name Alternate header\r\n"
                            "  // @namespace example.test\r\n"
                            "  // @version 1\r\n"
                            "  // @var select vibe \"Vibe\" [\r\n"
                            "  // \"soft*\",\r\n"
                            "  // \"loud\"\r\n"
                            "  // ]\r\n"
                            "  // ==/UserStyle==\r\n"
                            "body { color: red; }"sv;
    auto result = parse_usercss_metadata(source);
    EXPECT(result.is_valid());
    EXPECT_EQ(result.metadata->name.value(), "Alternate header"_string);
    EXPECT_EQ(result.metadata->variables.size(), 1u);
    auto range = result.metadata->metadata_comment_range;
    EXPECT_EQ(range.start, 5u);
    EXPECT(source.substring_view(range.end).starts_with("\nbody"sv));
    EXPECT(is_complete_usercss_metadata_comment(source.substring_view(range.start, range.end - range.start)));
}

TEST_CASE(rejects_line_comment_headers_that_contain_css_or_duplicate_headers)
{
    EXPECT(!parse_usercss_metadata("// ==UserStyle==\nbody { color: red; }\n// ==/UserStyle=="sv).is_valid());
    EXPECT(!parse_usercss_metadata("// ==UserStyle==\n// ==/UserStyle==\n/* ==UserStyle==\n==/UserStyle== */"sv).is_valid());
}
static constexpr auto valid_suffix = "\n==/UserStyle== */\n@-moz-document domain(\"example.test\") { a { color: red } }"sv;

TEST_CASE(parses_required_metadata_preprocessor_and_safe_urls)
{
    auto source = MUST(String::formatted("{}@name Example style\n@namespace example.test\n@version v1.2.3-beta+build.4\n@description \"A Unicode style — résumé\"\n@author Ada\n@license MIT\n@homepageURL https://example.test/home\n@updateURL https://example.test/style.user.css\n@supportURL https://example.test/help\n@preprocessor stylus{}", valid_prefix, valid_suffix));
    auto result = parse_usercss_metadata(source.bytes_as_string_view());
    VERIFY(result.is_valid());
    auto const& metadata = result.metadata.value();
    EXPECT_EQ(metadata.name.value(), "Example style"_string);
    EXPECT_EQ(metadata.name_space.value(), "example.test"_string);
    EXPECT_EQ(metadata.version.value(), "1.2.3-beta+build.4"_string);
    EXPECT_EQ(metadata.description.value(), "A Unicode style — résumé"_string);
    EXPECT_EQ(metadata.preprocessor, UserCSSPreprocessor::Stylus);
    EXPECT(metadata.preprocessor_was_specified);
    EXPECT_EQ(metadata.metadata_comment_range.start, valid_prefix.length() - "/* ==UserStyle==\n"sv.length());
    EXPECT_EQ(source.bytes_as_string_view().substring_view(0, metadata.metadata_comment_range.start).trim_whitespace(), "body { color: black; }"sv);
    EXPECT(source.bytes_as_string_view().substring_view(metadata.metadata_comment_range.end).contains("@-moz-document"sv));
    EXPECT_EQ(metadata.variables.size(), 0u);
}

TEST_CASE(default_preprocessor_is_css_and_unknown_directives_are_retained_as_warnings)
{
    auto source = "/* ==UserStyle==\n@name Example\n@namespace example.test\n@version 1\n@customThing сохраняется\n==/UserStyle== */"sv;
    auto result = parse_usercss_metadata(source);
    VERIFY(result.is_valid());
    EXPECT_EQ(result.metadata->preprocessor, UserCSSPreprocessor::Default);
    EXPECT(!result.metadata->preprocessor_was_specified);
    EXPECT_EQ(result.metadata->unknown_directives.size(), 1u);
    EXPECT_EQ(result.metadata->unknown_directives[0].value, "сохраняется"_string);
    EXPECT_EQ(result.diagnostics.size(), 1u);
    EXPECT_EQ(result.diagnostics[0].severity, UserCSSDiagnosticSeverity::Warning);
}

TEST_CASE(utf8_bom_and_metadata_after_css_preamble_keep_byte_offsets)
{
    auto source = "\xef\xbb\xbf/* preceding CSS */\n/* ==UserStyle==\n@name Café\n@namespace café.example\n@version 2.4\n==/UserStyle== */\nbody { color: blue }"sv;
    auto result = parse_usercss_metadata(source);
    VERIFY(result.is_valid());
    EXPECT_EQ(result.metadata->metadata_comment_range.start, source.find("/* ==UserStyle=="sv).value());
    EXPECT_EQ(source.substring_view(result.metadata->metadata_comment_range.end), "\nbody { color: blue }"sv);
}

TEST_CASE(metadata_marker_must_follow_comment_open_and_quoted_css_is_skipped)
{
    auto source = "a::before { content: \"/* ==UserStyle== @name fake ==/UserStyle== */\"; }\n"
                  "/* An ordinary comment mentioning ==UserStyle== is not metadata. */\n"
                  "/*! \t==uSeRsTyLe==\n@name Real\n@namespace real.example\n@version 1.0\n==/UserStyle== */"sv;
    auto result = parse_usercss_metadata(source);
    VERIFY(result.is_valid());
    EXPECT_EQ(result.metadata->name.value(), "Real"_string);
    EXPECT_EQ(result.metadata->metadata_comment_range.start, source.find("/*!"sv).value());
    EXPECT_EQ(source.substring_view(result.metadata->metadata_comment_range.end), ""sv);
}

TEST_CASE(parses_documented_variable_kinds_and_preserves_declaration_locations)
{
    auto source = "/* ==UserStyle==\n@name Example\n@namespace example.test\n@version 1.0\n@preprocessor default\n@var text fontSize \"Font size\" 16px\n@var color fontColor \"Font color\" #123456\n@var checkbox enabled \"Enabled\" 1\n@var select fontName \"Font name\" [\"Arial\", \"Consolas*\", \"Times New Roman\"]\n@var select background \"Background\" {\n * \"near_black:Near Black\": \"#222\",\n * \"near_white:Near White*\": \"#ddd\"\n * }\n@var number opacity \"Opacity\" [0.5, 0, 1, 0.1]\n@var range imageHeight \"Image height\" [50, 10, 200, 10, \"px\"]\n==/UserStyle== */"sv;
    auto result = parse_usercss_metadata(source);
    VERIFY(result.is_valid());
    auto const& vars = result.metadata->variables;
    EXPECT_EQ(vars.size(), 7u);
    EXPECT_EQ(vars[0].type, UserCSSVariableType::Text);
    EXPECT_EQ(vars[0].default_value, "16px"_string);
    EXPECT_EQ(vars[1].default_value, "#123456"_string);
    EXPECT_EQ(vars[2].default_value, "1"_string);
    EXPECT_EQ(vars[3].options.size(), 3u);
    EXPECT_EQ(vars[3].default_value, "Consolas"_string);
    EXPECT_EQ(vars[4].options.size(), 2u);
    EXPECT_EQ(vars[4].options[1].name, "near_white"_string);
    EXPECT_EQ(vars[4].default_value, "near_white"_string);
    EXPECT_EQ(vars[5].default_value, "0.5"_string);
    EXPECT_EQ(vars[5].minimum.value(), 0.0);
    EXPECT_EQ(vars[5].maximum.value(), 1.0);
    EXPECT_EQ(vars[5].step.value(), 0.1);
    EXPECT_EQ(vars[6].default_value, "50"_string);
    EXPECT_EQ(vars[6].unit.value(), "px"_string);
    EXPECT_EQ(source.substring_view(vars[4].source_range.start, vars[4].source_range.end - vars[4].source_range.start).contains("near_white"sv), true);
}

TEST_CASE(select_strings_support_reference_unicode_and_legacy_quotes)
{
    auto source = "/* ==UserStyle==\n@name Example\n@namespace example.test\n@version 1\n"
                  "@var select mode \"Mode\" [\"caf\\u00e9\", \"emoji\\uD83D\\uDE00*\"]\n"
                  "@var select legacy \"Legacy\" ['one', `two*`]\n"
                  "==/UserStyle== */"sv;
    auto result = parse_usercss_metadata(source);
    VERIFY(result.is_valid());
    EXPECT_EQ(result.metadata->variables[0].options[0].name, "café"_string);
    EXPECT_EQ(result.metadata->variables[0].default_value, "emoji😀"_string);
    EXPECT_EQ(result.metadata->variables[1].options.size(), 2u);
    EXPECT_EQ(result.metadata->variables[1].default_value, "two"_string);
}

TEST_CASE(image_variable_uses_the_bounded_option_metadata_form)
{
    auto source = "/* ==UserStyle==\n@name Image option\n@namespace example.test\n@version 1\n"
                  "@var image logo \"Logo\" {\n"
                  " * \"small:Small\": \"url(\\\"data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGNgYGD4DwABBAEAX+XDSwAAAABJRU5ErkJggg==\\\")\",\n"
                  " * \"large:Large*\": \"url(\\\"data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGNgYGD4DwABBAEAX+XDSwAAAABJRU5ErkJggg==\\\")\"\n"
                  " * }\n==/UserStyle== */"sv;
    auto parsed = parse_usercss_metadata(source);
    EXPECT(parsed.is_valid());
    EXPECT_EQ(parsed.metadata->variables.size(), 1u);
    EXPECT_EQ(parsed.metadata->variables[0].type, UserCSSVariableType::Image);
    EXPECT_EQ(parsed.metadata->variables[0].default_value, "large"sv);
    EXPECT_EQ(parsed.metadata->variables[0].options.size(), 2u);
}

TEST_CASE(missing_or_unterminated_metadata_is_rejected)
{
    EXPECT(!parse_usercss_metadata("a { color: red; }"sv).is_valid());
    EXPECT(!parse_usercss_metadata("/* ==UserStyle==\n@name a\n"sv).is_valid());
    EXPECT(!parse_usercss_metadata("/* ==UserStyle==\n@name a\n*/"sv).is_valid());
    EXPECT(!parse_usercss_metadata("/* ==UserStyle== @name a ==/UserStyle== */ /* ==UserStyle== */"sv).is_valid());
}

TEST_CASE(rejects_invalid_and_duplicate_metadata_fields)
{
    auto missing_version = parse_usercss_metadata("/* ==UserStyle==\n@name X\n@namespace x\n==/UserStyle== */"sv);
    EXPECT(!missing_version.is_valid());
    auto invalid_version = parse_usercss_metadata("/* ==UserStyle==\n@name X\n@namespace x\n@version =1.2\n==/UserStyle== */"sv);
    EXPECT(!invalid_version.is_valid());
    auto duplicate = parse_usercss_metadata("/* ==UserStyle==\n@name X\n@name Y\n@namespace x\n@version 1\n==/UserStyle== */"sv);
    EXPECT(!duplicate.is_valid());
    auto unsupported = parse_usercss_metadata("/* ==UserStyle==\n@name X\n@namespace x\n@version 1\n@preprocessor sass\n==/UserStyle== */"sv);
    EXPECT(!unsupported.is_valid());
}

TEST_CASE(rejects_unsafe_urls_and_duplicate_variable_names)
{
    auto unsafe_url = parse_usercss_metadata("/* ==UserStyle==\n@name X\n@namespace x\n@version 1\n@updateURL javascript:alert(1)\n==/UserStyle== */"sv);
    EXPECT(!unsafe_url.is_valid());
    auto credentials = parse_usercss_metadata("/* ==UserStyle==\n@name X\n@namespace x\n@version 1\n@updateURL https://user:pass@example.test/u.css\n==/UserStyle== */"sv);
    EXPECT(!credentials.is_valid());
    auto duplicates = parse_usercss_metadata("/* ==UserStyle==\n@name X\n@namespace x\n@version 1\n@var text color \"Color\" red\n@var color color \"Again\" red\n==/UserStyle== */"sv);
    EXPECT(!duplicates.is_valid());
}

TEST_CASE(malformed_variables_and_select_options_fail_closed)
{
    auto checkbox = parse_usercss_metadata("/* ==UserStyle==\n@name X\n@namespace x\n@version 1\n@var checkbox check \"Check\" true\n==/UserStyle== */"sv);
    EXPECT(!checkbox.is_valid());
    auto select_no_default = parse_usercss_metadata("/* ==UserStyle==\n@name X\n@namespace x\n@version 1\n@var select mode \"Mode\" []\n==/UserStyle== */"sv);
    EXPECT(!select_no_default.is_valid());
    auto select_multiple_defaults = parse_usercss_metadata("/* ==UserStyle==\n@name X\n@namespace x\n@version 1\n@var select mode \"Mode\" [\"a*\", \"b*\"]\n==/UserStyle== */"sv);
    EXPECT(!select_multiple_defaults.is_valid());
    auto invalid_range = parse_usercss_metadata("/* ==UserStyle==\n@name X\n@namespace x\n@version 1\n@var range amount \"Amount\" [2, 0, 1, 0.3]\n==/UserStyle== */"sv);
    EXPECT(!invalid_range.is_valid());
    auto unterminated_range = parse_usercss_metadata("/* ==UserStyle==\n@name X\n@namespace x\n@version 1\n@var range amount \"Amount\" [2, 0, 4\n==/UserStyle== */"sv);
    EXPECT(!unterminated_range.is_valid());
    auto image_without_options = parse_usercss_metadata("/* ==UserStyle==\n@name X\n@namespace x\n@version 1\n@var image logo \"Logo\" none\n==/UserStyle== */"sv);
    EXPECT(!image_without_options.is_valid());
    auto invalid_color = parse_usercss_metadata("/* ==UserStyle==\n@name X\n@namespace x\n@version 1\n@var color tone \"Tone\" not-a-color\n==/UserStyle== */"sv);
    EXPECT(!invalid_color.is_valid());
}

TEST_CASE(metadata_parser_limits_source_block_directives_options_and_values)
{
    auto huge_source = MUST(String::repeated('x', 16 * 1024 * 1024 + 1));
    EXPECT(!parse_usercss_metadata(huge_source.bytes_as_string_view()).is_valid());

    StringBuilder block;
    block.append("/* ==UserStyle==\n@name X\n@namespace x\n@version 1\n@description "sv);
    block.append(MUST(String::repeated('x', 256 * 1024)));
    block.append("\n==/UserStyle== */"sv);
    EXPECT(!parse_usercss_metadata(block.string_view()).is_valid());

    StringBuilder directives;
    directives.append("/* ==UserStyle==\n@name X\n@namespace x\n@version 1\n"sv);
    for (size_t i = 0; i < 1025; ++i)
        directives.append("@unknown value\n"sv);
    directives.append("==/UserStyle== */"sv);
    EXPECT(!parse_usercss_metadata(directives.string_view()).is_valid());

    auto oversized = MUST(String::repeated('x', 8193));
    auto value = MUST(String::formatted("/* ==UserStyle==\n@name X\n@namespace x\n@version 1\n@var text long \"Long\" {}\n==/UserStyle== */", oversized));
    EXPECT(!parse_usercss_metadata(value.bytes_as_string_view()).is_valid());

    StringBuilder options;
    options.append("/* ==UserStyle==\n@name X\n@namespace x\n@version 1\n@var select choice \"Choice\" ["sv);
    for (size_t i = 0; i < 129; ++i) {
        if (i)
            options.append(", "sv);
        options.appendff("\"option{}\"", i);
    }
    options.append("]\n==/UserStyle== */"sv);
    EXPECT(!parse_usercss_metadata(options.string_view()).is_valid());
}
