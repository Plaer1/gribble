/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/HashMap.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <LibURL/URL.h>
#include <LibWebView/Export.h>

namespace WebView {

enum class ContentBlockingEcosystem : u8 {
    Brave,
    UBlockOrigin,
    Custom,
};

enum class ContentBlockingCategory : u8 {
    Ads,
    Privacy,
    Malware,
    Unbreak,
    Annoyances,
    Social,
    Cookies,
    Language,
    Multipurpose,
    Other,
};

enum class ContentBlockingTrustTier : u8 {
    Ordinary,
};

enum class ContentBlockingCatalogDiagnosticKind : u8 {
    MalformedCatalog,
    MissingField,
    DuplicateId,
    InvalidUrl,
    UnsupportedFormat,
    UnsupportedAsset,
    NoNetworkUrl,
    UnknownCategory,
    ResourceLimit,
};

struct WEBVIEW_API ContentBlockingCatalogDiagnostic {
    ContentBlockingCatalogDiagnosticKind kind;
    String source_id;
    String message;
};

struct WEBVIEW_API ContentBlockingCatalogProvenance {
    String source_id;
    String display_name;
    ContentBlockingEcosystem ecosystem;
    ContentBlockingCategory category;
    Vector<URL::URL> urls;
    Optional<String> license;
    Optional<bool> upstream_default_enabled;
    Optional<bool> upstream_disabled;
    bool preferred_by_upstream { false };
};

struct WEBVIEW_API ContentBlockingCatalogEntry {
    String stable_id;
    String title;
    URL::URL url;
    Vector<URL::URL> mirrors;
    ContentBlockingCategory category { ContentBlockingCategory::Other };
    bool enabled_by_default { false };
    bool recommended_by_upstream { false };
    ContentBlockingTrustTier trust_tier { ContentBlockingTrustTier::Ordinary };
    Vector<ContentBlockingCatalogProvenance> provenance;
};

struct WEBVIEW_API ContentBlockingLocalListMetadata {
    String path;
    String display_name;
};

class WEBVIEW_API ContentBlockingCatalog {
public:
    static ErrorOr<ContentBlockingCatalog> from_upstream_json(StringView brave_catalog, StringView ublock_assets);
    static ErrorOr<ContentBlockingCatalogEntry> make_custom_url_entry(StringView title, StringView url);
    static ErrorOr<ContentBlockingLocalListMetadata> make_local_file_metadata(StringView path, StringView display_name = {});

    Vector<ContentBlockingCatalogEntry> const& entries() const { return m_entries; }
    Vector<ContentBlockingCatalogDiagnostic> const& diagnostics() const { return m_diagnostics; }

private:
    ErrorOr<void> add_entry(ContentBlockingCatalogEntry);
    ErrorOr<void> add_diagnostic(ContentBlockingCatalogDiagnosticKind, StringView source_id, StringView message);

    Vector<ContentBlockingCatalogEntry> m_entries;
    Vector<ContentBlockingCatalogDiagnostic> m_diagnostics;
    HashMap<String, size_t> m_url_to_entry_index;
    Vector<size_t> m_parent_indices;
};

}
