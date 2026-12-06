/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/StringBuilder.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebView/Customization/UserscriptMetadata.h>

using namespace WebView::Customization;

TEST_CASE(parses_identity_and_common_metadata)
{
    auto result = parse_userscript_metadata(R"#(// ==UserScript==
// @name Example helper
// @name:ja 日本語名
// @description Small authored fixture
// @description:fr Description localisée
// @namespace example.test
// @version 1.2.3
// @license MIT
// @author Test author
// @include https://example.test/public/*
// @match https://example.test/*
// @exclude https://example.test/private/*
// @exclude-match https://example.test/blocked/*
// @run-at document-start
// @noframes
// @grant GM.getValue
// @connect api.example.test
// @updateURL https://example.test/script.meta.js
// @downloadURL https://example.test/script.user.js
// @icon https://example.test/icon.png
// @homepageURL https://example.test/home
// @supportURL https://example.test/help
// ==/UserScript==
)#"sv);

    EXPECT(result.is_valid());
    auto const& metadata = *result.metadata;
    EXPECT_EQ(metadata.name, Optional<String> { "Example helper"_string });
    EXPECT_EQ(metadata.localized_names.size(), 1u);
    EXPECT_EQ(metadata.localized_names[0].locale, "ja"_string);
    EXPECT_EQ(metadata.localized_descriptions.size(), 1u);
    EXPECT_EQ(metadata.localized_descriptions[0].locale, "fr"_string);
    EXPECT_EQ(metadata.description, Optional<String> { "Small authored fixture"_string });
    EXPECT_EQ(metadata.name_space, Optional<String> { "example.test"_string });
    EXPECT_EQ(metadata.version, Optional<String> { "1.2.3"_string });
    EXPECT_EQ(metadata.license, Optional<String> { "MIT"_string });
    EXPECT_EQ(metadata.author, Optional<String> { "Test author"_string });
    EXPECT_EQ(metadata.matches.size(), 1u);
    EXPECT_EQ(metadata.includes.size(), 1u);
    EXPECT_EQ(metadata.excludes.size(), 1u);
    EXPECT_EQ(metadata.exclude_matches.size(), 1u);
    EXPECT_EQ(metadata.run_at, RunAt::DocumentStart);
    EXPECT(metadata.run_at_was_specified);
    EXPECT_EQ(metadata.run_at_default, RunAtDefault::VMStyleDocumentEnd);
    EXPECT(metadata.noframes);
    EXPECT_EQ(metadata.grants.size(), 1u);
    EXPECT_EQ(metadata.connects[0], "api.example.test"_string);
    EXPECT_EQ(metadata.update_url->serialize(), "https://example.test/script.meta.js"_string);
    EXPECT_EQ(metadata.download_url->serialize(), "https://example.test/script.user.js"_string);
    EXPECT_EQ(metadata.icon_url->serialize(), "https://example.test/icon.png"_string);
    EXPECT_EQ(metadata.homepage_url->serialize(), "https://example.test/home"_string);
    EXPECT_EQ(metadata.support_url->serialize(), "https://example.test/help"_string);
}

TEST_CASE(preserves_directive_and_dependency_order)
{
    auto result = parse_userscript_metadata(R"#(// ==UserScript==
// @include https://one.example/*
// @match https://two.example/*
// @require https://cdn.example/first.js
// @resource icon https://cdn.example/icon.png
// @require https://cdn.example/second.js
// @mystery opaque value
// ==/UserScript==
)#"sv);

    EXPECT(result.is_valid());
    auto const& metadata = *result.metadata;
    EXPECT_EQ(metadata.includes[0], "https://one.example/*"_string);
    EXPECT_EQ(metadata.matches[0], "https://two.example/*"_string);
    EXPECT_EQ(metadata.require_urls.size(), 2u);
    EXPECT_EQ(metadata.require_urls[0].serialize(), "https://cdn.example/first.js"_string);
    EXPECT_EQ(metadata.require_urls[1].serialize(), "https://cdn.example/second.js"_string);
    EXPECT_EQ(metadata.resources.size(), 1u);
    EXPECT_EQ(metadata.resources[0].name, "icon"_string);
    EXPECT_EQ(metadata.raw_directives.size(), 6u);
    EXPECT_EQ(result.raw_directives.last().name, "mystery"_string);
    EXPECT_EQ(metadata.unknown_directives.size(), 1u);
    EXPECT_EQ(metadata.unknown_directives[0].line, 7u);
    EXPECT_EQ(result.diagnostics.size(), 1u);
    EXPECT_EQ(result.diagnostics[0].severity, DiagnosticSeverity::Warning);
    EXPECT_EQ(result.diagnostics[0].line, 7u);
}

TEST_CASE(rejects_malformed_blocks_and_conflicting_run_at)
{
    auto missing = parse_userscript_metadata("// not a metadata block"sv);
    EXPECT(!missing.is_valid());
    EXPECT_EQ(missing.diagnostics[0].code, "missing-block"_string);

    auto unterminated = parse_userscript_metadata(R"#(// ==UserScript==
// @name Example
)#"sv);
    EXPECT(!unterminated.is_valid());
    EXPECT_EQ(unterminated.diagnostics.last().code, "unterminated-block"_string);

    auto conflicting = parse_userscript_metadata(R"#(// ==UserScript==
// @run-at document-start
// @run-at document-idle
// ==/UserScript==
)#"sv);
    EXPECT(!conflicting.is_valid());
    EXPECT_EQ(conflicting.raw_directives.size(), 2u);
    EXPECT_EQ(conflicting.diagnostics.last().line, 3u);
}

TEST_CASE(rejects_duplicate_resources_bad_urls_and_grant_none_conflict)
{
    auto duplicate_resource = parse_userscript_metadata(R"#(// ==UserScript==
// @resource icon https://cdn.example/one.png
// @resource icon https://cdn.example/two.png
// ==/UserScript==
)#"sv);
    EXPECT(!duplicate_resource.is_valid());
    EXPECT_EQ(duplicate_resource.diagnostics.last().code, "duplicate-resource"_string);

    auto malformed_url = parse_userscript_metadata(R"#(// ==UserScript==
// @updateURL javascript:alert(1)
// ==/UserScript==
)#"sv);
    EXPECT(!malformed_url.is_valid());
    EXPECT_EQ(malformed_url.diagnostics.last().code, "invalid-url"_string);

    auto conflicting_grants = parse_userscript_metadata(R"#(// ==UserScript==
// @grant none
// @grant GM.getValue
// ==/UserScript==
)#"sv);
    EXPECT(!conflicting_grants.is_valid());
    EXPECT_EQ(conflicting_grants.diagnostics.last().code, "grant-none-conflict"_string);
    EXPECT(conflicting_grants.diagnostics.last().line > 0);
}

TEST_CASE(relative_update_url_requires_an_explicit_base_url)
{
    constexpr auto source = R"#(// ==UserScript==
// @updateURL ../updates/example.meta.js
// ==/UserScript==
)#"sv;
    auto no_base = parse_userscript_metadata(source);
    EXPECT(!no_base.is_valid());

    auto base = URL::Parser::basic_parse("https://scripts.example.test/path/current.user.js"sv);
    VERIFY(base.has_value());
    auto with_base = parse_userscript_metadata(source, base.release_value());
    EXPECT(with_base.is_valid());
    EXPECT_EQ(with_base.metadata->update_url->serialize(), "https://scripts.example.test/updates/example.meta.js"_string);
}

TEST_CASE(defaults_to_explicit_vm_style_document_end_compatibility_choice)
{
    auto result = parse_userscript_metadata(R"#(// ==UserScript==
// @name Example
// ==/UserScript==
)#"sv);
    EXPECT(result.is_valid());
    EXPECT_EQ(result.metadata->run_at, RunAt::DocumentEnd);
    EXPECT_EQ(result.metadata->run_at_default, RunAtDefault::VMStyleDocumentEnd);
    EXPECT(!result.metadata->run_at_was_specified);
}

TEST_CASE(accepts_utf8_bom_and_stops_after_the_first_complete_metadata_block)
{
    auto result = parse_userscript_metadata("\xEF\xBB\xBF// ==UserScript==\n// @name Bom script\n// ==/UserScript==\nconst text = '// ==UserScript==\\n// @match https://body.example/*';"sv);
    EXPECT(result.is_valid());
    EXPECT_EQ(result.metadata->name, Optional<String> { "Bom script"_string });
    EXPECT_EQ(result.raw_directives.size(), 1u);
}

TEST_CASE(rejects_invalid_directive_keys_but_retains_well_formed_unknown_keys)
{
    auto invalid_key = parse_userscript_metadata(R"#(// ==UserScript==
// @1invalid value
// ==/UserScript==
)#"sv);
    EXPECT(!invalid_key.is_valid());
    EXPECT_EQ(invalid_key.raw_directives.size(), 1u);
    EXPECT_EQ(invalid_key.diagnostics.last().code, "invalid-key"_string);
    EXPECT_EQ(invalid_key.diagnostics.last().line, 2u);

    auto valid_unknown = parse_userscript_metadata(R"#(// ==UserScript==
// @vendor:ja opaque value
// ==/UserScript==
)#"sv);
    EXPECT(valid_unknown.is_valid());
    EXPECT_EQ(valid_unknown.metadata->unknown_directives.size(), 1u);
    EXPECT_EQ(valid_unknown.metadata->unknown_directives[0].name, "vendor:ja"_string);
}

TEST_CASE(accepts_block_commented_userscript_with_exact_bounds_and_line_numbers)
{
    constexpr auto header = "/**\r\n * ==UserScript==\r\n * @name Block header\r\n"
                            " * @match https://example.test/*\r\n * @grant none\r\n"
                            " * ==/UserScript==\r\n */"sv;
    auto source = MUST(String::formatted("\xef\xbb\xbf{}\nconsole.log('script body')", header));
    auto result = parse_userscript_metadata(source);
    EXPECT(result.is_valid());
    EXPECT_EQ(result.metadata->name.value(), "Block header"_string);
    EXPECT_EQ(result.metadata->matches[0], "https://example.test/*"_string);
    EXPECT(result.metadata->grants_none);
    EXPECT_EQ(result.raw_directives[0].line, 3u);
    auto range = result.metadata_comment_range.value();
    EXPECT_EQ(source.bytes_as_string_view().substring_view(range.start, range.end - range.start), header);
}

TEST_CASE(rejects_early_block_terminators_and_line_markers_in_ordinary_comments)
{
    EXPECT(!parse_userscript_metadata("/* ==UserScript==\n@name Broken */\n// ==/UserScript==\n"sv).is_valid());
    EXPECT(!parse_userscript_metadata("/* Documentation\n// ==UserScript==\n// @name Fake\n// ==/UserScript==\n*/"sv).is_valid());
    EXPECT(!parse_userscript_metadata("/* ==UserScript==\n@name Broken\n==/UserScript==\n@grant none\n*/"sv).is_valid());
}

TEST_CASE(enforces_source_and_metadata_size_limits_without_discarding_received_directives)
{
    constexpr auto header = "// ==UserScript==\n// @name retained\n// ==/UserScript==\n"sv;
    StringBuilder source_builder;
    source_builder.append(header);
    auto oversized_body = ByteString::repeated('x', 16 * 1024 * 1024);
    source_builder.append(oversized_body);
    auto oversized_source = parse_userscript_metadata(source_builder.string_view());
    EXPECT(!oversized_source.is_valid());
    EXPECT_EQ(oversized_source.raw_directives.size(), 1u);
    EXPECT_EQ(oversized_source.diagnostics[0].code, "source-too-large"_string);

    auto long_directive_value = ByteString::repeated('x', 256 * 1024);
    auto oversized_block_source = ByteString::formatted(
        "// ==UserScript==\n// @name retained\n// @vendor {}\n// ==/UserScript==\n", long_directive_value);
    auto oversized_block = parse_userscript_metadata(oversized_block_source);
    EXPECT(!oversized_block.is_valid());
    EXPECT_EQ(oversized_block.raw_directives.size(), 1u);
    EXPECT_EQ(oversized_block.diagnostics.last().code, "metadata-too-large"_string);
}

TEST_CASE(enforces_maximum_directive_count)
{
    StringBuilder source;
    source.append("// ==UserScript==\n"sv);
    for (size_t i = 0; i < 4097; ++i)
        source.append("// @vendor value\n"sv);
    source.append("// ==/UserScript==\n"sv);

    auto result = parse_userscript_metadata(source.string_view());
    EXPECT(!result.is_valid());
    EXPECT_EQ(result.raw_directives.size(), 4096u);
    EXPECT_EQ(result.diagnostics.last().code, "too-many-directives"_string);
}
