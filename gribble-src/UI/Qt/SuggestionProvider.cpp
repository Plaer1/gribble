/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <UI/Qt/Application.h>
#include <UI/Qt/Bookmarks.h>
#include <UI/Qt/SessionStore.h>
#include <LibWebView/AutocompleteRanker.h>
#include <LibWebView/HistoryStore.h>
#include <LibWebView/TabModel.h>
#include <UI/Qt/SuggestionProvider.h>

namespace Ladybird {

SuggestionProvider::SuggestionProvider(WebView::IsPrivate is_private, bool is_search_field, Optional<SessionWindowId> session_window_id, Optional<SessionTabId> current_tab_id)
    : m_autocomplete(Application::the(), is_private, is_search_field)
    , m_is_private(is_private)
    , m_session_window_id(session_window_id)
    , m_current_tab_id(current_tab_id)
{
    m_autocomplete.on_autocomplete_query_complete = [this](auto query_id, auto suggestions, auto kind) {
        if (on_suggestions)
            on_suggestions(query_id, move(suggestions), kind);
    };
}

static bool contains_ascii_case_insensitive(StringView value, StringView query)
{
    if (query.is_empty())
        return true;
    auto folded_value = MUST(String::from_utf8(value)).to_ascii_lowercase();
    auto folded_query = MUST(String::from_utf8(query)).to_ascii_lowercase();
    return folded_value.bytes_as_string_view().find(folded_query.bytes_as_string_view()).has_value();
}

static Vector<WebView::AutocompleteSuggestion> suggestions_for_open_tabs(SessionStore& store, SessionWindowId window_id, Optional<SessionTabId> current_tab_id, StringView query, size_t limit)
{
    Vector<WebView::AutocompleteSuggestion> suggestions;
    if (limit == 0)
        return suggestions;

    auto const& model = store.tab_model();
    Vector<WebView::ModelItemId> pending = model.children(window_id);
    while (!pending.is_empty() && suggestions.size() < limit) {
        auto item = pending.take_last();
        if (item.kind == WebView::ModelItemId::Kind::Stack) {
            pending.extend(model.children(window_id, WebView::StackId { item.value }));
            continue;
        }

        auto tab_id = static_cast<SessionTabId>(item.value);
        if (current_tab_id.has_value() && *current_tab_id == tab_id)
            continue;
        auto const* record = model.tab(tab_id);
        if (!record || record->window_id != window_id)
            continue;
        auto url = record->url.serialize();
        auto title = record->display_title_override.value_or(record->title);
        if (!contains_ascii_case_insensitive(title, query) && !contains_ascii_case_insensitive(url, query))
            continue;
        auto identity = store.logical_tab_identity(tab_id);
        if (identity.is_error() || !identity.value().has_value())
            continue;

        suggestions.append({
            .source = WebView::AutocompleteSuggestionSource::Tab,
            .text = move(url),
            .title = title,
            .subtitle = "Open tab"_string,
            .favicon_png = {},
            .local_tab_target = WebView::LocalTabSuggestionTarget {
                .window_id = window_id,
                .tab_id = tab_id,
                .tab_identity = identity.release_value().release_value(),
            },
            .highlight_input = MUST(String::from_utf8(query)),
            .relevance = static_cast<i32>(max(1, 1000 - static_cast<i32>(suggestions.size()))),
            .can_be_automatically_selected = true,
        });
    }
    return suggestions;
}

Vector<WebView::AutocompleteSuggestion> local_search_scope_suggestions(WebView::ResolvedLocalSearchQuery const& local_query, WebView::IsPrivate is_private, Optional<SessionWindowId> session_window_id, Optional<SessionTabId> current_tab_id, size_t max_suggestions)
{
    switch (local_query.scope) {
    case WebView::LocalSearchScope::Bookmarks:
        return Application::bookmarks().suggestions_for(local_query.query, max_suggestions);
    case WebView::LocalSearchScope::History:
        // Private windows do not surface regular-profile history through local search scopes.
        if (is_private == WebView::IsPrivate::Yes)
            return {};
        return WebView::rank_history_suggestions(local_query.query, Application::history_store().autocomplete_entries(local_query.query, max_suggestions), max_suggestions);
    case WebView::LocalSearchScope::Tabs:
        if (session_window_id.has_value())
            return suggestions_for_open_tabs(Application::session_store(is_private), *session_window_id, current_tab_id, local_query.query, max_suggestions);
        return {};
    }
    VERIFY_NOT_REACHED();
}

void SuggestionProvider::query(WebView::AutocompleteQueryID query_id, String query, size_t max_suggestions)
{
    if (auto local_query = Application::settings().resolve_local_search_query(query); local_query.has_value()) {
        cancel();
        if (on_suggestions)
            on_suggestions(query_id, local_search_scope_suggestions(*local_query, m_is_private, m_session_window_id, m_current_tab_id, max_suggestions), WebView::AutocompleteResultKind::Final);
        return;
    }

    auto bookmarks = Application::settings().search_engine_settings().direct_site_suggestions_enabled
        ? Application::bookmarks().suggestions_for(query, max_suggestions)
        : Vector<WebView::AutocompleteSuggestion> {};
    m_autocomplete.query_autocomplete_engine(query_id, move(query), max_suggestions, move(bookmarks));
}

void SuggestionProvider::set_local_tab_context(Optional<SessionWindowId> session_window_id, Optional<SessionTabId> current_tab_id)
{
    m_session_window_id = session_window_id;
    m_current_tab_id = current_tab_id;
}

void SuggestionProvider::cancel()
{
    m_autocomplete.cancel_pending_query();
}

void SuggestionProvider::record_engagement(WebView::OmniboxEngagement engagement)
{
    m_autocomplete.record_engagement(move(engagement));
}

}
