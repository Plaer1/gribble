/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/StdLibExtras.h>
#include <LibTest/TestCase.h>
#include <LibWebView/ContentBlockingCatalog.h>

using namespace WebView;

static ContentBlockingCatalog parse_catalog(StringView brave, StringView ublock)
{
    return MUST(ContentBlockingCatalog::from_upstream_json(brave, ublock));
}

static ContentBlockingCatalogEntry const& find_entry(ContentBlockingCatalog const& catalog, StringView title)
{
    auto entry = catalog.entries().find_if([&](auto const& candidate) { return any_of(candidate.provenance, [&](auto const& provenance) { return provenance.display_name == title; }); });
    VERIFY(entry != catalog.entries().end());
    return *entry;
}

TEST_CASE(ublock_mirrors_are_one_logical_subscription)
{
    auto catalog = parse_catalog(
        "[]"sv,
        R"JSON({
            "easylist": {
                "content": "filters",
                "group": "ads",
                "title": "EasyList",
                "preferred": true,
                "contentURL": [
                    "https://filters.example/list.txt",
                    "https://mirror.example/list.txt",
                    "assets/thirdparties/easylist/list.txt"
                ]
            },
            "assets.json": { "content": "internal", "contentURL": ["https://assets.example/assets.json"] }
        })JSON"sv);

    EXPECT_EQ(catalog.entries().size(), 1u);
    auto const& entry = find_entry(catalog, "EasyList"sv);
    EXPECT_EQ(entry.mirrors.size(), 1u);
    EXPECT_EQ(entry.provenance.size(), 1u);
    EXPECT(entry.recommended_by_upstream);
    EXPECT(!entry.enabled_by_default);
    EXPECT_EQ(entry.trust_tier, ContentBlockingTrustTier::Ordinary);
    EXPECT_EQ(entry.provenance[0].source_id, "easylist"sv);
    EXPECT(!entry.provenance[0].license.has_value());
    EXPECT(entry.provenance[0].preferred_by_upstream);
    EXPECT(any_of(catalog.diagnostics(), [](auto const& diagnostic) { return diagnostic.kind == ContentBlockingCatalogDiagnosticKind::UnsupportedAsset; }));
    EXPECT(any_of(catalog.diagnostics(), [](auto const& diagnostic) { return diagnostic.kind == ContentBlockingCatalogDiagnosticKind::InvalidUrl; }));
}

TEST_CASE(brave_and_ublock_mirror_overlap_preserves_provenance)
{
    auto catalog = parse_catalog(
        R"JSON([{
            "uuid": "brave-list-1",
            "title": "Brave Ad Filters",
            "default_enabled": true,
            "sources": [{ "url": "https://lists.example/filter.txt", "format": "Standard" }]
        }])JSON"sv,
        R"JSON({
            "thirdparty-list": {
                "content": "filters",
                "group": "ads",
                "title": "Community Ad Filters",
                "contentURL": ["https://mirror.example/filter.txt", "https://lists.example/filter.txt"]
            }
        })JSON"sv);

    EXPECT_EQ(catalog.entries().size(), 1u);
    auto const& entry = catalog.entries()[0];
    EXPECT_EQ(entry.provenance.size(), 2u);
    EXPECT(entry.recommended_by_upstream);
    EXPECT(!entry.enabled_by_default);
    EXPECT_EQ(entry.provenance[0].ecosystem, ContentBlockingEcosystem::Brave);
    EXPECT_EQ(entry.provenance[0].upstream_default_enabled.value(), true);
    EXPECT_EQ(entry.provenance[1].ecosystem, ContentBlockingEcosystem::UBlockOrigin);
    EXPECT_EQ(entry.mirrors.size(), 1u);
}

TEST_CASE(reviewed_easylist_distribution_merges_without_guessing_by_title)
{
    auto catalog = parse_catalog(
        R"JSON([{
            "uuid": "brave-easylist", "title": "EasyList",
            "sources": [{ "url": "https://easylist.to/easylist/easylist.txt", "format": "Standard" }]
        }])JSON"sv,
        R"JSON({
            "easylist": {
                "content": "filters", "title": "EasyList",
                "contentURL": "https://ublockorigin.github.io/uAssets/thirdparties/easylist.txt",
                "cdnURLs": ["https://ublockorigin.pages.dev/thirdparties/easylist.txt"]
            },
            "another-list": {
                "content": "filters", "title": "EasyList",
                "supportURL": "https://easylist.to/",
                "contentURL": "https://unrelated.example/list.txt"
            }
        })JSON"sv);
    EXPECT_EQ(catalog.entries().size(), 2u);
    auto merged = catalog.entries().find_if([](auto const& entry) { return entry.provenance.size() == 2; });
    VERIFY(merged != catalog.entries().end());
    EXPECT_EQ(merged->mirrors.size(), 2u);
    EXPECT_EQ(merged->provenance[1].urls.size(), 2u);
    EXPECT(!any_of(merged->provenance[1].urls, [](auto const& url) {
        return url.serialize() == "https://easylist.to/easylist/easylist.txt"sv;
    }));

    auto unverified = parse_catalog(
        R"JSON([{
            "uuid": "brave-easylist", "title": "EasyList",
            "sources": [{ "url": "https://easylist.to/easylist/easylist.txt", "format": "Standard" }]
        }])JSON"sv,
        R"JSON({"easylist": {
            "content": "filters", "title": "EasyList",
            "contentURL": "https://ublockorigin.github.io/uAssets/thirdparties/easylist.txt?variant=custom"
        }})JSON"sv);
    EXPECT_EQ(unverified.entries().size(), 2u);
}

TEST_CASE(missing_fields_and_duplicate_upstream_ids_are_diagnosed)
{
    auto catalog = parse_catalog(
        R"JSON([
            { "uuid": "duplicate-id", "title": "First", "sources": [{ "url": "https://first.example/list.txt", "format": "Standard" }] },
            { "uuid": "duplicate-id", "title": "Second", "sources": [{ "url": "https://second.example/list.txt", "format": "Standard" }] },
            { "uuid": "missing-sources", "title": "Missing sources" }
        ])JSON"sv,
        R"JSON({
            "missing-title": { "content": "filters", "contentURL": "https://list.example/filter.txt" }
        })JSON"sv);

    EXPECT_EQ(catalog.entries().size(), 1u);
    EXPECT(any_of(catalog.diagnostics(), [](auto const& diagnostic) { return diagnostic.kind == ContentBlockingCatalogDiagnosticKind::DuplicateId; }));
    EXPECT(any_of(catalog.diagnostics(), [](auto const& diagnostic) { return diagnostic.kind == ContentBlockingCatalogDiagnosticKind::MissingField; }));
}

TEST_CASE(url_canonicalization_removes_fragments_and_default_ports_only)
{
    auto catalog = parse_catalog(
        R"JSON([{
            "uuid": "canonical-test",
            "title": "Canonical source",
            "sources": [{ "url": "http://LISTS.example:80/path/list.txt?channel=one#section", "format": "Standard" }]
        }])JSON"sv,
        R"JSON({
            "same": { "content": "filters", "title": "Same", "contentURL": "http://lists.example/path/list.txt?channel=one#other" },
            "different-query": { "content": "filters", "title": "Different query", "contentURL": "http://lists.example/path/list.txt?channel=two" },
            "different-scheme": { "content": "filters", "title": "Different scheme", "contentURL": "https://lists.example/path/list.txt?channel=one" },
            "different-port": { "content": "filters", "title": "Different port", "contentURL": "http://lists.example:8080/path/list.txt?channel=one" }
        })JSON"sv);

    EXPECT_EQ(catalog.entries().size(), 4u);
    auto const& merged = find_entry(catalog, "Canonical source"sv);
    EXPECT_EQ(merged.provenance.size(), 2u);
    EXPECT_EQ(merged.url.serialize(), "http://lists.example/path/list.txt?channel=one"sv);
    EXPECT_EQ(find_entry(catalog, "Different port"sv).url.serialize(), "http://lists.example:8080/path/list.txt?channel=one"sv);
}

TEST_CASE(cdn_urls_are_full_list_mirrors_but_patch_urls_are_not)
{
    auto catalog = parse_catalog("[]"sv, R"JSON({
        "mirrors": {
            "content": "filters",
            "title": "Mirrored list",
            "contentURL": "http://origin.example/list.txt",
            "cdnURLs": ["https://cdn.example/list.txt", "http://backup.example/list.txt"],
            "patchURLs": ["https://patch.example/directory/"]
        }
    })JSON"sv);

    EXPECT_EQ(catalog.entries().size(), 1u);
    auto const& entry = catalog.entries()[0];
    EXPECT_EQ(entry.url.serialize(), "https://cdn.example/list.txt"sv);
    EXPECT_EQ(entry.mirrors.size(), 2u);
    EXPECT_EQ(entry.stable_id, "url:http://backup.example/list.txt"sv);
    EXPECT(!any_of(entry.mirrors, [](auto const& mirror) { return mirror.serialize() == "https://patch.example/directory/"sv; }));
}

TEST_CASE(invalid_credentials_urls_and_unsupported_formats_are_diagnosed)
{
    auto catalog = parse_catalog(
        R"JSON([{
            "uuid": "invalid-record",
            "title": "Invalid candidates",
            "sources": [
                { "url": "https://user:secret@lists.example/list.txt", "format": "Standard" },
                { "url": "ftp://lists.example/list.txt", "format": "Standard" },
                { "url": "https://lists.example/unsupported.txt", "format": "Custom" }
            ]
        }])JSON"sv,
        R"JSON({
            "credentialed": { "content": "filters", "title": "Credentialed", "contentURL": "https://user:secret@list.example/filter.txt" },
            "local-only": { "content": "filters", "title": "Local only", "contentURL": ["assets/local/list.txt"] }
        })JSON"sv);

    EXPECT(catalog.entries().is_empty());
    EXPECT(any_of(catalog.diagnostics(), [](auto const& diagnostic) { return diagnostic.kind == ContentBlockingCatalogDiagnosticKind::InvalidUrl; }));
    EXPECT(any_of(catalog.diagnostics(), [](auto const& diagnostic) { return diagnostic.kind == ContentBlockingCatalogDiagnosticKind::UnsupportedFormat; }));
    EXPECT(any_of(catalog.diagnostics(), [](auto const& diagnostic) { return diagnostic.kind == ContentBlockingCatalogDiagnosticKind::NoNetworkUrl; }));
}

TEST_CASE(custom_url_and_local_file_metadata_are_data_only)
{
    auto custom = MUST(ContentBlockingCatalog::make_custom_url_entry("Personal list"sv, "https://lists.example/custom.txt?key=one"sv));
    EXPECT_EQ(custom.trust_tier, ContentBlockingTrustTier::Ordinary);
    EXPECT(!custom.enabled_by_default);
    EXPECT_EQ(custom.url.serialize(), "https://lists.example/custom.txt?key=one"sv);
    EXPECT(ContentBlockingCatalog::make_custom_url_entry("Bad credentials"sv, "https://user:pass@lists.example/list.txt"sv).is_error());

    auto local = MUST(ContentBlockingCatalog::make_local_file_metadata("/lists/personal.txt"sv));
    EXPECT_EQ(local.path, "/lists/personal.txt"sv);
    EXPECT_EQ(local.display_name, "personal.txt"sv);
}

TEST_CASE(wrong_catalog_root_types_fail_instead_of_returning_partial_results)
{
    EXPECT(ContentBlockingCatalog::from_upstream_json("{}"sv, "{}"sv).is_error());
    EXPECT(ContentBlockingCatalog::from_upstream_json("[]"sv, "[]"sv).is_error());
}

TEST_CASE(urlhaus_neutral_mirrors_are_one_subscription)
{
    auto catalog = parse_catalog(
        "[]"sv,
        R"JSON({
            "urlhaus-1": {
                "content": "filters",
                "group": "malware",
                "title": "Online Malicious URL Blocklist",
                "contentURL": [
                    "https://malware-filter.gitlab.io/urlhaus-filter/urlhaus-filter-ag-online.txt",
                    "assets/thirdparties/urlhaus-filter/urlhaus-filter-online.txt"
                ],
                "cdnURLs": [
                    "https://curbengh.github.io/malware-filter/urlhaus-filter-ag-online.txt",
                    "https://malware-filter.gitlab.io/urlhaus-filter/urlhaus-filter-ag-online.txt"
                ]
            }
        })JSON"sv);

    EXPECT_EQ(catalog.entries().size(), 1u);
    auto const& entry = find_entry(catalog, "Online Malicious URL Blocklist"sv);
    EXPECT_EQ(entry.url.serialize(), "https://curbengh.github.io/malware-filter/urlhaus-filter-ag-online.txt"sv);
    EXPECT_EQ(entry.mirrors.size(), 1u);
    EXPECT_EQ(entry.mirrors[0].serialize(), "https://malware-filter.gitlab.io/urlhaus-filter/urlhaus-filter-ag-online.txt"sv);
    EXPECT_EQ(entry.provenance.size(), 1u);
    EXPECT_EQ(entry.provenance[0].source_id, "urlhaus-1"sv);
}
