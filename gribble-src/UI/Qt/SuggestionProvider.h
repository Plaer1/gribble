/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <LibWebView/Autocomplete.h>
#include <LibWebView/Omnibox.h>
#include <LibWebView/SessionIds.h>

namespace Ladybird {

// Makes the suggestions of a location bar from the browsing history, the bookmarks and the search engine.
Vector<WebView::AutocompleteSuggestion> local_search_scope_suggestions(WebView::ResolvedLocalSearchQuery const&, WebView::IsPrivate, Optional<WebView::SessionWindowId>, Optional<WebView::SessionTabId>, size_t max_suggestions);

class SuggestionProvider final : public WebView::OmniboxSuggestionProvider {
public:
    AK_ALLOC_WITH_KMALLOC;

    explicit SuggestionProvider(WebView::IsPrivate, bool is_search_field = false, Optional<WebView::SessionWindowId> = {}, Optional<WebView::SessionTabId> = {});
    virtual ~SuggestionProvider() override = default;

    virtual void query(WebView::AutocompleteQueryID, String, size_t max_suggestions) override;
    virtual void cancel() override;
    virtual void record_engagement(WebView::OmniboxEngagement) override;
    virtual void set_local_tab_context(Optional<WebView::SessionWindowId>, Optional<WebView::SessionTabId>) override;

private:
    WebView::Autocomplete m_autocomplete;
    WebView::IsPrivate m_is_private { WebView::IsPrivate::No };
    Optional<WebView::SessionWindowId> m_session_window_id;
    Optional<WebView::SessionTabId> m_current_tab_id;
};

}
