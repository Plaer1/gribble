/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/Function.h>
#include <AK/HashMap.h>
#include <AK/NonnullOwnPtr.h>
#include <AK/Optional.h>
#include <AK/RefPtr.h>
#include <AK/Span.h>
#include <AK/String.h>
#include <AK/StringView.h>
#include <AK/Time.h>
#include <AK/Vector.h>
#include <LibCore/Timer.h>
#include <LibDatabase/Database.h>
#include <LibURL/URL.h>
#include <LibWebView/Export.h>
#include <LibWebView/HibernationProcessIdentity.h>
#include <LibWebView/SessionHistory.h>
#include <LibWebView/SessionHistorySnapshotStorage.h>
#include <LibWebView/SessionIds.h>
#include <LibWebView/StorageJar.h>
#include <LibWebView/TabModelSnapshot.h>

namespace WebView {

struct WEBVIEW_API HibernationStorageContentIdentity {
    u64 revision { 0 };
    String digest;

    bool operator==(HibernationStorageContentIdentity const&) const = default;
};

struct WEBVIEW_API HibernationCandidateTicket {
    SessionWindowId window_id { 0 };
    SessionTabId tab_id { 0 };
    u64 source_generation { 0 };
    u64 target_generation { 0 };
    u64 operation_nonce { 0 };
    HibernationVerifiedProcessIdentity source_process;
    i64 source_page_id { 0 };
    bool operator==(HibernationCandidateTicket const&) const = default;
};

enum class HibernationCandidatePhase : u8 {
    AwaitingRelease,
    Hibernated,
    PendingWake,
    LiveCheckpoint,
};

struct WEBVIEW_API HibernationCandidateRecord {
    HibernationCandidateTicket ticket;
    HibernationCandidatePhase phase { HibernationCandidatePhase::AwaitingRelease };
    SessionStorageSnapshot session_storage;
    u64 storage_revision { 0 };
    Optional<size_t> history_current_used_step_index;
    Optional<SessionHistorySnapshot> history;
    Optional<u64> wake_nonce;
    Optional<u64> wake_target_generation;
    Optional<HibernationVerifiedProcessIdentity> wake_process;
    Optional<i64> wake_page_id;
};

struct WEBVIEW_API HibernationCandidateSummary {
    HibernationCandidateTicket ticket;
    HibernationCandidatePhase phase { HibernationCandidatePhase::AwaitingRelease };
    HibernationStorageContentIdentity content_identity;
    size_t storage_payload_bytes { 0 };
    Optional<size_t> history_current_used_step_index;
    Optional<u64> wake_nonce;
    Optional<u64> wake_target_generation;
    Optional<HibernationVerifiedProcessIdentity> wake_process;
    Optional<i64> wake_page_id;
    Optional<i64> current_tab_window_id;
    Optional<i64> current_window_kind;
    String storage_payload_storage_class;
    Optional<size_t> current_topology_bytes;
    String current_topology_storage_class;
    Optional<size_t> pending_topology_bytes;
    String pending_topology_storage_class;
    bool pending_topology_matches_current { false };

    bool operator==(HibernationCandidateSummary const&) const = default;
};

struct WEBVIEW_API HibernationCandidatePage {
    Vector<HibernationCandidateSummary> candidates;
    Optional<SessionTabId> next_cursor;
};

struct WEBVIEW_API HibernationCandidateLoad {
    HibernationCandidateRecord candidate;
    TabModelSnapshot current_window_topology;
};

struct WEBVIEW_API HibernationWakeTicket {
    HibernationCandidateTicket candidate;
    u64 wake_nonce { 0 };
    u64 target_generation { 0 };
    HibernationStorageContentIdentity content_identity;
    bool operator==(HibernationWakeTicket const&) const = default;
};

// A window's normal (not maximized) geometry, plus whether it's maximized.
struct SessionWindowGeometry {
    i32 x { 0 };
    i32 y { 0 };
    i32 width { 0 };
    i32 height { 0 };
    bool maximized { false };

    bool operator==(SessionWindowGeometry const&) const = default;
};

struct ClosedSessionTab {
    URL::URL active_url;
    Optional<SessionHistorySnapshot> history;
    bool pinned { false };
};

struct ClosedSessionUnit {
    enum class Origin : i64 {
        CloseAction = 0,
        StartupRecovery = 1,
    };

    Vector<ClosedSessionTab> tabs;
    i64 active_tab_index { 0 };
    bool was_window { false };
    Optional<SessionWindowId> source_window_id;
    Optional<i64> source_tab_index;
    Origin origin { Origin::CloseAction };
    Optional<SessionWindowGeometry> geometry;
};

// A closed tab or window as a list of them shows it: the page its active tab was on, and when it closed.
struct RecentlyClosedSessionUnit {
    SessionWindowId id { 0 };
    URL::URL active_url;
    size_t tab_count { 0 };
    bool was_window { false };
    // Left open by a run that ended without closing it, rather than closed by the user.
    bool from_startup_recovery { false };
    UnixDateTime closed_at;
};

// What startup recovery does with the windows the last run left open.
enum class SessionLaunchPolicy : u8 {
    // Every leftover window becomes a closed unit on the Reopen Closed Window stack.
    None,
    // Each leftover window's pinned tabs come back in a window of their own, and the rest becomes a closed unit.
    PinnedOnly,
    // Every leftover window comes back whole.
    Everything,
};

// Persisted candidate normalization is deliberately opt-in. Ordinary callers keep the historical
// fail-closed behavior until the owning application has acquired its exclusive profile lock.
enum class HibernationStartupRecoveryMode : u8 {
    RefuseUnresolvedCandidates,
    RecoverCandidates,
};

struct RestoredSessionTab {
    SessionTabId tab_id { 0 };
    URL::URL url;
    bool pinned { false };
};

// A window that startup recovery kept open for the frontend to show, with its tabs in order.
struct RestoredSessionWindow {
    SessionWindowId window_id { 0 };
    Vector<RestoredSessionTab> tabs;
    i64 active_tab_index { 0 };
    Optional<SessionWindowGeometry> geometry;
};

// Persists live windows and tabs plus a bounded recently-closed stack. State updates coalesce; lifecycle mutations
// write through. At startup, recovery hands the windows the last run left open to the frontend, or to the closed stack,
// as its launch policy says.
class WEBVIEW_API SessionStore {
    AK_MAKE_NONCOPYABLE(SessionStore);
    AK_MAKE_NONMOVABLE(SessionStore);

public:
    AK_ALLOC_WITH_KMALLOC;

    class HibernationCandidateReader;

    // Complete durable topology for one side of a same-session window transfer.
    // The typed snapshot is validated and serialized by SessionStore; membership
    // and active-tab consistency are checked before transient or durable mutation.
    struct WindowTopologyCommit {
        SessionWindowId id { 0 };
        Vector<SessionTabId> ordered_tabs;
        Optional<SessionTabId> active_tab;
        TabModelSnapshot snapshot;
    };

    enum class IsActive {
        No,
        Yes,
    };

    struct TabOpened {
        Optional<SessionWindowId> window_id;
        URL::URL initial_url;
        Optional<i64> insertion_index;
        IsActive is_active { IsActive::No };
    };

    struct TabStateUpdate {
        SessionTabId tab_id { 0 };
        Optional<SessionHistorySnapshot> history;
        URL::URL url;
    };

    enum class KeepForReopening : u8 {
        No,
        Yes,
    };

    struct TabClosed {
        SessionTabId tab_id { 0 };
        UnixDateTime closed_at;
        KeepForReopening keep_for_reopening { KeepForReopening::Yes };
    };

    struct TabMoved {
        SessionTabId tab_id { 0 };
        SessionWindowId new_window_id { 0 };
        i64 ordinal { 0 };
    };

    struct TabOrderChanged {
        SessionWindowId window_id { 0 };
        Vector<SessionTabId> ordered_tabs;
    };

    struct WindowClosing {
        SessionWindowId window_id { 0 };
        i64 active_tab_index { 0 };
        UnixDateTime closed_at;
    };

    static ErrorOr<Database::MigrationOutcome> migrate_schema(Database::Database&, Database::MigrationMode = Database::MigrationMode::Apply);
    static ErrorOr<bool> has_persisted_hibernation_candidates(Database::Database&);

    static ErrorOr<NonnullOwnPtr<SessionStore>> create(Database::Database&, SessionLaunchPolicy = SessionLaunchPolicy::None, HibernationStartupRecoveryMode = HibernationStartupRecoveryMode::RefuseUnresolvedCandidates);
    static NonnullOwnPtr<SessionStore> create();

    ~SessionStore();

    ErrorOr<SessionWindowId> window_opened();
    // Reserve collision-free logical identities when a frontend cannot persist a
    // new item. These do not register a session row or promise crash recovery.
    ErrorOr<SessionWindowId> reserve_untracked_window_id();
    ErrorOr<SessionTabId> reserve_untracked_tab_id();
    ErrorOr<void> window_closing(WindowClosing);
    void window_detached(SessionWindowId);
    void window_activated(SessionWindowId);
    void window_geometry_changed(SessionWindowId, SessionWindowGeometry);
    ErrorOr<SessionTabId> tab_opened(TabOpened);
    void update_tab_state(TabStateUpdate);
    // Acknowledges that the caller captured this tab's renderer state and synchronously persisted it.
    // This does not capture renderer state or dispose a view.
    ErrorOr<void> commit_tab_state(TabStateUpdate);
    // Durable candidate bookkeeping only: these APIs do not authorize, stop, or release a host.
    ErrorOr<void> commit_hibernation_candidate(TabStateUpdate, HibernationCandidateTicket const&, TabModelSnapshot const&, SessionHistorySnapshot const&, SessionStorageSnapshot const&, Optional<HibernationCandidateTicket> replacing_live_checkpoint = {});
    ErrorOr<void> finalize_hibernation_release(HibernationCandidateTicket const&, TabModelSnapshot const&);
    ErrorOr<HibernationWakeTicket> begin_hibernation_wake(HibernationCandidateTicket const&, HibernationStorageContentIdentity const&, u64 wake_nonce, TabModelSnapshot const&);
    ErrorOr<void> bind_hibernation_wake_process(HibernationWakeTicket const&, HibernationVerifiedProcessIdentity const&, i64 page_id);
    ErrorOr<void> abort_unbound_hibernation_wake(HibernationWakeTicket const&);
    ErrorOr<void> abort_hibernation_wake_after_terminal(HibernationWakeTicket const&);
    ErrorOr<void> finalize_hibernation_wake(HibernationWakeTicket const&, HibernationVerifiedProcessIdentity const&, i64 page_id, TabModelSnapshot const&);
    ErrorOr<Vector<HibernationCandidateRecord>> hibernation_candidates() const;
    ErrorOr<Optional<HibernationCandidateLoad>> load_hibernation_candidate(SessionTabId) const;
    ErrorOr<size_t> clear_hibernation_candidate_storage_since(UnixDateTime);
    ErrorOr<size_t> clear_hibernation_candidate_storage_key(SessionTabId, String const& storage_key);
    ErrorOr<size_t> remove_hibernation_candidate_storage_item(SessionTabId, String const& storage_key, Utf16String const& item_key);
    ErrorOr<void> tab_closed(TabClosed);
    void tab_detached(SessionTabId);
    void tab_moved(TabMoved);
    ErrorOr<void> transfer_tabs_and_commit_topology(Vector<SessionTabId> const&, WindowTopologyCommit const& source, WindowTopologyCommit const& target);
    void tab_order_changed(TabOrderChanged);
    ErrorOr<void> save_tab_model_snapshot(SessionWindowId, StringView serialized_snapshot);
    ErrorOr<void> save_tab_model_snapshot(SessionWindowId, TabModelSnapshot const& snapshot);
    ErrorOr<Optional<String>> load_tab_model_snapshot(SessionWindowId);
    using TabModelSnapshotBuilder = Function<ErrorOr<String>(ReadonlySpan<SessionTabId>)>;
    using TypedTabModelSnapshotBuilder = Function<ErrorOr<TabModelSnapshot>(ReadonlySpan<SessionTabId>, Optional<TabModelSnapshot const&>)>;
    // The legacy callback receives allocated IDs and returns the serialized full proposed topology. This call uses
    // the guarded validation/commit path and publishes no new in-memory membership before the database commit.
    ErrorOr<Vector<SessionTabId>> append_tabs_with_model_snapshot(SessionWindowId, Vector<URL::URL> initial_urls, TabModelSnapshotBuilder);
    // The typed callback receives allocated IDs and the validated, borrowed prior topology (if one exists), and must
    // build the full proposed topology without retaining the snapshot reference or re-entering this store. It uses
    // the same guarded validation/commit path as the legacy API and never activates a tab.
    ErrorOr<Vector<SessionTabId>> append_tabs_with_typed_model_snapshot(SessionWindowId, Vector<URL::URL> initial_urls, TypedTabModelSnapshotBuilder);

    // A pin moves the tab into or out of the pinned tabs at the start of its window, so it's written at once, together
    // with the window's tab order: Launch restore depends on both. And a write that fails leaves the window's metadata
    // dirty, for the next flush to retry.
    ErrorOr<void> tab_pinned_changed(SessionTabId, bool pinned);
    void active_tab_changed(SessionTabId);
    void application_quitting();
    void application_quit_aborted();

    // How many runs in a row, ending with the one before this, ended without mark_clean_exit().
    u32 consecutive_unclean_exits() const { return m_consecutive_unclean_exits; }

    // Records that this run is ending normally. Only a normal teardown calls it, so a crash never records one.
    void mark_clean_exit();

    bool is_persistent() const { return m_persisted_storage.has_value(); }

    bool has_closed_units() const;
    ErrorOr<Optional<ClosedSessionUnit>> take_most_recently_closed();
    // The closed units, most recently closed first.
    Vector<RecentlyClosedSessionUnit> recently_closed_units(size_t limit) const;
    ErrorOr<Optional<ClosedSessionUnit>> take_closed_unit(SessionWindowId);
    ErrorOr<void> remove_entries_accessed_since(UnixDateTime);

    // The windows startup recovery kept open, in activation order with the frontmost last. It's handed over once.
    Vector<RestoredSessionWindow> take_launch_plan();

    // A tab's history: the store's own copy if it holds a newer one than the tab's rows, and otherwise the rows'.
    Optional<SessionHistorySnapshot> load_tab_history(SessionTabId);

    void flush_dirty_state();

    Optional<TabStateUpdate> cached_tab_state_for_testing(SessionTabId) const;

    // Fired when a flush completes a previously failed close.
    Function<void()> on_closed_units_changed;

private:
    ErrorOr<Vector<SessionTabId>> append_tabs_with_typed_model_snapshot_internal(SessionWindowId, Vector<URL::URL>, TypedTabModelSnapshotBuilder);

    // Monotonic within one serialized writer.
    class IdAllocator {
    public:
        explicit IdAllocator(i64 last_used = 0)
            : m_last_used(last_used)
        {
        }

        // The statement must yield one row whose first column is the INTEGER maximum id in use, or
        // NULL when no rows exist.
        static ErrorOr<IdAllocator> create_from_maximum(Database::Database&, Database::StatementID);

        ErrorOr<i64> allocate();

    private:
        i64 m_last_used { 0 };
    };

    struct IdAllocators {
        IdAllocator session_ids;
        IdAllocator tab_ids;
        IdAllocator close_sequences;
        IdAllocator activation_sequences;
    };

    struct Statements {
        Database::StatementID insert_session;
        Database::StatementID insert_tab;
        Database::StatementID insert_tab_if_missing;
        Database::StatementID update_tab_row;
        Database::StatementID update_tab_placement;
        Database::StatementID update_tab_parent;
        Database::StatementID update_session_closed;
        Database::StatementID update_session_metadata;
        Database::StatementID update_session_geometry;
        Database::StatementID delete_session;
        Database::StatementID delete_tab;
        Database::StatementID prune_closed;
        Database::StatementID select_max_session_id;
        Database::StatementID select_max_tab_id;
        Database::StatementID select_max_close_sequence;
        Database::StatementID select_max_activation_sequence;
        Database::StatementID select_closed_sessions;
        Database::StatementID select_session_tabs;
        Database::StatementID select_open_sessions;
        Database::StatementID select_restore_at_launch_session;
        Database::StatementID clear_restore_at_launch;
        Database::StatementID reopen_closed_session;
        Database::StatementID recover_open_session;
        Database::StatementID delete_empty_open_sessions;
        Database::StatementID select_lifecycle;
        Database::StatementID write_lifecycle;
        Database::StatementID select_snapshot_window;
        Database::StatementID update_tab_model_snapshot;
        Database::StatementID select_tab_model_snapshot;
        Database::StatementID insert_hibernation_candidate;
        Database::StatementID select_hibernation_candidates;
        Database::StatementID select_hibernation_candidate;
        Database::StatementID select_hibernation_candidate_for_reader;
        Database::StatementID select_hibernation_candidate_page;
        Database::StatementID select_hibernation_candidate_storage_clear_page;
        Database::StatementID select_hibernation_candidate_storage_payload;
        Database::StatementID select_hibernation_candidate_storage_payload_metadata;
        Database::StatementID update_hibernation_candidate_storage;
        Database::StatementID select_candidate_for_tab;
        Database::StatementID select_candidate_for_window;
        Database::StatementID select_stable_candidate_for_tab;
        Database::StatementID select_any_hibernation_candidate;
        Database::StatementID select_next_hibernation_candidate_tab;
        Database::StatementID select_invalid_hibernation_candidate_key;
        Database::StatementID update_session_topology_for_hibernation_recovery;
        Database::StatementID insert_recovered_session_topology;
        Database::StatementID reset_pending_hibernation_wake;
        Database::StatementID rebase_live_hibernation_checkpoint;
        Database::StatementID select_hibernation_tab_history_index;
        Database::StatementID update_hibernation_release_finalize;
        Database::StatementID update_hibernation_begin_wake;
        Database::StatementID bind_hibernation_wake_process;
        Database::StatementID abort_hibernation_wake;
        Database::StatementID finalize_hibernation_wake;
        Database::StatementID delete_hibernation_candidate;
        Database::StatementID update_candidate_window;
        Database::StatementID select_tab_window;
        SessionHistorySnapshotStatements snapshot_statements;
    };

    enum class UnitKind : i64 {
        OpenWindow = 0,
        ClosedTab = 1,
        ClosedWindow = 2,
    };

    struct OpenTab {
        SessionWindowId window_id { 0 };
        URL::URL url;
        size_t current_used_step_index { 0 };
        // The pending flush payload in persisted mode, dropped once flushed; the storage itself in
        // transient mode.
        Optional<SessionHistorySnapshot> history;
        bool dirty { false };
        bool pinned { false };
    };

    struct OpenWindow {
        Vector<SessionTabId> tabs;
        SessionTabId active_tab { 0 };
        bool metadata_dirty { false };
        i64 activation_sequence { 0 };
        Optional<SessionWindowGeometry> geometry;
    };

    struct ClosedTab {
        URL::URL active_url;
        i64 tab_id { 0 };
        size_t current_used_step_index { 0 };
        // Transient mode captures the snapshot at demotion; persisted mode loads it on reopen.
        Optional<SessionHistorySnapshot> history;
        bool pinned { false };
    };

    struct ClosedUnit {
        i64 session_id { 0 };
        UnitKind kind { UnitKind::ClosedTab };
        UnixDateTime closed_time;
        SessionCloseSequence close_sequence { 0 };
        i64 active_tab_index { 0 };
        Optional<SessionWindowId> source_window_id;
        Optional<i64> source_tab_index;
        ClosedSessionUnit::Origin origin { ClosedSessionUnit::Origin::CloseAction };
        Vector<ClosedTab> tabs;
        Optional<SessionWindowGeometry> geometry;
    };

    enum class SnapshotDisposition {
        Preserve,
        Replace,
        Clear,
    };

    struct TabWrite {
        SessionTabId id { 0 };
        SessionWindowId window_id { 0 };
        i64 tab_ordinal { 0 };
        URL::URL url;
        i64 current_used_step_index { 0 };
        SnapshotDisposition snapshot_disposition { SnapshotDisposition::Preserve };
        SessionHistorySnapshot const* snapshot { nullptr };
        bool pinned { false };
    };

    // Always the complete live-plus-pending order, so persisted units stay contiguous while failed
    // closes await their retry.
    struct WindowMetadataWrite {
        SessionWindowId id { 0 };
        Vector<SessionTabId> tabs_in_order;
        HashTable<SessionTabId> pinned_tabs;
        i64 active_tab_index { 0 };
        i64 activation_sequence { 0 };
        Optional<SessionWindowGeometry> geometry;
    };

    struct OpenTabWrite {
        TabWrite tab;
        WindowMetadataWrite window;
    };

    struct ClosedUnitWrite {
        SessionWindowId id { 0 };
        UnitKind kind { UnitKind::ClosedTab };
        UnixDateTime closed_at;
        SessionCloseSequence close_sequence { 0 };
        Optional<SessionWindowId> source_window_id;
        Optional<i64> source_tab_index;
        ClosedSessionUnit::Origin origin { ClosedSessionUnit::Origin::CloseAction };
        i64 active_tab_index { 0 };
        bool restore_at_launch { false };
    };

    struct ClosedTabWrite {
        ClosedUnitWrite unit;
        TabWrite tab;
        Optional<WindowMetadataWrite> remaining_window;
        u32 retention_limit { 0 };
    };

    struct ClosedWindowWrite {
        ClosedUnitWrite unit;
        Vector<TabWrite> members;
        u32 retention_limit { 0 };
    };

    struct DiscardTabWrite {
        SessionTabId id { 0 };
        Optional<WindowMetadataWrite> remaining_window;
    };

    struct ClearClosedUnitsWrite {
        Vector<SessionWindowId> closed_units;
        Vector<DiscardTabWrite> pending_tabs;
        Vector<SessionWindowId> pending_windows;
    };

    // Retain the exact targets until the clear transaction commits. Reapplying a timestamp cutoff
    // would also delete units closed after the user initiated the clear.
    struct PendingClearClosedUnits {
        Vector<SessionWindowId> closed_units;
        Vector<SessionTabId> pending_tabs;
        Vector<SessionWindowId> pending_windows;
    };

    struct RecoveryWrite {
        UnixDateTime recovered_at;
        u32 closed_tab_limit { 0 };
        u32 closed_window_limit { 0 };
        SessionLaunchPolicy policy { SessionLaunchPolicy::None };
    };

    struct RecoveredTab {
        SessionTabId id { 0 };
        i64 ordinal { 0 };
        URL::URL url;
        size_t current_used_step_index { 0 };
        bool pinned { false };
    };

    struct RecoveredWindow {
        SessionWindowId id { 0 };
        Vector<RecoveredTab> tabs;
        i64 active_tab_index { 0 };
        i64 activation_sequence { 0 };
        Optional<SessionWindowGeometry> geometry;
    };

    struct RecoveryResult {
        u32 consecutive_unclean_exits { 0 };
        Vector<RecoveredWindow> windows;
    };

    // Applies mutations atomically while preserving persisted row invariants.
    struct PersistedStorage {
        static ErrorOr<Database::MigrationOutcome> migrate_schema(Database::Database&, Database::MigrationMode);
        static ErrorOr<PersistedStorage> create(Database::Database&);

        ErrorOr<void> insert_open_window(SessionWindowId);
        ErrorOr<void> open_tab(OpenTabWrite const&);
        ErrorOr<void> flush_tab(TabWrite const&);
        ErrorOr<void> write_windows_metadata(Vector<WindowMetadataWrite> const&);
        ErrorOr<void> transfer_tabs_and_save_snapshots(Vector<WindowMetadataWrite> const&, Vector<String> const& snapshots);
        ErrorOr<void> close_tab(ClosedTabWrite const&);
        ErrorOr<void> close_window(ClosedWindowWrite const&);
        ErrorOr<void> discard_tab(DiscardTabWrite const&);
        ErrorOr<void> clear_closed_units(ClearClosedUnitsWrite const&);
        ErrorOr<RecoveryResult> recover_open_windows(RecoveryWrite const&, IdAllocator& session_id_allocator, IdAllocator& close_sequence_allocator);
        ErrorOr<void> clear_restore_at_launch();
        ErrorOr<void> delete_session_rows(SessionWindowId);
        ErrorOr<void> prune_closed_units(UnitKind, u32 max_units);
        ErrorOr<void> write_lifecycle(bool clean_exit, u32 consecutive_unclean_exits);
        ErrorOr<void> save_tab_model_snapshot(SessionWindowId, String const&);
        ErrorOr<void> commit_hibernation_candidate(TabWrite const&, HibernationCandidateTicket const&, String const& expected_source_snapshot, String const& pending_snapshot, SessionHistorySnapshot const&, SessionStorageSnapshot const&, Optional<HibernationCandidateTicket> replacing_live_checkpoint = {});
        ErrorOr<void> finalize_hibernation_release(HibernationCandidateTicket const&, String const& expected_pending_snapshot, String const& final_snapshot);
        ErrorOr<void> begin_hibernation_wake(HibernationCandidateTicket const&, HibernationStorageContentIdentity const&, u64 wake_nonce, u64 target_generation, String const& expected_source_topology, String const& pending_topology);
    ErrorOr<void> bind_hibernation_wake_process(HibernationWakeTicket const&, HibernationVerifiedProcessIdentity const&, i64 page_id);
        ErrorOr<void> abort_unbound_hibernation_wake(HibernationWakeTicket const&);
        ErrorOr<void> finalize_hibernation_wake(HibernationWakeTicket const&, HibernationVerifiedProcessIdentity const&, i64 page_id, String const& expected_pending_snapshot, String const& final_snapshot);
        ErrorOr<Vector<HibernationCandidateRecord>> hibernation_candidates() const;
        ErrorOr<size_t> clear_hibernation_candidate_storage_since(UnixDateTime);
        ErrorOr<size_t> clear_hibernation_candidate_storage_key(SessionTabId, String const& storage_key);
        ErrorOr<size_t> remove_hibernation_candidate_storage_item(SessionTabId, String const& storage_key, Utf16String const& item_key);
        ErrorOr<size_t> clear_hibernation_candidate_storage_internal(Optional<UnixDateTime>, Optional<SessionTabId>, String const* storage_key, Utf16String const* item_key = nullptr);
        ErrorOr<bool> has_hibernation_candidate_for_tab(SessionTabId) const;
        ErrorOr<bool> has_hibernation_candidate_for_window(SessionWindowId) const;
        ErrorOr<bool> has_stable_hibernation_candidate_for_tab(SessionTabId) const;
        ErrorOr<bool> has_any_hibernation_candidate() const;
        ErrorOr<void> recover_hibernation_candidates();
        ErrorOr<void> reset_pending_hibernation_candidate(HibernationCandidateRecord const&, TabModelSnapshot const&);
        ErrorOr<void> append_tabs_with_model_snapshot(Vector<TabWrite> const&, WindowMetadataWrite const&, String const&);
        ErrorOr<Optional<String>> load_tab_model_snapshot(SessionWindowId);

        ErrorOr<IdAllocators> create_id_allocators();
        ErrorOr<SessionHistorySnapshot> load_tab_snapshot(SessionTabId, size_t current_used_step_index);
        ErrorOr<Vector<ClosedUnit>> load_closed_units();
        ErrorOr<Vector<ClosedSessionTab>> take_closed_unit(SessionWindowId);

        NonnullRefPtr<Database::Database> database;
        Statements statements;

    private:
        ErrorOr<u32> record_run_start();
        ErrorOr<void> apply_tab_row_write(TabWrite const&);
        ErrorOr<void> apply_window_metadata(WindowMetadataWrite const&);
        ErrorOr<void> insert_closed_unit_row(ClosedUnitWrite const&);
        ErrorOr<void> delete_tab_rows(SessionTabId);
        ErrorOr<Vector<RecoveredTab>> read_recovered_tabs(SessionWindowId);
        ErrorOr<void> reparent_tabs(SessionWindowId, Vector<RecoveredTab> const&);
        ErrorOr<void> write_session_metadata(SessionWindowId, i64 active_tab_index, i64 activation_sequence);
        ErrorOr<void> write_session_geometry(SessionWindowId, SessionWindowGeometry const&);
        ErrorOr<void> demote_to_startup_recovery_unit(SessionWindowId, UnixDateTime recovered_at, IdAllocator& close_sequence_allocator);
        ErrorOr<void> reopen_session(SessionWindowId);

        ErrorOr<Vector<HibernationCandidateRecord>> load_hibernation_candidates_for_reader(Optional<SessionTabId>, Optional<TabModelSnapshot>* current_topology) const;

        friend class SessionStore;
        friend class HibernationCandidateReader;
    };

    // A close whose database write failed; the frontend tab or window is already gone, so the
    // demotion retries from these copies instead of holding the unit open.
    struct PendingTabClose {
        SessionTabId tab_id { 0 };
        i64 unit_id { 0 };
        OpenTab tab;
        UnixDateTime closed_at;
        SessionCloseSequence close_sequence { 0 };
        Optional<i64> source_tab_index;
        bool discard { false };
    };

    struct PendingWindowClose {
        SessionWindowId window_id { 0 };
        Vector<PendingTabClose> members;
        i64 active_tab_index { 0 };
        UnixDateTime closed_at;
        SessionCloseSequence close_sequence { 0 };
        bool discard { false };
        bool restore_at_launch { false };
        i64 activation_sequence { 0 };
        Optional<SessionWindowGeometry> geometry;
    };

    // Owns in-memory membership, ordering, and dirty state.
    class TransientStorage {
    public:
        void open_window(SessionWindowId);
        Optional<size_t> open_tab(SessionWindowId, SessionTabId, OpenTab, Optional<size_t> insertion_index = {});
        OpenTab const* find_tab(SessionTabId) const;
        OpenWindow const* find_window(SessionWindowId) const;
        Optional<size_t> tab_index(SessionTabId) const;
        size_t window_count() const { return m_windows.size(); }

        void set_tab_state(SessionTabId, Optional<SessionHistorySnapshot>, URL::URL, bool dirty);
        bool set_tab_pinned(SessionTabId, bool pinned);
        void mark_tab_flushed(SessionTabId, size_t current_used_step_index);
        void set_active_tab(SessionTabId);
        void set_activation_sequence(SessionWindowId, i64);
        void set_geometry(SessionWindowId, SessionWindowGeometry);
        void set_tab_order(SessionWindowId, Vector<SessionTabId> const&);
        void clear_active_tab(SessionWindowId);
        Optional<SessionWindowId> move_tab(SessionTabId, SessionWindowId, size_t ordinal);
        void remove_tab(SessionTabId);
        void remove_window(SessionWindowId);
        void mark_window_metadata_clean(SessionWindowId);

        template<typename Callback>
        void for_each_window(Callback callback) const
        {
            for (auto const& it : m_windows)
                callback(it.key, it.value);
        }

        template<typename Callback>
        void for_each_tab(Callback callback) const
        {
            for (auto const& it : m_tabs)
                callback(it.key, it.value);
        }

        bool has_closed_units() const { return !m_closed_units.is_empty(); }
        void set_closed_units(Vector<ClosedUnit>);
        void append_closed_unit(ClosedUnit);
        Vector<ClosedUnit> const& closed_units() const { return m_closed_units; }
        Optional<ClosedUnit> take_closed_unit(SessionWindowId);
        void prune_closed_units(UnitKind, u32 max_units);
        Vector<SessionWindowId> remove_closed_units_since(UnixDateTime);

        Optional<SessionWindowId> default_window;

    private:
        HashMap<SessionWindowId, OpenWindow> m_windows;
        HashMap<SessionTabId, OpenTab> m_tabs;

        // Oldest first by close sequence; reopen consumes from the back.
        Vector<ClosedUnit> m_closed_units;
    };

    explicit SessionStore(Optional<PersistedStorage>);

    ErrorOr<void> run_startup_recovery(UnixDateTime recovered_at, SessionLaunchPolicy);
    ErrorOr<void> flush_tab(SessionTabId, OpenTab const&);
    ErrorOr<void> drain_window_metadata();
    bool reject_mutation_during_snapshot_builder();
    WindowMetadataWrite window_metadata_write(SessionWindowId, OpenWindow const&) const;
    Optional<WindowMetadataWrite> remaining_window_write(SessionWindowId, SessionTabId closing_tab) const;
    TabWrite tab_write_for(SessionTabId, OpenTab const&, i64 tab_ordinal) const;
    bool window_has_pending_tab_closes(SessionWindowId) const;
    ErrorOr<void> finish_tab_close(PendingTabClose const&);
    ErrorOr<void> finish_window_close(PendingWindowClose const&);
    ErrorOr<void> retry_pending_clear_closed_units();
    ErrorOr<void> save_validated_tab_model_snapshot(SessionWindowId, TabModelSnapshot const&, StringView serialized_snapshot);
    ErrorOr<void> validate_tab_model_snapshot_membership(SessionWindowId, TabModelSnapshot const&) const;
    ErrorOr<bool> has_hibernation_candidate_for_tab(SessionTabId) const;
    ErrorOr<bool> has_hibernation_candidate_for_window(SessionWindowId) const;
    void prune_transient_tab_model_snapshots();
    void append_closed_tab_unit(PendingTabClose const&);
    void append_closed_window_unit(PendingWindowClose const&);
    ErrorOr<SessionWindowId> default_window();
    static bool is_tab_worth_keeping(URL::URL const&);
    static u32 max_closed_units(UnitKind);

    Optional<PersistedStorage> m_persisted_storage;
    TransientStorage m_transient_storage;
    RefPtr<Core::Timer> m_flush_timer;
    Vector<PendingTabClose> m_pending_tab_closes;
    Vector<PendingWindowClose> m_pending_window_closes;
    Optional<PendingClearClosedUnits> m_pending_clear_closed_units;
    Vector<WindowMetadataWrite> m_retired_window_metadata;
    bool m_quitting { false };
    u32 m_consecutive_unclean_exits { 0 };
    Vector<RestoredSessionWindow> m_launch_plan;
    HashMap<SessionWindowId, String> m_transient_tab_model_snapshots;
    struct CachedAppendSnapshot {
        SessionWindowId window_id;
        String serialized;
        TabModelSnapshot snapshot;
    };
    Optional<CachedAppendSnapshot> m_cached_append_snapshot;
    bool m_building_tab_model_snapshot { false };
    bool m_snapshot_builder_reentry_detected { false };

    IdAllocator m_session_id_allocator;
    IdAllocator m_tab_id_allocator;
    IdAllocator m_close_sequence_allocator;
    IdAllocator m_activation_sequence_allocator;
};

// A deliberately separate, read-only view for future startup recovery code. It does not create a
// SessionStore, perform migrations, or authorize any process or tab lifecycle transition.
class WEBVIEW_API SessionStore::HibernationCandidateReader {
public:
    AK_ALLOC_WITH_KMALLOC;

    static ErrorOr<NonnullOwnPtr<HibernationCandidateReader>> open(NonnullRefPtr<Database::Database>);

    ErrorOr<HibernationCandidatePage> read_page(Optional<SessionTabId> after_tab_id, size_t limit) const;
    ErrorOr<HibernationCandidateLoad> load(HibernationCandidateSummary const&) const;

private:
    HibernationCandidateReader(NonnullRefPtr<Database::Database>, PersistedStorage, Database::StatementID);

    NonnullRefPtr<Database::Database> m_database;
    PersistedStorage m_persisted_storage;
    Database::StatementID m_page_statement;
};

}
