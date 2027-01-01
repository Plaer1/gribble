/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <AK/HashMap.h>
#include <AK/HashTable.h>
#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <AK/OwnPtr.h>
#include <AK/RefPtr.h>
#include <AK/Vector.h>
#include <Hub/DownloadPreferences.h>
#include <LibCore/Timer.h>
#include <LibTorrent/TorrentEngine.h>
#include <LibWebView/FileDownloader.h>

namespace Hub {

class View;

// Hub-owned queue state. Callers pass a live View so privacy/session identity is always derived
// from native state, never from a request field.
class DownloadCenter {
public:
    using ChangeCallback = Function<void(JsonValue)>;

    static DownloadCenter& the();

    void initialize_after_connection();
    DownloadPreferences const& preferences_for(WebView::IsPrivate) const;
    void remember_save_directory(WebView::IsPrivate, String);
    void flush_before_shutdown();
    JsonValue request(JsonObject const&, View const&);
    void did_download_change(WebView::FileDownloader::Download const&);
    void did_download_remove(u64, WebView::IsPrivate);
    void discard_private_queue();
    bool reserves_destination(StringView) const;
    void set_change_callback(ChangeCallback callback) { m_on_change = move(callback); }

private:
    DownloadCenter();

    struct Preferences : DownloadPreferences {
        u32 global_limit { 4 };
        u32 per_host_limit { 2 };
        bool start_paused { false };
        bool completion_notifications { true };
        bool sound_notifications { false };
        bool show_url { true };
        bool show_tooltips { true };
        bool remove_missing_on_start { false };
        bool open_manager_on_queue { true };
        JsonObject table_layout;
        String scope { "current"_string };
        bool include_links { true };
        bool include_media { true };
        bool include_text { true };
        String query;
        String query_mode { "text"_string };
        bool inverted { false };
        u8 retry_count { 5 };
        u32 retry_delay_ms { 1000 };
        JsonObject host_limits;
        String conflict { "uniquify"_string };
        String directory;
        Optional<JsonArray> presets;
        Vector<String> enabled_preset_ids;
        String mask { "*name*.*ext*"_string };
        String subfolder;
        Vector<String> recent_directories;
        Vector<String> recent_masks;
        u32 next_batch { 1 };
        u32 current_batch { 0 };
        // Toolbar downloads-popover height in pixels; 0 means "fit up to four rows".
        u32 toolbar_popover_height { 0 };
    };

    struct Torrent {
        AK_ALLOC_WITH_KMALLOC;
        // The source may contain tracker credentials. Never include it in UI snapshots or exports.
        String source;
        JsonArray selection;
        JsonObject details;
        String token;
        bool did_notify { false };
        bool can_recheck { false };
        bool paused_in_engine { false };
        MonotonicTime next_checkpoint;
    };
    struct Job {
        OwnPtr<Torrent> torrent;
        bool transferring() const { return state == "running"sv || state == "checking"sv || state == "resolving"sv; }
        bool active() const { return transferring() || state == "seeding"sv; }
        bool completed() const { return state == "complete"sv || state == "seeding"sv; }
        String id;
        WebView::IsPrivate is_private { WebView::IsPrivate::No };
        URL::URL url;
        String destination;
        String destination_root;
        String relative_path;
        String user_agent;
        String state { "queued"_string };
        JsonObject candidate;
        Optional<u64> download_id;
        Optional<u64> total_size;
        u32 queue_batch { 0 };
        u64 order { 0 };
        String error;
        bool started { false };
        bool force_start { false };
        bool may_replace_destination { false };
    };

    struct Preview {
        u64 view_id;
        String source;
        MonotonicTime expires;
    };
    struct TorrentSession {
        GribbleTorrentEngine* engine { nullptr };
        HashMap<String, Preview> previews;
        ~TorrentSession();
        void reset();
        JsonObject call(StringView op, String const& token, JsonObject options = {});
        void release(Torrent&);
    };
    static bool valid_torrent_source(StringView);
    static bool valid_torrent_identity(JsonObject const&);
    static bool is_absolute_download_path(StringView);
    static ErrorOr<ByteString> canonical_download_directory(StringView);
    static bool is_safe_relative_path(StringView);
    static bool is_job_destination_still_safe(StringView root, StringView relative_path, StringView expected_destination);
    JsonObject torrent_request(String const& operation, JsonObject const&, View const&);
    TorrentSession& torrents(WebView::IsPrivate);
    void update_torrent_settings(WebView::IsPrivate);
    void start_torrent(Job&);
    void tick_torrents();
    void checkpoint_torrents_before_shutdown();
    void ensure_torrent_timer();
    bool stop_torrent(Job&, StringView action);
    void fail_torrent(Job&, String const&);
    void transfer_torrent(Job&);

    Vector<size_t> ordered_job_indexes(WebView::IsPrivate) const;
    JsonObject toolbar_summary(WebView::IsPrivate) const;
    JsonValue make_snapshot(WebView::IsPrivate, bool compact = false) const;
    ErrorOr<void> load_persistent_state();
    ErrorOr<void> persist_normal_state() const;
    void pump(WebView::IsPrivate);
    ErrorOr<Optional<LexicalPath>> update_job_from_response(StringView job_id, WebView::IsPrivate, URL::URL const&, HTTP::HeaderList const&);
    void changed(WebView::IsPrivate, bool persist);
    void dispatch_pending_change_events();
    void flush_pending_persistence();
    void rebuild_job_indexes();
    void index_job_download(StringView job_id, u64 download_id, WebView::IsPrivate);
    void unindex_job_download(u64 download_id, WebView::IsPrivate);
    Job* find_job(StringView id, WebView::IsPrivate);
    Job* find_job_for_download(u64 id, WebView::IsPrivate);

    Vector<Job> m_jobs;
    HashMap<String, size_t> m_job_indexes;
    HashMap<u64, size_t> m_normal_download_indexes;
    HashMap<u64, size_t> m_private_download_indexes;
    Preferences m_normal_preferences;
    Preferences m_private_preferences;
    Optional<u64> m_private_session_id;
    String m_state_path;
    ChangeCallback m_on_change;
    TorrentSession m_normal_torrents;
    TorrentSession m_private_torrents;
    RefPtr<Core::Timer> m_torrent_timer;
    RefPtr<Core::Timer> m_change_timer;
    RefPtr<Core::Timer> m_persist_timer;
    bool m_normal_persist_pending { false };
    u64 m_normal_revision { 0 };
    u64 m_private_revision { 0 };
    HashMap<u64, WebView::FileDownloader::DownloadStatus> m_normal_native_statuses;
    HashMap<u64, WebView::FileDownloader::DownloadStatus> m_private_native_statuses;
    HashTable<u64> m_remove_native_when_inactive;
    HashTable<u64> m_native_cleanup_ready;
    bool m_normal_pump_after_notification { false };
    bool m_private_pump_after_notification { false };
    bool m_normal_change_pending { false };
    bool m_private_change_pending { false };
    bool m_dispatching { false };
    size_t m_pump_suppression_depth { 0 };
    bool m_pump_again { false };
    bool m_normal_pump_again { false };
    bool m_private_pump_again { false };
    bool m_initialized_after_connection { false };
    u32 m_normal_completed_pending { 0 };
    u32 m_private_completed_pending { 0 };
    String m_persistence_error;
};

}
