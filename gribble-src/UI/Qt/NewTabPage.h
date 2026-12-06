/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/JsonObject.h>
#include <AK/Optional.h>
#include <AK/Vector.h>
#include <LibWebView/Autocomplete.h>
#include <LibWebView/DashboardStore.h>
#include <LibWebView/SessionIds.h>
#include <LibWebView/Settings.h>
#include <UI/Qt/BookmarkStore.h>
#include <UI/Qt/WebUIPage.h>

namespace Ladybird {

class BrowserWindow;
class Tab;

class NewTabPage final : public WebUIPage
    , public BookmarkStoreObserver
    , public WebView::SettingsObserver {
public:
    NewTabPage(u64 web_ui_id, WebView::IsPrivate, Optional<u64> owner_view_id);
    virtual ~NewTabPage() override = default;

    virtual void received_message(String const& name, JsonValue const& data) override;
    virtual void bookmarks_changed() override;
    virtual void appearance_changed() override;

private:
    struct Owner {
        BrowserWindow* window { nullptr };
        Tab* tab { nullptr };
        WebView::LogicalTabIdentity identity;
        WebView::SessionWindowId window_id { 0 };
    };

    Optional<Owner> resolve_owner() const;
    ErrorOr<WebView::DashboardStore*> ensure_dashboard_store() const;

    void load_dashboard();
    void search_dashboard(JsonValue const&);
    void activate_local_search_result(JsonValue const&);
    void save_dashboard(JsonValue const&);
    void reset_dashboard(JsonValue const&);
    void get_dashboard_stats(bool include_resource_stats, bool include_stack_summaries);
    void activate_stack(JsonValue const&);
    void open_bookmark_folder_as_stack(JsonValue const&);
    void get_most_visited(JsonValue const&);
    void open_dashboard_url(JsonValue const&);
    void append_favorite_data(JsonObject&, JsonObject const&) const;
    JsonObject current_new_tab_background() const;
    WebView::NewTabBackground legacy_new_tab_background(JsonObject const&) const;

    WebView::IsPrivate m_is_private;
    Optional<WebView::NewTabBackground> m_private_new_tab_background;
    Optional<u64> m_owner_view_id;
    u64 m_last_dashboard_request_revision { 0 };
    u64 m_last_bookmark_stack_request_id { 0 };
    u64 m_local_search_request_id { 0 };
    Vector<WebView::AutocompleteSuggestion> m_local_search_suggestions;
    Optional<WebView::LogicalTabIdentity> m_local_search_owner_identity;
    Optional<WebView::SessionWindowId> m_local_search_owner_window_id;
};

}
