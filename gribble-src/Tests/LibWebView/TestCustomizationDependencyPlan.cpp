/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibTest/TestCase.h>
#include <LibWebView/Customization/DependencyPlan.h>
#include <LibWebView/Customization/UserscriptMetadata.h>

using namespace WebView::Customization;

static Metadata parse_metadata(StringView directives)
{
    auto source = MUST(String::formatted("// ==UserScript==\n// @name Dependency plan\n// @namespace tests\n// @version 1\n{}// ==/UserScript==\nvoid 0;\n", directives));
    auto parsed = parse_userscript_metadata(source.bytes_as_string_view());
    VERIFY(parsed.metadata.has_value());
    return parsed.metadata.release_value();
}

TEST_CASE(dependency_plan_preserves_mixed_declaration_order_duplicates_names_and_url_fragments)
{
    auto metadata = parse_metadata(
        "// @require https://cdn.example.test/lib.js?version=1#module\n"
        "// @resource logo https://cdn.example.test/logo.png#dark\n"
        "// @require https://cdn.example.test/lib.js?version=1#module\n"
        "// @resource text https://cdn.example.test/help.txt\n"sv);

    auto plan = build_dependency_plan(metadata);
    EXPECT(plan.valid);
    EXPECT(plan.diagnostics.is_empty());
    EXPECT_EQ(plan.dependencies.size(), 4u);
    EXPECT_EQ(plan.dependencies[0].kind, DependencyKind::Require);
    EXPECT_EQ(plan.dependencies[0].declaration_index, 0u);
    EXPECT_EQ(plan.dependencies[0].url.fragment().value(), "module"sv);
    EXPECT(!plan.dependencies[0].integrity.has_value());
    EXPECT_EQ(plan.dependencies[1].kind, DependencyKind::Resource);
    EXPECT_EQ(plan.dependencies[1].resource_name.value(), "logo"sv);
    EXPECT_EQ(plan.dependencies[1].url.fragment().value(), "dark"sv);
    EXPECT_EQ(plan.dependencies[2].kind, DependencyKind::Require);
    EXPECT_EQ(plan.dependencies[2].url, plan.dependencies[0].url);
    EXPECT_EQ(plan.dependencies[3].resource_name.value(), "text"sv);
}

TEST_CASE(dependency_plan_rejects_credentials_and_ambiguous_extra_require_tokens_atomically)
{
    auto credentialed = parse_metadata("// @require https://user:secret@cdn.example.test/lib.js\n"sv);
    auto credentialed_plan = build_dependency_plan(credentialed);
    EXPECT(!credentialed_plan.valid);
    EXPECT(credentialed_plan.dependencies.is_empty());
    EXPECT(credentialed_plan.diagnostics.contains([](auto const& diagnostic) { return diagnostic.code == "unsafe-dependency-url"sv; }));

    auto ambiguous = parse_metadata("// @require https://cdn.example.test/lib.js integrity=sha256-abc\n"sv);
    auto ambiguous_plan = build_dependency_plan(ambiguous);
    EXPECT(!ambiguous_plan.valid);
    EXPECT(ambiguous_plan.dependencies.is_empty());
    EXPECT(ambiguous_plan.diagnostics.contains([](auto const& diagnostic) { return diagnostic.code == "ambiguous-require"sv; }));
}

TEST_CASE(dependency_plan_enforces_count_and_aggregate_byte_quotas)
{
    StringBuilder too_many_directives;
    for (size_t i = 0; i < 257; ++i)
        too_many_directives.appendff("// @require https://cdn.example.test/{}/lib.js\n", i);
    auto too_many = parse_metadata(too_many_directives.string_view());
    auto too_many_plan = build_dependency_plan(too_many);
    EXPECT(!too_many_plan.valid);
    EXPECT(too_many_plan.dependencies.is_empty());
    EXPECT(too_many_plan.diagnostics.contains([](auto const& diagnostic) { return diagnostic.code == "too-many-dependencies"sv; }));

    StringBuilder large_urls;
    for (size_t i = 0; i < 10; ++i) {
        large_urls.append("// @require https://cdn.example.test/"sv);
        large_urls.append_repeated('a', 7000);
        large_urls.appendff("/{}\n", i);
    }
    auto too_large = parse_metadata(large_urls.string_view());
    auto too_large_plan = build_dependency_plan(too_large);
    EXPECT(!too_large_plan.valid);
    EXPECT(too_large_plan.dependencies.is_empty());
    EXPECT(too_large_plan.diagnostics.contains([](auto const& diagnostic) { return diagnostic.code == "dependency-metadata-too-large"sv || diagnostic.code == "dependency-url-too-large"sv; }));

    StringBuilder oversized_url;
    oversized_url.append("// @require https://cdn.example.test/"sv);
    oversized_url.append_repeated('b', 8 * 1024);
    oversized_url.append(".js\n"sv);
    auto oversized_metadata = parse_metadata(oversized_url.string_view());
    auto oversized_plan = build_dependency_plan(oversized_metadata);
    EXPECT(!oversized_plan.valid);
    EXPECT(oversized_plan.dependencies.is_empty());
    EXPECT(oversized_plan.diagnostics.contains([](auto const& diagnostic) { return diagnostic.code == "dependency-url-too-large"sv; }));
}

TEST_CASE(dependency_plan_rejects_inconsistent_preparsed_metadata)
{
    auto metadata = parse_metadata("// @resource logo https://cdn.example.test/logo.png\n"sv);
    metadata.resources.clear();
    auto plan = build_dependency_plan(metadata);
    EXPECT(!plan.valid);
    EXPECT(plan.dependencies.is_empty());
    EXPECT(plan.diagnostics.contains([](auto const& diagnostic) { return diagnostic.code == "resource-metadata-mismatch"sv; }));
}

TEST_CASE(dependency_plan_rejects_oversized_resource_names)
{
    StringBuilder directives;
    directives.append("// @resource "sv);
    directives.append_repeated('r', 1025);
    directives.append(" https://cdn.example.test/icon.png\n"sv);
    auto metadata = parse_metadata(directives.string_view());
    auto plan = build_dependency_plan(metadata);
    EXPECT(!plan.valid);
    EXPECT(plan.dependencies.is_empty());
    EXPECT(plan.diagnostics.contains([](auto const& diagnostic) { return diagnostic.code == "resource-name-too-large"sv; }));
}
