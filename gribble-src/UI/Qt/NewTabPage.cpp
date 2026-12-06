/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/AnyOf.h>
#include <AK/Base64.h>
#include <AK/HashTable.h>
#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/NumericLimits.h>
#include <AK/Time.h>
#include <LibWebView/DashboardStore.h>
#include <LibWebView/HistoryStore.h>
#include <LibWebView/ProcessSnapshot.h>
#include <LibWebView/Settings.h>
#include <LibWebView/SearchEngine.h>
#include <LibWebView/URL.h>
#include <LibURL/Parser.h>
#include <UI/Qt/Application.h>
#include <UI/Qt/BrowserWindow.h>
#include <UI/Qt/DashboardMemoryDiagnostics.h>
#include <UI/Qt/NewTabPage.h>
#include <UI/Qt/RemoteView.h>
#include <UI/Qt/SuggestionProvider.h>
#include <UI/Qt/Tab.h>
#include <cmath>
#include <algorithm>
#include <vector>

#include <QApplication>

namespace Ladybird {

static constexpr size_t MAX_FAVORITE_CARDS = 100;
static constexpr size_t MAX_FOLDER_CHOICES = 256;
static constexpr size_t MAX_FOLDER_DEPTH = 32;
static constexpr size_t MAX_FAVICON_BYTES = 8 * 1024;
static constexpr size_t MAX_TOTAL_FAVICON_BYTES = 256 * 1024;
static constexpr size_t MAX_FAVORITE_URL_BYTES = 2048;
static constexpr size_t MAX_FAVORITE_TITLE_BYTES = 512;
static constexpr size_t MAX_DASHBOARD_MESSAGE_BYTES = 1024 * 1024;
static constexpr size_t MAX_DASHBOARD_STACK_SUMMARIES = 64;
static constexpr size_t MAX_DASHBOARD_STACK_SCAN_ITEMS = 8192;
static constexpr size_t MAX_DASHBOARD_STACK_DEPTH = 64;
static constexpr size_t MAX_DASHBOARD_STACK_TITLE_BYTES = 512;
static constexpr u64 MAX_SAFE_WEBUI_REQUEST_ID = 9'007'199'254'740'991ULL;
static constexpr size_t MAX_MOST_VISITED = 10;
static constexpr i64 MOST_VISITED_WINDOW_SECONDS = 30 * 24 * 60 * 60;

static String error_text(StringView operation, Error const& error)
{
    return MUST(String::formatted("{}: {}", operation, error));
}

static JsonObject revisioned_error(u64 revision, String message)
{
    JsonObject error;
    error.set("revision"sv, MUST(String::formatted("{}", revision)));
    error.set("message"sv, move(message));
    return error;
}

static Optional<u64> parse_decimal_u64(JsonObject const& object, StringView key)
{
    auto text = object.get_string(key);
    if (!text.has_value() || text->is_empty() || text->bytes().size() > 20)
        return {};
    auto value = text->bytes_as_string_view().to_number<u64>();
    if (!value.has_value())
        return {};
    auto canonical = String::formatted("{}", value.value());
    if (canonical.is_error() || canonical.value() != text.value())
        return {};
    return value.value();
}

static Optional<i64> parse_decimal_i64(JsonObject const& object, StringView key)
{
    auto text = object.get_string(key);
    if (!text.has_value() || text->is_empty() || text->bytes().size() > 20)
        return {};
    auto value = text->bytes_as_string_view().to_number<i64>();
    if (!value.has_value())
        return {};
    auto canonical = String::formatted("{}", value.value());
    if (canonical.is_error() || canonical.value() != text.value())
        return {};
    return value.value();
}

static String bookmark_title(BookmarkItem::Bookmark const& bookmark)
{
    if (bookmark.title.has_value() && !bookmark.title->is_empty())
        return *bookmark.title;
    return bookmark.url.serialize();
}

static bool can_display_favorite(BookmarkItem::Bookmark const& bookmark)
{
    return bookmark.url.scheme().is_one_of("http"sv, "https"sv, "file"sv);
}

static void append_folder_choices(ReadonlySpan<BookmarkItem> items, JsonArray& folders, size_t depth, size_t& count)
{
    if (depth >= MAX_FOLDER_DEPTH || count >= MAX_FOLDER_CHOICES)
        return;
    for (auto const& item : items) {
        if (!item.is_folder() || item.id.bytes().size() > 128)
            continue;
        JsonObject folder;
        folder.set("id"sv, item.id);
        auto title = item.folder().title.value_or("Untitled folder"_string);
        if (title.bytes().size() > MAX_FAVORITE_TITLE_BYTES)
            title = "Untitled folder"_string;
        folder.set("title"sv, move(title));
        folders.must_append(move(folder));
        ++count;
        append_folder_choices(item.folder().children, folders, depth + 1, count);
        if (count >= MAX_FOLDER_CHOICES)
            return;
    }
}

static void append_favorites(ReadonlySpan<BookmarkItem> items, JsonArray& favorites, size_t& total, size_t& favicon_bytes, WebView::IsPrivate is_private)
{
    for (auto const& item : items) {
        if (!item.is_bookmark() || !can_display_favorite(item.bookmark()))
            continue;
        ++total;
        if (favorites.size() >= MAX_FAVORITE_CARDS)
            continue;

        auto const& bookmark = item.bookmark();
        auto url = bookmark.url.serialize();
        if (url.bytes().size() > MAX_FAVORITE_URL_BYTES)
            continue;
        JsonObject favorite;
        favorite.set("id"sv, item.id);
        auto title = bookmark_title(bookmark);
        if (title.bytes().size() > MAX_FAVORITE_TITLE_BYTES)
            title = url;
        favorite.set("title"sv, move(title));
        favorite.set("url"sv, move(url));

        if (bookmark.favicon_hash.has_value()) {
            auto png = Application::favicon_store(is_private).favicon_png(*bookmark.favicon_hash);
            if (png.has_value() && png->size() <= MAX_FAVICON_BYTES && png->size() <= MAX_TOTAL_FAVICON_BYTES - favicon_bytes) {
                if (auto encoded = encode_base64(png->bytes()); !encoded.is_error())
                    favorite.set("icon"sv, MUST(String::formatted("data:image/png;base64,{}", encoded.value())));
                favicon_bytes += png->size();
            }
        }
        favorites.must_append(move(favorite));
    }
}

static bool message_within_limit(JsonObject const& message)
{
    auto serialized = message.serialized();
    return serialized.bytes().size() <= MAX_DASHBOARD_MESSAGE_BYTES;
}

static void append_stack_summaries(JsonObject& stats, WebView::TabModel const& model, WebView::SessionWindowId window_id)
{
    struct PendingItem {
        WebView::ModelItemId item;
        Optional<WebView::StackId> parent_stack;
        size_t depth { 0 };
    };

    JsonArray summaries;
    Vector<PendingItem> pending;
    size_t visited = 0;
    bool truncated = false;
    auto append_children = [&](Optional<WebView::StackId> parent, Optional<WebView::StackId> parent_stack, size_t depth) {
        auto occupied = min(MAX_DASHBOARD_STACK_SCAN_ITEMS, pending.size() + visited);
        auto remaining = MAX_DASHBOARD_STACK_SCAN_ITEMS - occupied;
        auto total_children = model.child_count(window_id, parent);
        if (remaining == 0) {
            truncated |= total_children != 0;
            return;
        }
        auto page = model.children_page(window_id, parent, 0, remaining);
        truncated |= page.has_more;
        for (auto it = page.items.rbegin(); it != page.items.rend(); ++it)
            pending.append({ *it, parent_stack, depth });
    };
    append_children({}, {}, 0);

    while (!pending.is_empty()) {
        if (visited >= MAX_DASHBOARD_STACK_SCAN_ITEMS) {
            truncated = true;
            break;
        }
        auto current = pending.take_last();
        ++visited;
        if (current.item.kind != WebView::ModelItemId::Kind::Stack)
            continue;
        WebView::StackId stack_id { current.item.value };
        auto const* stack = model.stack(stack_id);
        if (!stack || stack->window_id != window_id)
            continue;
        if (summaries.size() >= MAX_DASHBOARD_STACK_SUMMARIES) {
            truncated = true;
            break;
        }
        JsonObject summary;
        summary.set("id"sv, MUST(String::formatted("{}", stack_id.value)));
        summary.set("windowId"sv, MUST(String::formatted("{}", stack->window_id)));
        summary.set("parentStackId"sv, current.parent_stack.has_value() ? JsonValue(MUST(String::formatted("{}", current.parent_stack->value))) : JsonValue {});
        summary.set("depth"sv, current.depth);
        summary.set("title"sv, stack->name.bytes().size() <= MAX_DASHBOARD_STACK_TITLE_BYTES ? stack->name : "Untitled stack (long title omitted)"_string);
        summary.set("directChildCount"sv, model.child_count(window_id, stack_id));
        summary.set("descendantCount"sv, model.descendant_count(stack_id));
        summary.set("collapsed"sv, stack->collapsed);
        summaries.must_append(move(summary));
        if (current.depth >= MAX_DASHBOARD_STACK_DEPTH) {
            auto remaining = MAX_DASHBOARD_STACK_SCAN_ITEMS - min(MAX_DASHBOARD_STACK_SCAN_ITEMS, pending.size() + visited);
            auto children = model.children_page(window_id, stack_id, 0, remaining);
            if (children.has_more || any_of(children.items, [](auto const& child) { return child.kind == WebView::ModelItemId::Kind::Stack; }))
                truncated = true;
            continue;
        }
        append_children(stack_id, stack_id, current.depth + 1);
    }

    stats.set("stackSummariesAvailable"sv, true);
    stats.set("stackSummariesTruncated"sv, truncated);
    stats.set("stackSummaries"sv, move(summaries));
}

NewTabPage::NewTabPage(u64 web_ui_id, WebView::IsPrivate is_private, Optional<u64> owner_view_id)
    : WebUIPage(web_ui_id)
    , BookmarkStoreObserver(Application::bookmark_store())
    , WebView::SettingsObserver(Application::settings())
    , m_is_private(is_private)
    , m_owner_view_id(owner_view_id)
{
}

Optional<NewTabPage::Owner> NewTabPage::resolve_owner() const
{
    if (!m_owner_view_id.has_value())
        return {};
    auto* view = RemoteView::find(*m_owner_view_id);
    if (!view || view->is_private() != m_is_private)
        return {};
    for (auto* widget : QApplication::topLevelWidgets()) {
        auto* window = as_if<BrowserWindow>(widget);
        if (!window || window->is_private() != m_is_private)
            continue;
        if (auto* tab = window->tab_for_view(*view)) {
            auto tab_id = tab->session_tab_id();
            auto window_id = window->session_window_id();
            if (!tab_id.has_value() || *tab_id <= 0 || !window_id.has_value() || *window_id <= 0)
                return {};
            if (view->session_tab_id() != tab_id || view->logical_window_id() != window_id)
                return {};
            auto identity = window->session().logical_tab_identity(*tab_id);
            if (identity.is_error() || !identity.value().has_value() || !identity.value()->is_valid())
                return {};
            if (view->logical_tab_identity() != identity.value())
                return {};
            return Owner { window, tab, identity.value().release_value(), *window_id };
        }
    }
    return {};
}

ErrorOr<WebView::DashboardStore*> NewTabPage::ensure_dashboard_store() const
{
    return Application::dashboard_store(m_is_private);
}

void NewTabPage::received_message(String const& name, JsonValue const& data)
{
    if (name == "loadDashboard"sv)
        return load_dashboard();
    if (name == "searchDashboard"sv)
        return search_dashboard(data);
    if (name == "activateDashboardLocalSearchResult"sv)
        return activate_local_search_result(data);
    if (name == "saveDashboard"sv)
        return save_dashboard(data);
    if (name == "resetDashboard"sv)
        return reset_dashboard(data);
    if (name == "getDashboardStats"sv) {
        auto const include_resource_stats = data.is_object() && data.as_object().get_bool("includeResourceStats"sv).value_or(false);
        auto const include_stack_summaries = data.is_object() && data.as_object().get_bool("includeStackSummaries"sv).value_or(false);
        return get_dashboard_stats(include_resource_stats, include_stack_summaries);
    }
    if (name == "activateDashboardStack"sv)
        return activate_stack(data);
    if (name == "openDashboardBookmarkFolderAsStack"sv)
        return open_bookmark_folder_as_stack(data);
    if (name == "getMostVisited"sv)
        return get_most_visited(data);
    if (name == "openDashboardUrl"sv)
        return open_dashboard_url(data);
}

void NewTabPage::append_favorite_data(JsonObject& result, JsonObject const& settings) const
{
    JsonArray favorites;
    JsonArray folders;
    size_t total = 0;
    size_t favicon_bytes = 0;

    auto favorites_source = settings.get_string("favoritesSource"sv).value_or("favorites"_string);
    result.set("favoritesSource"sv, favorites_source);
    if (favorites_source == "favorites"sv) {
        if (auto saved_favorites = settings.get_array("favorites"sv); saved_favorites.has_value()) {
            total = saved_favorites->size();
            favorites = move(*saved_favorites);
        }
        result.set("favorites"sv, move(favorites));
        result.set("favoriteCount"sv, total);
        result.set("favoritesTruncated"sv, false);
        result.set("folders"sv, move(folders));
        return;
    }

    auto& bookmarks = Application::bookmark_store();
    ReadonlySpan<BookmarkItem> selected_items;
    auto selected_folder_id = settings.get_string("favoritesFolderId"sv);
    bool selected_folder_valid = !selected_folder_id.has_value();
    if (selected_folder_id.has_value()) {
        auto folder = bookmarks.find_item_by_id(*selected_folder_id);
        if (!folder.has_value() || !folder->is_folder())
            result.set("favoritesError"sv, "Selected bookmarks folder is unavailable"sv);
        else {
            selected_items = folder->folder().children;
            selected_folder_valid = true;
        }
    } else {
        selected_items = bookmarks.root_items();
    }
    if (selected_folder_valid)
        append_favorites(selected_items, favorites, total, favicon_bytes, m_is_private);
    size_t folder_count = 0;
    append_folder_choices(bookmarks.root_items(), folders, 0, folder_count);

    result.set("favorites"sv, move(favorites));
    result.set("favoriteCount"sv, total);
    result.set("favoritesTruncated"sv, total > result.get_array("favorites"sv)->size());
    result.set("folders"sv, move(folders));
}

void NewTabPage::bookmarks_changed()
{
    auto store = ensure_dashboard_store();
    if (store.is_error())
        return;
    auto settings = store.value()->load();
    if (settings.is_error())
        return;
    JsonObject favorites;
    append_favorite_data(favorites, settings.value());
    if (message_within_limit(favorites))
        send_message("dashboardFavorites"_string, move(favorites));
}

JsonObject NewTabPage::current_new_tab_background() const
{
    JsonObject result;
    auto const& appearance = Application::settings().appearance();
    auto background = appearance.new_tab_background.value_or(m_private_new_tab_background.value_or(WebView::NewTabBackground {}));
    result.set("baseColor"sv, background.base_color);
    result.set("enabled"sv, background.enabled);
    result.set("pattern"sv, background.pattern);
    result.set("color"sv, background.color);
    result.set("intensity"sv, background.intensity);
    result.set("size"sv, background.size);
    if (!background.controls.is_empty())
        result.set("controls"sv, JsonValue { background.controls });
    return result;
}

WebView::NewTabBackground NewTabPage::legacy_new_tab_background(JsonObject const& dashboard_settings) const
{
    WebView::NewTabBackground background;
    auto effects = dashboard_settings.get_object("effects"sv);
    if (!effects.has_value())
        return background;
    background.enabled = effects->get_bool("enabled"sv).value_or(false);
    if (auto pattern = effects->get_string("pattern"sv); pattern.has_value())
        background.pattern = *pattern;
    if (auto color = effects->get_string("color"sv); color.has_value())
        background.color = *color;
    if (auto intensity = effects->get_double_with_precision_loss("intensity"sv); intensity.has_value())
        background.intensity = *intensity;
    if (auto size = effects->get_double_with_precision_loss("size"sv); size.has_value())
        background.size = *size;
    if (auto controls = effects->get_object("controls"sv); controls.has_value())
        background.controls = *controls;
    JsonObject appearance_json;
    JsonObject serialized_background;
    serialized_background.set("baseColor"sv, background.base_color);
    serialized_background.set("enabled"sv, background.enabled);
    serialized_background.set("pattern"sv, background.pattern);
    serialized_background.set("color"sv, background.color);
    serialized_background.set("intensity"sv, background.intensity);
    serialized_background.set("size"sv, background.size);
    if (!background.controls.is_empty())
        serialized_background.set("controls"sv, JsonValue { background.controls });
    appearance_json.set("newTabBackground"sv, move(serialized_background));
    auto parsed = WebView::Settings::parse_appearance(JsonValue { move(appearance_json) });
    return parsed.new_tab_background.value_or(WebView::NewTabBackground {});
}

void NewTabPage::appearance_changed()
{
    JsonObject data;
    auto const& appearance = Application::settings().appearance();
    if (m_is_private == WebView::IsPrivate::Yes && !appearance.new_tab_background.has_value() && m_private_new_tab_background.has_value())
        data.set("fallback"sv, current_new_tab_background());
    else
        data.set("fallback"sv, JsonValue {});
    send_message("dashboardBackgroundChanged"_string, move(data));
}

void NewTabPage::load_dashboard()
{
    auto store = ensure_dashboard_store();
    if (store.is_error()) {
        send_message("dashboardError"_string, error_text("Unable to initialize dashboard settings"sv, store.error()));
        return;
    }
    auto state = store.value()->load_state();
    if (state.is_error()) {
        JsonObject error;
        error.set("message"sv, error_text("Unable to load dashboard settings; use Reset to recover"sv, state.error()));
        if (auto revision = store.value()->current_revision(); !revision.is_error())
            error.set("storeRevision"sv, MUST(String::formatted("{}", revision.value())));
        send_message("dashboardError"_string, move(error));
        return;
    }
    auto& application_settings = Application::settings();
    auto appearance = application_settings.appearance();
    if (!appearance.new_tab_background.has_value()) {
        auto legacy = legacy_new_tab_background(state.value().settings);
        if (m_is_private == WebView::IsPrivate::No) {
            appearance.new_tab_background = legacy;
            application_settings.set_appearance(move(appearance));
        } else {
            // Private dashboard state can supply a session-local fallback, but opening it never persists global Appearance.
            m_private_new_tab_background = move(legacy);
        }
    }
    JsonObject result;
    result.set("settings"sv, state.value().settings);
    if (m_is_private == WebView::IsPrivate::Yes && !application_settings.appearance().new_tab_background.has_value() && m_private_new_tab_background.has_value())
        result.set("newTabBackgroundFallback"sv, current_new_tab_background());
    result.set("private"sv, m_is_private == WebView::IsPrivate::Yes);
    auto const& search_settings = Application::settings().search_engine_settings();
    result.set("searchFieldEnabled"sv, search_settings.search_field_enabled);
    result.set("searchFieldOnDashboard"sv, search_settings.search_field_on_dashboard);
    result.set("hasSearchEngine"sv, Application::settings().search_engine_for(m_is_private).has_value());
    result.set("storeRevision"sv, MUST(String::formatted("{}", state.value().revision)));
    append_favorite_data(result, state.value().settings);
    if (!message_within_limit(result)) {
        send_message("dashboardError"_string, "Dashboard response exceeds its size limit"_string);
        return;
    }
    send_message("dashboardLoaded"_string, move(result));
}


void NewTabPage::search_dashboard(JsonValue const& data)
{
    auto fail = [&](String message) {
        JsonObject result;
        result.set("success"sv, false);
        result.set("message"sv, move(message));
        send_message("dashboardSearchResult"_string, move(result));
    };
    if (!data.is_object() || data.as_object().size() != 1) {
        fail("Search request is invalid"_string);
        return;
    }
    auto query = data.as_object().get_string("query"sv);
    if (!query.has_value() || query->is_empty() || query->bytes().size() > 4096) {
        fail("Enter a search query under 4 KiB"_string);
        return;
    }
    auto owner = resolve_owner();
    if (!owner.has_value()) {
        fail("This dashboard is no longer attached to its browser tab"_string);
        return;
    }
    auto const& search_settings = Application::settings().search_engine_settings();
    if (!search_settings.search_field_enabled || !search_settings.search_field_on_dashboard) {
        fail("Dashboard search is disabled in Settings"_string);
        return;
    }
    ++m_local_search_request_id;
    VERIFY(m_local_search_request_id != 0);
    m_local_search_suggestions.clear();
    m_local_search_owner_identity.clear();
    m_local_search_owner_window_id.clear();
    if (auto local_query = Application::settings().resolve_local_search_query(query->bytes_as_string_view()); local_query.has_value()) {
        auto suggestions = local_search_scope_suggestions(*local_query, m_is_private, owner->window_id, owner->tab->session_tab_id(), 8);
        if (suggestions.is_empty()) {
            fail("No matching local results"_string);
            return;
        }
        m_local_search_suggestions = move(suggestions);
        m_local_search_owner_identity = owner->identity;
        m_local_search_owner_window_id = owner->window_id;
        JsonArray rows;
        rows.ensure_capacity(m_local_search_suggestions.size());
        for (size_t suggestion_index = 0; suggestion_index < m_local_search_suggestions.size(); ++suggestion_index) {
            auto const& suggestion = m_local_search_suggestions[suggestion_index];
            if (!suggestion.local_tab_target.has_value()) {
                auto url = URL::Parser::basic_parse(suggestion.text);
                if (!url.has_value() || !url->scheme().is_one_of("http"sv, "https"sv))
                    continue;
            }
            JsonObject row;
            row.set("title"sv, suggestion.title.value_or(suggestion.text));
            row.set("url"sv, suggestion.text);
            row.set("source"sv, suggestion.source == WebView::AutocompleteSuggestionSource::Tab ? "tab"sv : suggestion.source == WebView::AutocompleteSuggestionSource::History ? "history"sv : "bookmark"sv);
            row.set("index"sv, static_cast<u32>(suggestion_index));
            rows.must_append(move(row));
        }
        JsonObject result;
        result.set("requestId"sv, MUST(String::formatted("{}", m_local_search_request_id)));
        result.set("results"sv, move(rows));
        send_message("dashboardLocalSearchResults"_string, move(result));
        return;
    }
    auto resolved = Application::settings().resolve_search_query(m_is_private, query->bytes_as_string_view());
    if (!resolved.has_value()) {
        fail("Choose a search engine in Settings first"_string);
        return;
    }
    if (resolved->used_nickname)
        Application::settings().remember_search_engine_use(resolved->engine);
    auto navigation = WebView::prepare_search_navigation(resolved->engine, resolved->query);
    if (navigation.is_error()) {
        fail(MUST(String::from_utf8(navigation.error().string_literal())));
        return;
    }
    if (Application::settings().search_engine_settings().always_search_in_new_tab)
        owner->tab->view().open_navigation_in_new_tab(navigation.release_value(), Web::HTML::ActivateTab::Yes);
    else
        owner->tab->view().load(navigation.release_value());
    JsonObject result;
    result.set("success"sv, true);
    send_message("dashboardSearchResult"_string, move(result));
}

void NewTabPage::activate_local_search_result(JsonValue const& data)
{
    auto fail = [&](String message) {
        JsonObject result;
        result.set("success"sv, false);
        result.set("message"sv, move(message));
        send_message("dashboardSearchResult"_string, move(result));
    };
    if (!data.is_object() || data.as_object().size() != 2) {
        fail("Local result request is invalid"_string);
        return;
    }
    auto request_id = parse_decimal_u64(data.as_object(), "requestId"sv);
    auto index = data.as_object().get_u32("index"sv);
    if (!request_id.has_value() || *request_id != m_local_search_request_id || !index.has_value() || *index >= m_local_search_suggestions.size()
        || !m_local_search_owner_identity.has_value() || !m_local_search_owner_window_id.has_value()) {
        fail("These local results are no longer current"_string);
        return;
    }
    auto owner = resolve_owner();
    if (!owner.has_value() || owner->identity != *m_local_search_owner_identity || owner->window_id != *m_local_search_owner_window_id) {
        fail("The dashboard's tab changed before the local result was opened"_string);
        return;
    }
    auto const& suggestion = m_local_search_suggestions[*index];
    if (suggestion.local_tab_target.has_value()) {
        if (suggestion.local_tab_target->window_id != owner->window_id || !owner->window->activate_local_tab_suggestion(*suggestion.local_tab_target)) {
            fail("That tab is no longer available in this window"_string);
            return;
        }
    } else {
        auto url = URL::Parser::basic_parse(suggestion.text);
        if (!url.has_value() || !url->scheme().is_one_of("http"sv, "https"sv)) {
            fail("Only saved web addresses can be opened from local search"_string);
            return;
        }
        owner->tab->view().load(url.release_value());
    }
    JsonObject result;
    result.set("success"sv, true);
    send_message("dashboardSearchResult"_string, move(result));
}

void NewTabPage::save_dashboard(JsonValue const& data)
{
    if (!resolve_owner().has_value()) {
        send_message("dashboardError"_string, revisioned_error(0, "This dashboard is no longer attached to its browser tab"_string));
        return;
    }
    auto store = ensure_dashboard_store();
    if (store.is_error()) {
        send_message("dashboardError"_string, revisioned_error(0, error_text("Unable to initialize dashboard settings"sv, store.error())));
        return;
    }
    if (!data.is_object() || data.as_object().size() != 3) {
        send_message("dashboardError"_string, revisioned_error(0, "Dashboard save request is invalid"_string));
        return;
    }
    auto revision = parse_decimal_u64(data.as_object(), "revision"sv);
    auto expected_revision = parse_decimal_u64(data.as_object(), "expectedRevision"sv);
    auto settings = data.as_object().get("settings"sv);
    if (!revision.has_value() || *revision == 0 || *revision <= m_last_dashboard_request_revision || !expected_revision.has_value() || !settings.has_value() || !settings->is_object()) {
        send_message("dashboardError"_string, revisioned_error(revision.value_or(0), "Dashboard save request is invalid"_string));
        return;
    }
    auto favorites_source = settings->as_object().get_string("favoritesSource"sv).value_or("favorites"_string);
    if (favorites_source == "bookmarks"sv) {
        if (auto folder_id = settings->as_object().get_string("favoritesFolderId"sv); folder_id.has_value()) {
            auto folder = Application::bookmark_store().find_item_by_id(*folder_id);
            if (!folder.has_value() || !folder->is_folder()) {
                send_message("dashboardError"_string, revisioned_error(*revision, "Choose an existing bookmarks folder"_string));
                return;
            }
        }
    }
    auto result = store.value()->save(*settings, *expected_revision);
    if (result.is_error()) {
        send_message("dashboardError"_string, revisioned_error(*revision, error_text("Unable to save dashboard settings"sv, result.error())));
        return;
    }
    if (!result.value().updated) {
        auto conflict = revisioned_error(*revision, "Dashboard settings changed in another tab. Reload to review before saving."_string);
        conflict.set("storeRevision"sv, MUST(String::formatted("{}", result.value().revision)));
        conflict.set("conflict"sv, true);
        send_message("dashboardError"_string, move(conflict));
        return;
    }
    m_last_dashboard_request_revision = *revision;
    JsonObject acknowledgement;
    acknowledgement.set("revision"sv, MUST(String::formatted("{}", *revision)));
    acknowledgement.set("storeRevision"sv, MUST(String::formatted("{}", result.value().revision)));
    send_message("dashboardSaved"_string, move(acknowledgement));

    JsonObject favorites;
    append_favorite_data(favorites, settings->as_object());
    if (message_within_limit(favorites))
        send_message("dashboardFavorites"_string, move(favorites));
}

void NewTabPage::reset_dashboard(JsonValue const& data)
{
    if (!resolve_owner().has_value()) {
        send_message("dashboardError"_string, revisioned_error(0, "This dashboard is no longer attached to its browser tab"_string));
        return;
    }
    auto store = ensure_dashboard_store();
    if (store.is_error()) {
        send_message("dashboardError"_string, revisioned_error(0, error_text("Unable to initialize dashboard settings"sv, store.error())));
        return;
    }
    if (!data.is_object() || data.as_object().size() != 2) {
        send_message("dashboardError"_string, revisioned_error(0, "Dashboard reset request is invalid"_string));
        return;
    }
    auto revision = parse_decimal_u64(data.as_object(), "revision"sv);
    auto expected_revision = parse_decimal_u64(data.as_object(), "expectedRevision"sv);
    if (!revision.has_value() || *revision == 0 || *revision <= m_last_dashboard_request_revision || !expected_revision.has_value()) {
        send_message("dashboardError"_string, revisioned_error(revision.value_or(0), "Dashboard reset request is stale"_string));
        return;
    }
    auto result = store.value()->reset(*expected_revision);
    if (result.is_error()) {
        send_message("dashboardError"_string, revisioned_error(*revision, error_text("Unable to reset dashboard settings"sv, result.error())));
        return;
    }
    if (!result.value().updated) {
        auto conflict = revisioned_error(*revision, "Dashboard settings changed in another tab. Reload to review before resetting."_string);
        conflict.set("storeRevision"sv, MUST(String::formatted("{}", result.value().revision)));
        conflict.set("conflict"sv, true);
        send_message("dashboardError"_string, move(conflict));
        return;
    }
    m_last_dashboard_request_revision = *revision;
    auto settings = WebView::DashboardStore::defaults();
    JsonObject acknowledgement;
    acknowledgement.set("revision"sv, MUST(String::formatted("{}", *revision)));
    acknowledgement.set("storeRevision"sv, MUST(String::formatted("{}", result.value().revision)));
    acknowledgement.set("settings"sv, settings);
    acknowledgement.set("private"sv, m_is_private == WebView::IsPrivate::Yes);
    append_favorite_data(acknowledgement, settings);
    if (!message_within_limit(acknowledgement)) {
        send_message("dashboardError"_string, revisioned_error(*revision, "Dashboard response exceeds its size limit"_string));
        return;
    }
    send_message("dashboardReset"_string, move(acknowledgement));
}

void NewTabPage::get_dashboard_stats(bool include_resource_stats, bool include_stack_summaries)
{
    auto owner = resolve_owner();
    if (!owner.has_value()) {
        JsonObject unavailable;
        unavailable.set("label"sv, "Browser-wide process usage; owner view unavailable"sv);
        unavailable.set("processStatsAvailable"sv, false);
        unavailable.set("cpuPercent"sv, JsonValue {});
        unavailable.set("memoryBytes"sv, JsonValue {});
        unavailable.set("liveViewCount"sv, JsonValue {});
        unavailable.set("logicalTabCount"sv, JsonValue {});
        unavailable.set("dormantTabCount"sv, JsonValue {});
        unavailable.set("loadingTabCount"sv, JsonValue {});
        unavailable.set("liveTabCount"sv, JsonValue {});
        unavailable.set("hibernatingTabCount"sv, JsonValue {});
        unavailable.set("hibernatedTabCount"sv, JsonValue {});
        unavailable.set("failedTabCount"sv, JsonValue {});
        unavailable.set("stackCount"sv, JsonValue {});
        unavailable.set("materializedHostCount"sv, JsonValue {});
        unavailable.set("pendingHostCount"sv, JsonValue {});
        unavailable.set("stackSummariesAvailable"sv, false);
        unavailable.set("stackSummariesTruncated"sv, false);
        unavailable.set("stackSummaries"sv, JsonArray {});
        unavailable.set("contentBlockingEnabled"sv, Application::settings().content_blocker_enabled());
        size_t enabled_lists = 0;
        for (auto const& list : Application::settings().content_blocker_lists())
            enabled_lists += list.enabled;
        unavailable.set("enabledSubscriptionCount"sv, enabled_lists);
        unavailable.set("reportedBlockedDecisionCount"sv, "Not available"sv);
        unavailable.set("blockingStatisticsEpoch"sv, "Not available"sv);
        send_message("dashboardStats"_string, move(unavailable));
        return;
    }
    auto const& session = owner->window->session();
    auto const& model = session.tab_model();
    auto tab_id = owner->tab->session_tab_id();
    auto const* tab = tab_id.has_value() ? model.tab(*tab_id) : nullptr;
    auto window_id = owner->window->session_window_id();

    double cpu_percent = 0;
    u64 memory_bytes = 0;
    bool process_stats_available = false;
    DashboardMemoryDiagnostics memory_diagnostics;
    if (include_resource_stats) {
        HashTable<u64> seen_processes;
        auto process_snapshots = Application::the().process_snapshots_for_dashboard();
        process_stats_available = !process_snapshots.is_empty();
        std::vector<int> owned_pids;
        auto append_pids_for_type = [&](WebView::ProcessType type) {
            for (auto const& process : process_snapshots) {
                if (process.type != type || process.pid <= 0)
                    continue;
                if (seen_processes.set(static_cast<u64>(process.child_id)) != HashSetResult::InsertedNewEntry)
                    continue;
                if (std::find(owned_pids.begin(), owned_pids.end(), process.pid) == owned_pids.end())
                    owned_pids.push_back(process.pid);
            }
        };
        append_pids_for_type(WebView::ProcessType::Compositor);
        for (auto const& process : process_snapshots) {
            if (process.type == WebView::ProcessType::Compositor || process.pid <= 0)
                continue;
            if (seen_processes.set(static_cast<u64>(process.child_id)) != HashSetResult::InsertedNewEntry)
                continue;
            if (std::find(owned_pids.begin(), owned_pids.end(), process.pid) == owned_pids.end())
                owned_pids.push_back(process.pid);
        }
        seen_processes.clear();
        for (auto const& process : process_snapshots) {
            if (seen_processes.set(static_cast<u64>(process.child_id)) != HashSetResult::InsertedNewEntry)
                continue;
            if (std::isfinite(process.cpu_percent) && process.cpu_percent >= 0) {
                auto sum = cpu_percent + process.cpu_percent;
                if (std::isfinite(sum))
                    cpu_percent = sum;
            }
            memory_bytes = process.memory_usage_bytes > NumericLimits<u64>::max() - memory_bytes ? NumericLimits<u64>::max() : memory_bytes + process.memory_usage_bytes;
        }
        memory_diagnostics = collect_dashboard_memory_diagnostics(owned_pids);
    }
    auto counts = model.lifecycle_counts();
    size_t enabled_lists = 0;
    for (auto const& list : Application::settings().content_blocker_lists())
        enabled_lists += list.enabled;

    JsonObject stats;
    stats.set("label"sv, "Whole-browser process usage (shared estimate), not per-tab memory; process memory is not total GPU usage"sv);
    stats.set("processStatsAvailable"sv, process_stats_available);
    stats.set("cpuPercent"sv, process_stats_available ? JsonValue(cpu_percent) : JsonValue {});
    stats.set("memoryBytes"sv, process_stats_available ? JsonValue(memory_bytes) : JsonValue {});
    stats.set("pssAvailable"sv, memory_diagnostics.pss_available);
    stats.set("pssComplete"sv, memory_diagnostics.pss_complete);
    stats.set("pssBytes"sv, memory_diagnostics.pss_available ? JsonValue(memory_diagnostics.pss_bytes) : JsonValue {});
    stats.set("pssProcessCount"sv, memory_diagnostics.pss_process_count);
    stats.set("vramAvailable"sv, memory_diagnostics.vram_available);
    stats.set("vramComplete"sv, memory_diagnostics.vram_complete);
    stats.set("vramBytes"sv, memory_diagnostics.vram_available ? JsonValue(memory_diagnostics.vram_bytes) : JsonValue {});
    stats.set("vramClientCount"sv, memory_diagnostics.vram_client_count);
    stats.set("gttAvailable"sv, memory_diagnostics.gtt_available);
    stats.set("gttComplete"sv, memory_diagnostics.gtt_complete);
    stats.set("gttBytes"sv, memory_diagnostics.gtt_available ? JsonValue(memory_diagnostics.gtt_bytes) : JsonValue {});
    stats.set("gttClientCount"sv, memory_diagnostics.gtt_client_count);
    stats.set("drmCoverageComplete"sv, memory_diagnostics.drm_coverage_complete);
    stats.set("hostAvailableBytes"sv, memory_diagnostics.host_available_bytes.has_value() ? JsonValue(*memory_diagnostics.host_available_bytes) : JsonValue {});
    stats.set("swapFreeBytes"sv, memory_diagnostics.swap_free_bytes.has_value() ? JsonValue(*memory_diagnostics.swap_free_bytes) : JsonValue {});
    stats.set("psiMemorySomeAvg10"sv, memory_diagnostics.psi_memory_some_avg10.has_value() ? JsonValue(*memory_diagnostics.psi_memory_some_avg10) : JsonValue {});
    stats.set("psiMemoryFullAvg10"sv, memory_diagnostics.psi_memory_full_avg10.has_value() ? JsonValue(*memory_diagnostics.psi_memory_full_avg10) : JsonValue {});
    stats.set("tabCountsScope"sv, m_is_private == WebView::IsPrivate::Yes ? "Private session"sv : "Normal session"sv);
    stats.set("liveViewCount"sv, JsonValue {});
    stats.set("logicalTabCount"sv, counts.logical_tab_count);
    stats.set("dormantTabCount"sv, counts.dormant_tab_count);
    stats.set("loadingTabCount"sv, counts.loading_tab_count);
    stats.set("liveTabCount"sv, counts.live_tab_count);
    stats.set("hibernatingTabCount"sv, counts.hibernating_tab_count);
    stats.set("hibernatedTabCount"sv, counts.hibernated_tab_count);
    stats.set("failedTabCount"sv, counts.failed_tab_count);
    stats.set("stackCount"sv, counts.stack_count);
    stats.set("modelRevision"sv, MUST(String::formatted("{}", model.revision())));
    if (include_stack_summaries && tab && window_id.has_value())
        append_stack_summaries(stats, model, *window_id);
    else {
        stats.set("stackSummariesAvailable"sv, false);
        stats.set("stackSummariesTruncated"sv, false);
        stats.set("stackSummaries"sv, JsonArray {});
    }
    stats.set("materializedHostCount"sv, JsonValue {});
    stats.set("pendingHostCount"sv, JsonValue {});
    stats.set("contentBlockingEnabled"sv, Application::settings().content_blocker_enabled());
    stats.set("enabledSubscriptionCount"sv, enabled_lists);
    stats.set("reportedBlockedDecisionCount"sv, "Not available"sv);
    stats.set("blockingStatisticsEpoch"sv, "Not available"sv);
    if (!message_within_limit(stats)) {
        stats.set("stackSummariesAvailable"sv, false);
        stats.set("stackSummariesTruncated"sv, true);
        stats.set("stackSummaries"sv, JsonArray {});
        if (!message_within_limit(stats)) {
            send_message("dashboardError"_string, "Dashboard statistics exceed their size limit"_string);
            return;
        }
    }
    send_message("dashboardStats"_string, move(stats));
}

void NewTabPage::activate_stack(JsonValue const& data)
{
    Optional<u64> request_id;
    Optional<i64> stack_id;
    Optional<i64> expected_window_id;
    Optional<u64> expected_revision;
    if (data.is_object()) {
        auto const& object = data.as_object();
        request_id = object.get_u64("requestId"sv);
        stack_id = parse_decimal_i64(object, "stackId"sv);
        expected_window_id = parse_decimal_i64(object, "windowId"sv);
        expected_revision = parse_decimal_u64(object, "modelRevision"sv);
    }
    auto send_result = [&](bool success, StringView message) {
        JsonObject result;
        result.set("requestId"sv, request_id.value_or(0));
        result.set("success"sv, success);
        if (!message.is_empty())
            result.set("message"sv, message);
        send_message("dashboardStackActivationResult"_string, move(result));
    };
    if (!stack_id.has_value() || *stack_id <= 0 || !expected_window_id.has_value() || *expected_window_id <= 0 || !expected_revision.has_value()) {
        send_result(false, "This stack action is invalid; refresh the dashboard and try again"sv);
        return;
    }
    auto owner = resolve_owner();
    if (!owner.has_value()) {
        send_result(false, "This dashboard is no longer attached to its browser tab"sv);
        return;
    }
    if (!consume_user_activation()) {
        send_result(false, "Open a stack from a fresh dashboard click"sv);
        return;
    }
    auto& session = owner->window->session();
    auto& model = session.tab_model();
    auto current_window_id = owner->window->session_window_id();
    if (!current_window_id.has_value() || *current_window_id <= 0 || *current_window_id != owner->window_id || *current_window_id != *expected_window_id) {
        send_result(false, "The stack's owner window changed; refresh the dashboard"sv);
        return;
    }
    auto tab_id = owner->tab->session_tab_id();
    auto const* requester = tab_id.has_value() ? model.tab(*tab_id) : nullptr;
    if (!requester || requester->window_id != *current_window_id || model.revision() != *expected_revision) {
        send_result(false, "The stack changed or belongs to another window; refresh the dashboard"sv);
        return;
    }
    auto const* stack = model.stack({ *stack_id });
    if (!stack || stack->window_id != requester->window_id) {
        send_result(false, "That stack is no longer available in this window"sv);
        return;
    }
    auto target = model.preferred_descendant(stack->id, MAX_DASHBOARD_STACK_SCAN_ITEMS);
    if (target.is_error() || !target.value().has_value()) {
        send_result(false, "This stack has no safely available tab to open"sv);
        return;
    }
    for (int i = 0; i < owner->window->tab_count(); ++i) {
        auto* candidate = owner->window->tab_at(i);
        if (candidate && candidate->session_tab_id() == target.value()) {
            owner->window->activate_tab(i);
            send_result(true, {});
            return;
        }
    }
    send_result(false, "The stack's preferred tab is not available in this window"sv);
}

void NewTabPage::open_bookmark_folder_as_stack(JsonValue const& data)
{
    Optional<u64> request_id;
    Optional<String> folder_id;
    Optional<String> mode;
    if (data.is_object()) {
        auto const& object = data.as_object();
        request_id = object.get_u64("requestId"sv);
        if (object.size() == 3) {
            if (auto value = object.get_string("folderId"sv); value.has_value())
                folder_id = String(*value);
            if (auto value = object.get_string("mode"sv); value.has_value())
                mode = String(*value);
        }
    }
    auto send_result = [&](u64 id, bool success, String message = {}) {
        JsonObject result;
        result.set("requestId"sv, id);
        result.set("success"sv, success);
        if (!message.is_empty())
            result.set("message"sv, move(message));
        send_message("dashboardBookmarkStackResult"_string, move(result));
    };
    if (!request_id.has_value() || *request_id == 0 || *request_id > MAX_SAFE_WEBUI_REQUEST_ID
        || !folder_id.has_value() || folder_id->is_empty() || folder_id->bytes().size() > 128
        || !mode.has_value() || !mode->is_one_of("foreground"sv, "background"sv)) {
        send_result(request_id.value_or(0), false, "This bookmark folder action is invalid"_string);
        return;
    }
    if (*request_id <= m_last_bookmark_stack_request_id) {
        send_result(*request_id, false, "This bookmark folder action was already used; refresh the dashboard"_string);
        return;
    }
    m_last_bookmark_stack_request_id = *request_id;
    if (!consume_user_activation()) {
        send_result(*request_id, false, "Open a bookmark folder from a fresh dashboard click"_string);
        return;
    }
    auto owner = resolve_owner();
    if (!owner.has_value()) {
        send_result(*request_id, false, "This dashboard is not attached to an available browser tab"_string);
        return;
    }
    auto folder = Application::bookmark_store().find_item_by_id(*folder_id);
    if (!folder.has_value() || !folder->is_folder()) {
        send_result(*request_id, false, "This bookmark folder is no longer available"_string);
        return;
    }
    auto opened = owner->window->open_bookmark_folder_as_stack_from_dashboard(owner->identity, *folder_id, *mode == "foreground"sv);
    if (opened.is_error()) {
        send_result(*request_id, false, error_text("Unable to open bookmark folder as a stack"sv, opened.error()));
        return;
    }
    send_result(*request_id, true);
}

static void collect_favorite_urls(ReadonlySpan<BookmarkItem> items, HashTable<String>& urls)
{
    for (auto const& item : items) {
        if (!item.is_bookmark() || !can_display_favorite(item.bookmark()))
            continue;
        urls.set(item.bookmark().url.serialize());
        if (auto normalized = WebView::normalize_url_for_history(item.bookmark().url); normalized.has_value())
            urls.set(*normalized);
    }
}

void NewTabPage::get_most_visited(JsonValue const&)
{
    auto send_empty = [&](StringView message = {}) {
        JsonObject result;
        result.set("mostVisited"sv, JsonArray {});
        if (!message.is_empty())
            result.set("message"sv, message);
        send_message("dashboardMostVisited"_string, move(result));
    };

    if (m_is_private == WebView::IsPrivate::Yes) {
        // Private windows keep no history, so their dashboard shows none of the normal windows' history.
        send_empty();
        return;
    }

    auto store = ensure_dashboard_store();
    if (store.is_error()) {
        send_empty(error_text("Unable to initialize dashboard settings"sv, store.error()));
        return;
    }
    auto settings = store.value()->load();
    if (settings.is_error()) {
        send_empty(error_text("Unable to load dashboard settings"sv, settings.error()));
        return;
    }

    HashTable<String> favorite_urls;
    auto const& settings_object = settings.value();
    auto favorites_source = settings_object.get_string("favoritesSource"sv).value_or("favorites"_string);
    if (favorites_source == "favorites"sv) {
        if (auto saved_favorites = settings_object.get_array("favorites"sv); saved_favorites.has_value()) {
            for (auto const& favorite : saved_favorites->values()) {
                if (!favorite.is_object())
                    continue;
                auto url = favorite.as_object().get_string("url"sv);
                if (!url.has_value() || url->is_empty())
                    continue;
                favorite_urls.set(*url);
                auto parsed = URL::Parser::basic_parse(*url);
                if (parsed.has_value()) {
                    favorite_urls.set(parsed->serialize());
                    if (auto normalized = WebView::normalize_url_for_history(*parsed); normalized.has_value())
                        favorite_urls.set(*normalized);
                }
            }
        }
    } else {
        auto& bookmarks = Application::bookmark_store();
        ReadonlySpan<BookmarkItem> selected_items;
        auto selected_folder_id = settings_object.get_string("favoritesFolderId"sv);
        if (selected_folder_id.has_value()) {
            auto folder = bookmarks.find_item_by_id(*selected_folder_id);
            if (folder.has_value() && folder->is_folder())
                selected_items = folder->folder().children;
        } else {
            selected_items = bookmarks.root_items();
        }
        collect_favorite_urls(selected_items, favorite_urls);
    }

    auto since = AK::UnixDateTime::now() - AK::Duration::from_seconds(MOST_VISITED_WINDOW_SECONDS);
    auto candidates = Application::history_store().top_visited_since(since, MAX_MOST_VISITED, favorite_urls, MAX_FAVORITE_URL_BYTES);

    JsonArray most_visited;
    size_t favicon_bytes = 0;
    for (auto const& entry : candidates) {
        JsonObject item;
        auto title = entry.title.value_or(entry.url);
        if (title.bytes().size() > MAX_FAVORITE_TITLE_BYTES)
            title = entry.url;
        item.set("title"sv, move(title));
        item.set("url"sv, entry.url);

        if (entry.favicon_png.has_value() && entry.favicon_png->size() <= MAX_FAVICON_BYTES && entry.favicon_png->size() <= MAX_TOTAL_FAVICON_BYTES - favicon_bytes) {
            if (auto encoded = encode_base64(entry.favicon_png->bytes()); !encoded.is_error()) {
                item.set("icon"sv, MUST(String::formatted("data:image/png;base64,{}", encoded.value())));
                favicon_bytes += entry.favicon_png->size();
            }
        }
        most_visited.must_append(move(item));
    }

    JsonObject result;
    result.set("mostVisited"sv, move(most_visited));
    if (!message_within_limit(result)) {
        send_empty("Most visited list exceeds its size limit"_string);
        return;
    }
    send_message("dashboardMostVisited"_string, move(result));
}

void NewTabPage::open_dashboard_url(JsonValue const& data)
{
    auto send_result = [&](bool success, StringView message) {
        JsonObject result;
        result.set("success"sv, success);
        if (!message.is_empty())
            result.set("message"sv, message);
        send_message("dashboardUrlOpened"_string, move(result));
    };

    if (!data.is_object() || data.as_object().size() != 1) {
        send_result(false, "Open request is invalid"sv);
        return;
    }
    auto url_text = data.as_object().get_string("url"sv);
    if (!url_text.has_value() || url_text->is_empty() || url_text->bytes().size() > MAX_FAVORITE_URL_BYTES) {
        send_result(false, "Address is missing or too long"sv);
        return;
    }
    auto url = URL::Parser::basic_parse(*url_text);
    if (!url.has_value() || !url->scheme().is_one_of("http"sv, "https"sv, "file"sv)) {
        send_result(false, "Only saved web addresses can be opened from this list"sv);
        return;
    }
    if (!consume_user_activation()) {
        send_result(false, "Open a page from a fresh dashboard click"sv);
        return;
    }
    auto owner = resolve_owner();
    if (!owner.has_value()) {
        send_result(false, "This dashboard is no longer attached to its browser tab"sv);
        return;
    }
    owner->tab->view().open_url_in_new_tab(url.release_value(), Web::HTML::ActivateTab::No);
    send_result(true, {});
}

}
