/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Base64.h>
#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/NumericLimits.h>
#include <AK/Time.h>
#include <cmath>
#include <LibDatabase/Database.h>
#include <LibWebView/Application.h>
#include <LibWebView/BookmarkStore.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/DashboardStore.h>
#include <LibWebView/FaviconStore.h>
#include <LibWebView/Profile.h>
#include <LibWebView/ProcessSnapshot.h>
#include <LibWebView/Settings.h>
#include <LibWebView/ViewImplementation.h>
#include <LibWebView/WebContentClient.h>
#include <LibWebView/WebContentPage.h>
#include <LibWebView/WebUI/NewTabUI.h>

namespace WebView {

static constexpr size_t MAX_FAVORITE_CARDS = 100;
static constexpr size_t MAX_FOLDER_CHOICES = 256;
static constexpr size_t MAX_FOLDER_DEPTH = 32;
static constexpr size_t MAX_FAVICON_BYTES = 8 * 1024;
static constexpr size_t MAX_TOTAL_FAVICON_BYTES = 256 * 1024;
static constexpr size_t MAX_FAVORITE_URL_BYTES = 2048;
static constexpr size_t MAX_FAVORITE_TITLE_BYTES = 512;
static constexpr size_t MAX_DASHBOARD_MESSAGE_BYTES = 1024 * 1024;

static String error_text(StringView operation, Error const& error)
{
    return MUST(String::formatted("{}: {}", operation, error));
}

static JsonObject revisioned_error(u64 revision, String message)
{
    JsonObject error;
    error.set("revision"sv, revision);
    error.set("message"sv, move(message));
    return error;
}

static String bookmark_title(BookmarkItem::Bookmark const& bookmark)
{
    if (bookmark.title.has_value() && !bookmark.title->is_empty())
        return *bookmark.title;
    return bookmark.url.serialize();
}

static bool can_display_favorite(BookmarkItem::Bookmark const& bookmark)
{
    auto scheme = bookmark.url.scheme();
    return scheme.is_one_of("http"sv, "https"sv, "file"sv);
}

static void append_folder_choices(ReadonlySpan<BookmarkItem> items, JsonArray& folders, size_t depth, size_t& count)
{
    if (depth >= MAX_FOLDER_DEPTH || count >= MAX_FOLDER_CHOICES)
        return;
    for (auto const& item : items) {
        if (!item.is_folder())
            continue;
        if (item.id.bytes().size() > 128)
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

static void append_favorites(ReadonlySpan<BookmarkItem> items, JsonArray& favorites, size_t& total, size_t& favicon_bytes)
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
            if (auto* favicon_store = Application::default_session().favicon_store.ptr()) {
                auto png = favicon_store->favicon_png(*bookmark.favicon_hash);
                if (png.has_value() && png->size() <= MAX_FAVICON_BYTES && png->size() <= MAX_TOTAL_FAVICON_BYTES - favicon_bytes) {
                    if (auto encoded = encode_base64(png->bytes()); !encoded.is_error())
                        favorite.set("icon"sv, MUST(String::formatted("data:image/png;base64,{}", encoded.value())));
                    favicon_bytes += png->size();
                }
            }
        }
        favorites.must_append(move(favorite));
    }
}

static void append_favorite_data(JsonObject& result, JsonObject const& settings, bool private_session)
{
    JsonArray favorites;
    JsonArray folders;
    size_t total = 0;
    size_t favicon_bytes = 0;

    if (!private_session) {
        auto& bookmarks = Application::bookmark_store();
        ReadonlySpan<BookmarkItem> selected_items;
        auto selected_folder_id = settings.get_string("favoritesFolderId"sv);
        bool selected_folder_valid = !selected_folder_id.has_value();
        if (selected_folder_id.has_value()) {
            auto folder = bookmarks.find_item_by_id(*selected_folder_id);
            if (!folder.has_value() || !folder->is_folder()) {
                result.set("favoritesError"sv, "Selected bookmarks folder is unavailable"sv);
            } else {
                selected_items = folder->folder().children;
                selected_folder_valid = true;
            }
        } else {
            selected_items = bookmarks.root_items();
        }
        if (selected_folder_valid)
            append_favorites(selected_items, favorites, total, favicon_bytes);
        size_t folder_count = 0;
        append_folder_choices(bookmarks.root_items(), folders, 0, folder_count);
    }

    result.set("favorites"sv, move(favorites));
    result.set("favoriteCount"sv, total);
    result.set("favoritesTruncated"sv, total > result.get_array("favorites"sv)->size());
    result.set("folders"sv, move(folders));
}

static bool message_within_limit(JsonObject const& message)
{
    auto serialized = message.serialized();
    return serialized.bytes().size() <= MAX_DASHBOARD_MESSAGE_BYTES;
}

Optional<DashboardStore&> NewTabUI::ensure_dashboard_store()
{
    auto* page = client().page(page_id());
    if (!page) {
        async_send_message("dashboardError"sv, "Dashboard page is no longer available"sv);
        return {};
    }

    auto& session = page->view().session();
    if (!session.dashboard_store) {
        ErrorOr<NonnullRefPtr<Database::Database>> database = session.is_private() == IsPrivate::Yes
            ? Database::Database::create_memory_backed()
            : Database::Database::create(Application::profile().paths().data, "Dashboard"sv);
        if (database.is_error()) {
            async_send_message("dashboardError"sv, error_text("Unable to open dashboard settings"sv, database.error()));
            return {};
        }

        auto migration = DashboardStore::migrate_schema(*database.value());
        if (migration.is_error()) {
            async_send_message("dashboardError"sv, error_text("Unable to migrate dashboard settings"sv, migration.error()));
            return {};
        }

        auto store = DashboardStore::create(database.release_value());
        if (store.is_error()) {
            async_send_message("dashboardError"sv, error_text("Unable to initialize dashboard settings"sv, store.error()));
            return {};
        }
        session.dashboard_store = store.release_value();
    }
    return *session.dashboard_store;
}

void NewTabUI::register_interfaces()
{
    register_interface("loadDashboard"sv, [this](auto const&) { load_dashboard(); });
    register_interface("saveDashboard"sv, [this](auto const& data) { save_dashboard(data); });
    register_interface("resetDashboard"sv, [this](auto const& data) { reset_dashboard(data); });
    register_interface("getDashboardStats"sv, [this](auto const&) { get_dashboard_stats(); });
}

void NewTabUI::bookmarks_changed()
{
    if (!has_client())
        return;
    auto store = ensure_dashboard_store();
    if (!store.has_value())
        return;
    auto settings = store->load();
    if (settings.is_error())
        return;
    auto* page = client().page(page_id());
    if (!page)
        return;
    JsonObject result;
    append_favorite_data(result, settings.value(), page->view().session().is_private() == IsPrivate::Yes);
    if (message_within_limit(result))
        async_send_message("dashboardFavorites"sv, move(result));
}

void NewTabUI::load_dashboard()
{
    auto store = ensure_dashboard_store();
    if (!store.has_value())
        return;

    auto settings = store->load();
    if (settings.is_error()) {
        async_send_message("dashboardError"sv, error_text("Unable to load dashboard settings; use Reset to recover"sv, settings.error()));
        return;
    }

    auto* page = client().page(page_id());
    if (!page)
        return;
    auto& session = page->view().session();
    auto private_session = session.is_private() == IsPrivate::Yes;
    JsonObject result;
    result.set("settings"sv, settings.value());
    result.set("private"sv, private_session);
    append_favorite_data(result, settings.value(), private_session);
    if (!message_within_limit(result)) {
        async_send_message("dashboardError"sv, "Dashboard response exceeds its size limit"sv);
        return;
    }
    async_send_message("dashboardLoaded"sv, move(result));
}

void NewTabUI::save_dashboard(JsonValue const& data)
{
    auto store = ensure_dashboard_store();
    if (!store.has_value())
        return;
    if (!data.is_object() || data.as_object().size() != 2) {
        async_send_message("dashboardError"sv, revisioned_error(0, "Dashboard save request is invalid"_string));
        return;
    }
    auto revision = data.as_object().get_integer<u64>("revision"sv);
    auto settings = data.as_object().get("settings"sv);
    if (!revision.has_value() || *revision == 0 || !settings.has_value() || !settings->is_object()) {
        async_send_message("dashboardError"sv, revisioned_error(revision.value_or(0), "Dashboard save request is invalid"_string));
        return;
    }
    if (*revision <= m_last_dashboard_revision) {
        async_send_message("dashboardError"sv, revisioned_error(*revision, "This dashboard save is stale"_string));
        return;
    }

    if (auto folder_id = settings->as_object().get_string("favoritesFolderId"sv); folder_id.has_value()) {
        auto* page = client().page(page_id());
        if (!page)
            return;
        if (page->view().session().is_private() == IsPrivate::No) {
            auto folder = Application::bookmark_store().find_item_by_id(*folder_id);
            if (!folder.has_value() || !folder->is_folder()) {
                async_send_message("dashboardError"sv, revisioned_error(*revision, "Choose an existing bookmarks folder"_string));
                return;
            }
        }
    }

    auto result = store->save(*settings);
    if (result.is_error()) {
        async_send_message("dashboardError"sv, revisioned_error(*revision, error_text("Unable to save dashboard settings"sv, result.error())));
        return;
    }
    m_last_dashboard_revision = *revision;
    JsonObject acknowledgement;
    acknowledgement.set("revision"sv, *revision);
    async_send_message("dashboardSaved"sv, move(acknowledgement));

    auto* page = client().page(page_id());
    if (!page)
        return;
    JsonObject favorites;
    favorites.set("revision"sv, *revision);
    append_favorite_data(favorites, settings->as_object(), page->view().session().is_private() == IsPrivate::Yes);
    if (message_within_limit(favorites))
        async_send_message("dashboardFavorites"sv, move(favorites));
}

void NewTabUI::reset_dashboard(JsonValue const& data)
{
    auto store = ensure_dashboard_store();
    if (!store.has_value())
        return;
    if (!data.is_object() || data.as_object().size() != 1) {
        async_send_message("dashboardError"sv, revisioned_error(0, "Dashboard reset request is invalid"_string));
        return;
    }
    auto revision = data.as_object().get_integer<u64>("revision"sv);
    if (!revision.has_value() || *revision == 0 || *revision <= m_last_dashboard_revision) {
        async_send_message("dashboardError"sv, revisioned_error(revision.value_or(0), "Dashboard reset request is stale"_string));
        return;
    }
    auto result = store->reset();
    if (result.is_error()) {
        async_send_message("dashboardError"sv, revisioned_error(*revision, error_text("Unable to reset dashboard settings"sv, result.error())));
        return;
    }
    m_last_dashboard_revision = *revision;
    JsonObject acknowledgement;
    acknowledgement.set("revision"sv, *revision);
    auto settings = DashboardStore::defaults();
    acknowledgement.set("settings"sv, settings);
    auto* page = client().page(page_id());
    if (!page)
        return;
    bool private_session = page->view().session().is_private() == IsPrivate::Yes;
    acknowledgement.set("private"sv, private_session);
    append_favorite_data(acknowledgement, settings, private_session);
    if (!message_within_limit(acknowledgement)) {
        async_send_message("dashboardError"sv, revisioned_error(*revision, "Dashboard response exceeds its size limit"_string));
        return;
    }
    async_send_message("dashboardReset"sv, move(acknowledgement));
}

void NewTabUI::get_dashboard_stats()
{
    auto* page = client().page(page_id());
    if (!page)
        return;
    auto& session = page->view().session();

    static Optional<MonotonicTime> last_process_sample;
    static double cached_cpu_percent = 0;
    static u64 cached_memory_bytes = 0;
    if (!last_process_sample.has_value() || MonotonicTime::now() - *last_process_sample >= AK::Duration::from_seconds(1)) {
        double cpu_percent = 0;
        u64 memory_bytes = 0;
        HashTable<u64> seen_children;
        for (auto const& process : process_snapshots(Application::process_manager())) {
            if (seen_children.set(process.child_id) != HashSetResult::InsertedNewEntry)
                continue;
            if (std::isfinite(process.cpu_percent) && process.cpu_percent >= 0) {
                auto updated_cpu_percent = cpu_percent + process.cpu_percent;
                if (std::isfinite(updated_cpu_percent))
                    cpu_percent = updated_cpu_percent;
            }
            if (process.memory_usage_bytes > NumericLimits<u64>::max() - memory_bytes)
                memory_bytes = NumericLimits<u64>::max();
            else
                memory_bytes += process.memory_usage_bytes;
        }
        cached_cpu_percent = cpu_percent;
        cached_memory_bytes = memory_bytes;
        last_process_sample = MonotonicTime::now();
    }

    size_t live_view_count = 0;
    ViewImplementation::for_each_view([&](ViewImplementation& view) {
        if (&view.session() == &session)
            ++live_view_count;
        return IterationDecision::Continue;
    });

    auto const& tab_model = session.tab_model();
    auto lifecycle_counts = tab_model.lifecycle_counts();
    bool lifecycle_data_available = tab_model.revision() > 0;
    auto const& host_registry = session.tab_host_registry();

    size_t enabled_lists = 0;
    for (auto const& list : Application::settings().content_blocker_lists()) {
        if (list.enabled)
            ++enabled_lists;
    }

    JsonObject stats;
    stats.set("label"sv, "Whole-browser process usage (shared estimate), not per-tab memory"sv);
    stats.set("cpuPercent"sv, cached_cpu_percent);
    stats.set("memoryBytes"sv, cached_memory_bytes);
    stats.set("liveViewCount"sv, live_view_count);
    stats.set("logicalTabCount"sv, lifecycle_data_available ? JsonValue(lifecycle_counts.logical_tab_count) : JsonValue {});
    stats.set("dormantTabCount"sv, lifecycle_data_available ? JsonValue(lifecycle_counts.dormant_tab_count) : JsonValue {});
    stats.set("loadingTabCount"sv, lifecycle_data_available ? JsonValue(lifecycle_counts.loading_tab_count) : JsonValue {});
    stats.set("liveTabCount"sv, lifecycle_data_available ? JsonValue(lifecycle_counts.live_tab_count) : JsonValue {});
    stats.set("hibernatingTabCount"sv, lifecycle_data_available ? JsonValue(lifecycle_counts.hibernating_tab_count) : JsonValue {});
    stats.set("hibernatedTabCount"sv, lifecycle_data_available ? JsonValue(lifecycle_counts.hibernated_tab_count) : JsonValue {});
    stats.set("failedTabCount"sv, lifecycle_data_available ? JsonValue(lifecycle_counts.failed_tab_count) : JsonValue {});
    stats.set("stackCount"sv, lifecycle_data_available ? JsonValue(lifecycle_counts.stack_count) : JsonValue {});
    stats.set("materializedHostCount"sv, host_registry.host_count());
    stats.set("pendingHostCount"sv, host_registry.pending_load_count());
    stats.set("contentBlockingEnabled"sv, Application::settings().content_blocker_enabled());
    stats.set("enabledSubscriptionCount"sv, enabled_lists);
    stats.set("blockedRequestCount"sv, JsonValue {});
    async_send_message("dashboardStats"sv, move(stats));
}

}
