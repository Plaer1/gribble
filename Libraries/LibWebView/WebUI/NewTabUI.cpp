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
static constexpr size_t MAX_DASHBOARD_STACK_SUMMARIES = 64;
static constexpr size_t MAX_DASHBOARD_STACK_SCAN_ITEMS = 8192;
static constexpr size_t MAX_DASHBOARD_STACK_DEPTH = 64;
static constexpr size_t MAX_DASHBOARD_STACK_TITLE_BYTES = 512;
static constexpr u64 MAX_SAFE_WEBUI_REQUEST_ID = 9'007'199'254'740'991ULL;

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

static Optional<u64> parse_dashboard_revision(JsonObject const& object, StringView key)
{
    auto text = object.get_string(key);
    if (!text.has_value() || text->is_empty() || text->bytes().size() > 20)
        return {};
    auto revision = text->bytes_as_string_view().to_number<u64>();
    if (!revision.has_value())
        return {};
    auto canonical = String::formatted("{}", revision.value());
    if (canonical.is_error() || canonical.value() != text.value())
        return {};
    return revision.value();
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

static void append_stack_summaries(JsonObject& stats, BrowsingSession const& session, ViewImplementation const& view)
{
    JsonArray summaries;
    bool available = false;
    bool truncated = false;
    auto const& model = session.tab_model();

    auto tab_id = view.session_tab_id();
    auto const* tab = tab_id.has_value() ? model.tab(*tab_id) : nullptr;
    if (tab && tab->window_id > 0) {
        available = true;
        struct PendingItem {
            ModelItemId item;
            Optional<StackId> parent_stack;
            size_t depth { 0 };
        };

        Vector<PendingItem> pending;
        size_t visited_items = 0;
        auto append_children = [&](Optional<StackId> parent, Optional<StackId> parent_stack, size_t depth) {
            auto queued_and_visited = min(MAX_DASHBOARD_STACK_SCAN_ITEMS, pending.size() + visited_items);
            auto remaining = MAX_DASHBOARD_STACK_SCAN_ITEMS - queued_and_visited;
            auto total_children = model.child_count(tab->window_id, parent);
            if (remaining == 0) {
                truncated |= total_children > 0;
                return;
            }
            auto page = model.children_page(tab->window_id, parent, 0, remaining);
            if (page.has_more)
                truncated = true;
            for (auto it = page.items.rbegin(); it != page.items.rend(); ++it)
                pending.append({ *it, parent_stack, depth });
        };

        append_children({}, {}, 0);
        while (!pending.is_empty()) {
            if (visited_items >= MAX_DASHBOARD_STACK_SCAN_ITEMS) {
                truncated = true;
                break;
            }
            auto current = pending.take_last();
            ++visited_items;
            if (current.item.kind != ModelItemId::Kind::Stack)
                continue;

            StackId stack_id { current.item.value };
            auto const* stack = model.stack(stack_id);
            if (!stack || stack->window_id != tab->window_id)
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
            if (stack->name.bytes().size() <= MAX_DASHBOARD_STACK_TITLE_BYTES)
                summary.set("title"sv, stack->name);
            else
                summary.set("title"sv, "Untitled stack (long title omitted)"sv);
            summary.set("directChildCount"sv, model.child_count(tab->window_id, stack_id));
            summary.set("descendantCount"sv, model.descendant_count(stack_id));
            summary.set("collapsed"sv, stack->collapsed);
            summaries.must_append(move(summary));

            if (current.depth >= MAX_DASHBOARD_STACK_DEPTH) {
                auto remaining = MAX_DASHBOARD_STACK_SCAN_ITEMS - min(MAX_DASHBOARD_STACK_SCAN_ITEMS, pending.size() + visited_items);
                auto children = model.children_page(tab->window_id, stack_id, 0, remaining);
                if (children.has_more || any_of(children.items, [](auto const& child) { return child.kind == ModelItemId::Kind::Stack; }))
                    truncated = true;
                continue;
            }
            append_children(stack_id, stack_id, current.depth + 1);
        }
    }

    stats.set("stackSummariesAvailable"sv, available);
    stats.set("stackSummariesTruncated"sv, truncated);
    stats.set("stackSummaries"sv, move(summaries));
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
    register_interface("getDashboardStats"sv, [this](auto const& data) {
        get_dashboard_stats(data.is_object() && data.as_object().get_bool("includeStackSummaries"sv).value_or(false));
    });
    register_interface("activateDashboardStack"sv, [this](auto const& data) { activate_stack(data); });
    register_interface("openDashboardBookmarkFolderAsStack"sv, [this](auto const& data) { open_bookmark_folder_as_stack(data); });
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

    auto state = store->load_state();
    if (state.is_error()) {
        JsonObject error;
        error.set("message"sv, error_text("Unable to load dashboard settings; use Reset to recover"sv, state.error()));
        if (auto revision = store->current_revision(); !revision.is_error())
            error.set("storeRevision"sv, MUST(String::formatted("{}", revision.value())));
        async_send_message("dashboardError"sv, move(error));
        return;
    }

    auto* page = client().page(page_id());
    if (!page)
        return;
    auto& session = page->view().session();
    auto private_session = session.is_private() == IsPrivate::Yes;
    JsonObject result;
    result.set("settings"sv, state.value().settings);
    result.set("private"sv, private_session);
    result.set("storeRevision"sv, MUST(String::formatted("{}", state.value().revision)));
    append_favorite_data(result, state.value().settings, private_session);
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
    if (!data.is_object() || data.as_object().size() != 3) {
        async_send_message("dashboardError"sv, revisioned_error(0, "Dashboard save request is invalid"_string));
        return;
    }
    auto revision = parse_dashboard_revision(data.as_object(), "revision"sv);
    auto expected_revision = parse_dashboard_revision(data.as_object(), "expectedRevision"sv);
    auto settings = data.as_object().get("settings"sv);
    if (!revision.has_value() || *revision == 0 || *revision <= m_last_dashboard_request_revision || !expected_revision.has_value() || !settings.has_value() || !settings->is_object()) {
        async_send_message("dashboardError"sv, revisioned_error(revision.value_or(0), "Dashboard save request is invalid"_string));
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

    auto result = store->save(*settings, *expected_revision);
    if (result.is_error()) {
        async_send_message("dashboardError"sv, revisioned_error(*revision, error_text("Unable to save dashboard settings"sv, result.error())));
        return;
    }
    if (!result.value().updated) {
        JsonObject conflict = revisioned_error(*revision, "Dashboard settings changed in another tab. Reload to review before saving."_string);
        conflict.set("storeRevision"sv, MUST(String::formatted("{}", result.value().revision)));
        conflict.set("conflict"sv, true);
        async_send_message("dashboardError"sv, move(conflict));
        return;
    }
    m_last_dashboard_request_revision = *revision;
    JsonObject acknowledgement;
    acknowledgement.set("revision"sv, MUST(String::formatted("{}", *revision)));
    acknowledgement.set("storeRevision"sv, MUST(String::formatted("{}", result.value().revision)));
    async_send_message("dashboardSaved"sv, move(acknowledgement));

    auto* page = client().page(page_id());
    if (!page)
        return;
    JsonObject favorites;
    favorites.set("revision"sv, MUST(String::formatted("{}", *revision)));
    favorites.set("storeRevision"sv, MUST(String::formatted("{}", result.value().revision)));
    append_favorite_data(favorites, settings->as_object(), page->view().session().is_private() == IsPrivate::Yes);
    if (message_within_limit(favorites))
        async_send_message("dashboardFavorites"sv, move(favorites));
}

void NewTabUI::reset_dashboard(JsonValue const& data)
{
    auto store = ensure_dashboard_store();
    if (!store.has_value())
        return;
    if (!data.is_object() || data.as_object().size() != 2) {
        async_send_message("dashboardError"sv, revisioned_error(0, "Dashboard reset request is invalid"_string));
        return;
    }
    auto revision = parse_dashboard_revision(data.as_object(), "revision"sv);
    auto expected_revision = parse_dashboard_revision(data.as_object(), "expectedRevision"sv);
    if (!revision.has_value() || *revision == 0 || *revision <= m_last_dashboard_request_revision || !expected_revision.has_value()) {
        async_send_message("dashboardError"sv, revisioned_error(revision.value_or(0), "Dashboard reset request is stale"_string));
        return;
    }
    auto result = store->reset(*expected_revision);
    if (result.is_error()) {
        async_send_message("dashboardError"sv, revisioned_error(*revision, error_text("Unable to reset dashboard settings"sv, result.error())));
        return;
    }
    if (!result.value().updated) {
        JsonObject conflict = revisioned_error(*revision, "Dashboard settings changed in another tab. Reload to review before resetting."_string);
        conflict.set("storeRevision"sv, MUST(String::formatted("{}", result.value().revision)));
        conflict.set("conflict"sv, true);
        async_send_message("dashboardError"sv, move(conflict));
        return;
    }
    m_last_dashboard_request_revision = *revision;
    JsonObject acknowledgement;
    acknowledgement.set("revision"sv, MUST(String::formatted("{}", *revision)));
    acknowledgement.set("storeRevision"sv, MUST(String::formatted("{}", result.value().revision)));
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

void NewTabUI::get_dashboard_stats(bool include_stack_summaries)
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
    stats.set("modelRevision"sv, MUST(String::formatted("{}", tab_model.revision())));
    if (include_stack_summaries)
        append_stack_summaries(stats, session, page->view());
    stats.set("materializedHostCount"sv, host_registry.host_count());
    stats.set("pendingHostCount"sv, host_registry.pending_load_count());
    stats.set("contentBlockingEnabled"sv, Application::settings().content_blocker_enabled());
    stats.set("enabledSubscriptionCount"sv, enabled_lists);
    stats.set("reportedBlockedDecisionCount"sv, MUST(String::formatted("{}", session.reported_blocked_decision_count())));
    stats.set("blockingStatisticsEpoch"sv, MUST(String::formatted("{}", session.content_blocking_statistics_epoch())));
    if (!message_within_limit(stats)) {
        stats.set("stackSummariesAvailable"sv, false);
        stats.set("stackSummariesTruncated"sv, true);
        stats.set("stackSummaries"sv, JsonArray {});
        if (!message_within_limit(stats)) {
            async_send_message("dashboardError"sv, "Dashboard statistics exceed their size limit"sv);
            return;
        }
    }
    async_send_message("dashboardStats"sv, move(stats));
}

void NewTabUI::activate_stack(JsonValue const& data)
{
    auto parse_decimal_identifier = [](JsonObject const& object, StringView key) -> Optional<i64> {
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
    };
    auto parse_unsigned_decimal_revision = [](JsonObject const& object, StringView key) -> Optional<u64> {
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
    };

    Optional<u64> request_id;
    Optional<i64> stack_id;
    Optional<i64> expected_window_id;
    Optional<u64> expected_revision;
    if (data.is_object()) {
        auto const& object = data.as_object();
        request_id = object.get_u64("requestId"sv);
        stack_id = parse_decimal_identifier(object, "stackId"sv);
        expected_window_id = parse_decimal_identifier(object, "windowId"sv);
        expected_revision = parse_unsigned_decimal_revision(object, "modelRevision"sv);
    }

    auto send_result = [&](bool success, StringView message) {
        JsonObject result;
        result.set("requestId"sv, request_id.value_or(0));
        result.set("success"sv, success);
        if (!message.is_empty())
            result.set("message"sv, message);
        async_send_message("dashboardStackActivationResult"sv, move(result));
    };

    if (!stack_id.has_value() || *stack_id <= 0 || !expected_window_id.has_value() || *expected_window_id <= 0 || !expected_revision.has_value()) {
        send_result(false, "This stack action is invalid; refresh the dashboard and try again"sv);
        return;
    }

    auto* page = client().page(page_id());
    if (!page) {
        send_result(false, "This dashboard page is no longer available"sv);
        return;
    }

    auto& view = page->view();
    auto& session = view.session();
    auto& model = session.tab_model();
    auto session_tab_id = view.session_tab_id();
    auto const* requesting_tab = session_tab_id.has_value() ? model.tab(*session_tab_id) : nullptr;
    if (!requesting_tab || requesting_tab->window_id != *expected_window_id || model.revision() != *expected_revision) {
        send_result(false, "The stack changed or belongs to another window; refresh the dashboard"sv);
        return;
    }

    auto const* stack = model.stack({ *stack_id });
    if (!stack || stack->window_id != requesting_tab->window_id) {
        send_result(false, "That stack is no longer available in this window"sv);
        return;
    }

    auto target = model.preferred_descendant(stack->id, MAX_DASHBOARD_STACK_SCAN_ITEMS);
    if (target.is_error() || !target.value().has_value()) {
        send_result(false, "This stack has no safely available tab to open"sv);
        return;
    }
    if (!view.on_activate_session_tab || !view.on_activate_session_tab(session, requesting_tab->window_id, *target.value())) {
        send_result(false, "The browser could not activate this stack in its current window"sv);
        return;
    }

    send_result(true, {});
}

void NewTabUI::open_bookmark_folder_as_stack(JsonValue const& data)
{
    Optional<u64> request_id;
    Optional<String> folder_id;
    Optional<String> mode;
    if (data.is_object()) {
        auto const& object = data.as_object();
        request_id = object.get_u64("requestId"sv);
        if (object.size() == 3) {
            if (auto value = object.get_string("folderId"sv); value.has_value())
                folder_id = *value;
            if (auto value = object.get_string("mode"sv); value.has_value())
                mode = *value;
        }
    }

    auto send_result = [&](u64 id, bool success, String message = {}) {
        JsonObject result;
        result.set("requestId"sv, id);
        result.set("success"sv, success);
        if (!message.is_empty())
            result.set("message"sv, move(message));
        async_send_message("dashboardBookmarkStackResult"sv, move(result));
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
    // Consume each structurally valid request ID before any mutation or callback. A replay cannot repeat a committed
    // import, even if the original reply was delayed or lost.
    m_last_bookmark_stack_request_id = *request_id;

    auto* page = client().page(page_id());
    if (!page) {
        send_result(*request_id, false, "This dashboard page is no longer available"_string);
        return;
    }

    auto& view = page->view();
    auto& session = view.session();
    if (session.is_private() == IsPrivate::Yes) {
        send_result(*request_id, false, "Opening shared bookmark folders is unavailable in private browsing"_string);
        return;
    }

    auto folder = Application::bookmark_store().find_item_by_id(*folder_id);
    if (!folder.has_value() || !folder->is_folder()) {
        send_result(*request_id, false, "This bookmark folder is no longer available"_string);
        return;
    }

    auto session_tab_id = view.session_tab_id();
    auto const* requesting_tab = session_tab_id.has_value() ? session.tab_model().tab(*session_tab_id) : nullptr;
    if (!requesting_tab || !view.on_open_bookmark_folder_as_stack) {
        send_result(*request_id, false, "This dashboard is not attached to an available browser window"_string);
        return;
    }

    auto opened = view.on_open_bookmark_folder_as_stack(session, requesting_tab->window_id, *session_tab_id, *folder_id, *mode == "foreground"sv);
    if (opened.is_error()) {
        send_result(*request_id, false, error_text("Unable to open bookmark folder as a stack"sv, opened.error()));
        return;
    }
    send_result(*request_id, true);
}

}
