/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/StringBuilder.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebCommon/Customization/UserCSSSections.h>

using namespace Web::Customization;

static UserCSSSectionSet parse_sections(StringView source, Optional<SourceRange> metadata_range = {})
{
    return MUST(UserCSSSectionSet::parse(MUST(String::from_utf8(source)), metadata_range));
}

static URL::URL parse_url(StringView source)
{
    return URL::Parser::basic_parse(source).release_value();
}

static StringView section_source(UserCSSSectionSet const& sections, size_t index)
{
    auto const& range = sections.sections()[index].source_range;
    return sections.source().bytes_as_string_view().substring_view(range.start, range.end - range.start);
}

TEST_CASE(global_and_scoped_sections_preserve_exact_source_ranges_and_condition_order)
{
    auto source = "body { color: red; }\n@-moz-document url(\"https://one.example/a\"), domain(\"example.test\") {\n  .one { color: blue; }\n}\n@-moz-document url-prefix(https://two.example/) { .two { color: green; } }\nfooter { color: black; }"sv;
    auto sections = parse_sections(source);
    VERIFY(sections.is_valid());
    EXPECT_EQ(sections.sections().size(), 4u);
    EXPECT_EQ(section_source(sections, 0), "body { color: red; }\n"sv);
    EXPECT_EQ(section_source(sections, 1), "\n  .one { color: blue; }\n"sv);
    EXPECT_EQ(section_source(sections, 2), " .two { color: green; } "sv);
    EXPECT_EQ(section_source(sections, 3), "\nfooter { color: black; }"sv);
    EXPECT(sections.sections()[1].conditions[0].kind == UserCSSSectionConditionKind::Url);
    EXPECT_EQ(sections.sections()[1].conditions[0].value, "https://one.example/a"sv);
    EXPECT(sections.sections()[1].conditions[1].kind == UserCSSSectionConditionKind::Domain);
    EXPECT(sections.sections()[2].conditions[0].kind == UserCSSSectionConditionKind::UrlPrefix);
}

TEST_CASE(document_condition_lists_are_or_matched_with_url_prefix_and_domain_boundaries)
{
    auto sections = parse_sections("@-moz-document url(\"https://one.example/path\"), domain(example.test) { p {} }"sv);
    VERIFY(sections.is_valid());
    EXPECT(MUST(sections.matches_section(0, parse_url("https://one.example/path#fragment"sv))));
    EXPECT(MUST(sections.matches_section(0, parse_url("https://shop.example.test/other"sv))));
    EXPECT(!MUST(sections.matches_section(0, parse_url("https://notexample.test/other"sv))));

    auto prefix = parse_sections("@-moz-document url-prefix(https://prefix.example/path) { p {} }"sv);
    VERIFY(prefix.is_valid());
    EXPECT(MUST(prefix.matches_section(0, parse_url("https://prefix.example/path?query=1"sv))));
    EXPECT(!MUST(prefix.matches_section(0, parse_url("https://prefix.example/elsewhere"sv))));
}

TEST_CASE(strings_comments_and_css_escapes_do_not_create_fake_document_sections)
{
    auto source = R"CSS(
/* @-moz-document url("https://comment.invalid/") { } */
.quoted { content: "@-moz-document url(https://string.invalid/) { }"; }
.escaped { content: "brace } and quote \" @-moz-document"; }
@-moz-document url-prefix("https:\2f \2f escaped.example/") {
    .real { content: "unicode ✓"; }
}
after { color: black; }
)CSS"sv;
    auto sections = parse_sections(source);
    VERIFY(sections.is_valid());
    EXPECT_EQ(sections.sections().size(), 3u);
    EXPECT(sections.sections()[1].conditions[0].value.bytes_as_string_view().starts_with("https://escaped.example/"sv));
    EXPECT(section_source(sections, 0).contains("string.invalid"sv));
    EXPECT(section_source(sections, 2).contains("after {"sv));
}

TEST_CASE(function_arguments_do_not_expose_braces_or_document_markers_to_the_section_scanner)
{
    auto source = R"CSS(.function { content: url("data:text/plain,}@-moz-document url(https://fake.invalid/) {"); }
@-moz-document url(https://real.example/) { .real {} }
)CSS"sv;
    auto sections = parse_sections(source);
    VERIFY(sections.is_valid());
    EXPECT_EQ(sections.sections().size(), 2u);
    EXPECT(sections.sections()[0].conditions.is_empty());
    EXPECT_EQ(sections.sections()[1].conditions[0].value, "https://real.example/"sv);

    auto unclosed = parse_sections(".item { background: image-set(url(data:image/png,x) }"sv);
    EXPECT(!unclosed.is_valid());
    EXPECT(unclosed.sections().is_empty());
    VERIFY(!unclosed.diagnostics().is_empty());
    EXPECT_EQ(unclosed.diagnostics()[0].code, "unclosed-css-function"sv);
}

TEST_CASE(metadata_range_must_be_the_real_complete_userstyle_comment_and_is_excluded)
{
    auto source = "before { color: red; }\n/* ==UserStyle==\n@name Test\n==/UserStyle== */\n@-moz-document domain(example.test) { p {} }\nafter {}"sv;
    auto metadata_start = source.find("/* ==UserStyle=="sv).value();
    auto metadata_close = source.find("*/"sv, metadata_start).value() + 2;
    auto sections = parse_sections(source, SourceRange { metadata_start, metadata_close });
    VERIFY(sections.is_valid());
    EXPECT_EQ(sections.sections().size(), 3u);
    EXPECT_EQ(section_source(sections, 0), "before { color: red; }\n"sv);
    EXPECT(!section_source(sections, 0).contains("UserStyle"sv));
    EXPECT_EQ(section_source(sections, 2), "\nafter {}"sv);

    auto malformed_css = "before {\n/* marker ==UserStyle== and ==/UserStyle== */\n"sv;
    auto fake_start = malformed_css.find("/*"sv).value();
    auto fake_end = malformed_css.find("*/"sv, fake_start).value() + 2;
    auto rejected = parse_sections(malformed_css, SourceRange { fake_start, fake_end });
    EXPECT(!rejected.is_valid());
    EXPECT(rejected.sections().is_empty());
}

TEST_CASE(line_comment_metadata_is_excluded_before_parsing_css_sections)
{
    constexpr auto source = "// ==UserStyle==\n// @name Scoped\n// @namespace test\n// @version 1\n"
                            "// @description A closing brace } belongs to this comment.\n// ==/UserStyle==\n"
                            "@-moz-document domain(example.test) { p { color: red; } }"sv;
    auto metadata = parse_usercss_metadata(source);
    VERIFY(metadata.is_valid());
    auto sections = parse_sections(source, metadata.metadata->metadata_comment_range);
    VERIFY(sections.is_valid());
    EXPECT_EQ(sections.sections().size(), 1u);
    EXPECT(section_source(sections, 0).contains("color: red"sv));
}

TEST_CASE(regex_conditions_compile_once_and_use_full_url_ecmascript_matching)
{
    auto sections = parse_sections(R"CSS(@-moz-document regexp("https://regex\\.example/path/[0-9]+") { p {} })CSS"sv);
    VERIFY(sections.is_valid());
    EXPECT(MUST(sections.matches_section(0, parse_url("https://regex.example/path/42"sv))));
    EXPECT(!MUST(sections.matches_section(0, parse_url("https://regex.example/path/42/tail"sv))));

    auto invalid = parse_sections("@-moz-document regexp(\"[\") { p {} }"sv);
    EXPECT(!invalid.is_valid());
    EXPECT(invalid.sections().is_empty());
    VERIFY(!invalid.diagnostics().is_empty());
    EXPECT_EQ(invalid.diagnostics()[0].code, "invalid-document-regex"sv);
}

TEST_CASE(malformed_and_nested_document_rules_never_become_global_css)
{
    for (auto source : {
             "@-moz-document url(https://example.test/) { @-moz-document domain(nested.test) { p {} } }"sv,
             "@-moz-document unsupported(value) { p {} }"sv,
             "@-moz-document url-prefix(\"unterminated) { p {} }"sv,
             "@-moz-document domain(example.test) { p { color: red; }"sv,
             "@-moz-document url(https://example.test/) { p {"sv,
         }) {
        auto sections = parse_sections(source);
        EXPECT(!sections.is_valid());
        EXPECT(sections.sections().is_empty());
        EXPECT(!sections.diagnostics().is_empty());
    }
}

TEST_CASE(section_limits_bound_source_nesting_and_condition_work)
{
    StringBuilder oversized;
    oversized.append_repeated('a', UserCSSSectionSet::maximum_source_bytes + 1);
    auto too_large = parse_sections(oversized.string_view());
    EXPECT(!too_large.is_valid());
    EXPECT(too_large.source().is_empty());

    StringBuilder maximum_size;
    maximum_size.append_repeated(' ', UserCSSSectionSet::maximum_source_bytes);
    auto bounded = parse_sections(maximum_size.string_view());
    EXPECT(bounded.is_valid());
    EXPECT_EQ(bounded.source().bytes().size(), UserCSSSectionSet::maximum_source_bytes);

    StringBuilder nested;
    nested.append_repeated('{', 65);
    nested.append_repeated('}', 65);
    auto too_deep = parse_sections(nested.string_view());
    EXPECT(!too_deep.is_valid());

    StringBuilder conditions;
    conditions.append("@-moz-document "sv);
    for (size_t i = 0; i < UserCSSSectionSet::maximum_conditions_per_section + 1; ++i) {
        if (i)
            conditions.append(", "sv);
        conditions.append("url(https://example.test/)"sv);
    }
    conditions.append(" { p {} }"sv);
    auto too_many_conditions = parse_sections(conditions.string_view());
    EXPECT(!too_many_conditions.is_valid());
    EXPECT(too_many_conditions.sections().is_empty());

    StringBuilder aggregate_conditions;
    for (size_t section = 0; section < 33; ++section) {
        aggregate_conditions.append("@-moz-document "sv);
        for (size_t condition = 0; condition < UserCSSSectionSet::maximum_conditions_per_section; ++condition) {
            if (condition)
                aggregate_conditions.append(", "sv);
            aggregate_conditions.append("url(https://example.test/)"sv);
        }
        aggregate_conditions.append(" { p {} }\n"sv);
    }
    auto too_many_total_conditions = parse_sections(aggregate_conditions.string_view());
    EXPECT(!too_many_total_conditions.is_valid());
    EXPECT(too_many_total_conditions.sections().is_empty());
}
