/*
 * Copyright (c) 2023-2025, Tim Flynn <trflynn89@ladybird.org>
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteBuffer.h>
#include <AK/Error.h>
#include <AK/Optional.h>
#include <AK/Span.h>
#include <AK/String.h>
#include <AK/StringView.h>
#include <AK/Vector.h>
#include <LibURL/Forward.h>
#include <LibWebCommon/HTML/PreparedNavigationDescriptor.h>
#include <LibWebView/Forward.h>

namespace WebView {

enum class SearchSuggestionsFormat : u8 {
    OpenSearch,
    DuckDuckGo,
    Yahoo,
};

struct SearchSuggestions {
    String query_url;
    SearchSuggestionsFormat response_format { SearchSuggestionsFormat::OpenSearch };
};

enum class SearchRequestMethod : u8 {
    Get,
    PostForm,
};

struct SearchParameter {
    String name;
    String value_template;
};

// {{imageUrl}} is encoded as one URL component in GET action URLs. In POST fields it is
// substituted as the serialized image URL before application/x-www-form-urlencoded encoding.
struct ImageSearchTemplate {
    String action_url;
    SearchRequestMethod method { SearchRequestMethod::Get };
    Vector<SearchParameter> parameters {};
};

struct SearchEngine {
    WEBVIEW_API String format_search_query_for_display(StringView query) const;
    WEBVIEW_API String format_search_query_for_navigation(StringView query) const;
    WEBVIEW_API Optional<URL::URL> suggestions_url_for_query(StringView query) const;

    String name;
    String query_url;
    // The flat upstream shape; `suggestions` below is the fork's format-aware model. The query-URL method accepts
    // either, and `suggestions_url` must stay right after `query_url` for designated initializers that skip the
    // fork-only fields.
    Optional<String> suggestions_url {};
    Optional<SearchSuggestions> suggestions {};

    // Stable persistent identity. Built-in IDs are fixed; custom IDs are generated once and survive edits/renames.
    String id {};
    String nickname {};
    u32 order { 0 };

    SearchRequestMethod query_method { SearchRequestMethod::Get };
    Vector<SearchParameter> query_parameters {};
    Optional<ImageSearchTemplate> image_search {};
    // Effective profile setting. The immutable builtin catalog defaults to enabled; overrides live in Settings.
    bool enabled { true };
};

struct ResolvedSearchQuery {
    SearchEngine engine;
    String query;
    bool used_nickname { false };
};
};

WEBVIEW_API ReadonlySpan<SearchEngine> builtin_search_engines();
WEBVIEW_API bool is_valid_search_engine_nickname(StringView);
WEBVIEW_API Optional<SearchEngine> find_builtin_search_engine_by_id(StringView id);
WEBVIEW_API ErrorOr<Web::HTML::PreparedNavigationDescriptor> prepare_search_navigation(SearchEngine const&, StringView query);
WEBVIEW_API ErrorOr<Web::HTML::PreparedNavigationDescriptor> prepare_image_search_navigation(SearchEngine const&, URL::URL const& image_url, Optional<ByteBuffer> const& png_image);

}
