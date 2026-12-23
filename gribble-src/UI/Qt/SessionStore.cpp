/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Array.h>
#include <AK/ByteBuffer.h>
#include <AK/Checked.h>
#include <AK/Hex.h>
#include <AK/HashTable.h>
#include <AK/NumericLimits.h>
#include <AK/QuickSort.h>
#include <AK/Random.h>
#include <LibCore/Timer.h>
#include <LibDatabase/ResultRow.h>
#include <LibURL/InternalURLs.h>
#include <LibURL/Parser.h>
#include <LibWebCommon/HTML/SessionHistoryEntryDescriptor.h>
#include <LibWebView/HistoryDebug.h>
#include <LibWebView/TabModelSnapshot.h>
#include <UI/Qt/SessionStore.h>

namespace Ladybird {

static constexpr u32 SESSIONS_SCHEMA_BASELINE_VERSION = 1u;
static constexpr u32 SESSIONS_SCHEMA_USER_AGENT_INITIATED_VERSION = 2u;
static constexpr u32 SESSIONS_SCHEMA_DIRECTIVE_STATE_VERSION = 3u;
static constexpr u32 SESSIONS_SCHEMA_DOCUMENT_POLICY_VERSION = 4u;
static constexpr u32 SESSIONS_SCHEMA_PINNED_TABS_VERSION = 5u;
static constexpr u32 SESSIONS_SCHEMA_SESSION_LIFECYCLE_VERSION = 6u;
static constexpr u32 SESSIONS_SCHEMA_LAUNCH_RESTORE_VERSION = 7u;
static constexpr u32 SESSIONS_SCHEMA_WINDOW_GEOMETRY_VERSION = 8u;
static constexpr u32 SESSIONS_SCHEMA_UPGRADE_INSECURE_REQUESTS_VERSION = 9u;
static constexpr u32 SESSIONS_SCHEMA_TAB_MODEL_AND_IDENTITY_VERSION = 10u;

static String create_logical_tab_incarnation()
{
    auto random_bytes = MUST(ByteBuffer::create_uninitialized(16));
    fill_with_random(random_bytes.bytes());
    return MUST(String::from_byte_string(encode_hex(random_bytes.bytes())));
}

// NB: The fork's tab-model migration took version 10, so upstream's migrations follow it as 11-14.
static constexpr u32 SESSIONS_SCHEMA_RESTART_VERSION = 11u;
static constexpr u32 SESSIONS_SCHEMA_LOCAL_FILE_CONTENT_VERSION = 12u;
static constexpr u32 SESSIONS_SCHEMA_LOCAL_FILE_ROOTS_VERSION = 13u;
static constexpr u32 SESSIONS_SCHEMA_LOCAL_FILE_CONTENT_AGAIN_VERSION = 14u;
static constexpr u32 SESSIONS_SCHEMA_LOCAL_FILE_CONTENT_FROM_ORIGIN_VERSION = 15u;

// After this many unclean exits in a row, launch restore stops, so a session that crashes the browser doesn't restore
// into the same crash every time.
static constexpr u32 UNCLEAN_EXITS_THAT_STOP_LAUNCH_RESTORE = 2;
static constexpr u32 MAX_CLOSED_TABS = 25;
static constexpr u32 MAX_CLOSED_WINDOWS = 5;
static constexpr size_t MAX_ACTIVE_URL_BYTES = 8uz * 1024 * 1024;
static constexpr int FLUSH_TIMER_INTERVAL_MILLISECONDS = 30'000;

static i64 index_as_i64(size_t index)
{
    VERIFY(AK::is_within_range<i64>(index));
    return static_cast<i64>(index);
}

static Optional<size_t> index_as_size(i64 index)
{
    if (index < 0 || !AK::is_within_range<size_t>(index))
        return {};
    return static_cast<size_t>(index);
}

// A row whose geometry is missing, or isn't a usable size, has none.
static ErrorOr<Optional<SessionWindowGeometry>> read_window_geometry(Database::ResultRow& row)
{
    auto x = TRY(row.read_optional_integer<i32>("x"sv));
    auto y = TRY(row.read_optional_integer<i32>("y"sv));
    auto width = TRY(row.read_optional_integer<i32>("width"sv));
    auto height = TRY(row.read_optional_integer<i32>("height"sv));
    if (!x.has_value() || !y.has_value() || !width.has_value() || !height.has_value() || *width <= 0 || *height <= 0)
        return Optional<SessionWindowGeometry> {};
    return Optional<SessionWindowGeometry> { SessionWindowGeometry {
        .x = *x,
        .y = *y,
        .width = *width,
        .height = *height,
        .maximized = TRY(row.read_integer<i64>("maximized"sv)) != 0,
    } };
}

ErrorOr<Database::MigrationOutcome> SessionStore::PersistedStorage::migrate_schema(Database::Database& database, Database::MigrationMode mode)
{
    auto migrations = to_array<Database::Migration>({
        {
            .version = SESSIONS_SCHEMA_BASELINE_VERSION,
            .sql = R"#(
                CREATE TABLE IF NOT EXISTS Sessions (
                    id INTEGER PRIMARY KEY,
                    kind INTEGER NOT NULL,
                    closed_time INTEGER NOT NULL,
                    close_sequence INTEGER NOT NULL DEFAULT 0,
                    source_window_id INTEGER,
                    source_tab_index INTEGER,
                    origin INTEGER NOT NULL DEFAULT 0,
                    active_tab_index INTEGER NOT NULL
                );

                CREATE TABLE IF NOT EXISTS SessionTabs (
                    id INTEGER PRIMARY KEY,
                    session_id INTEGER NOT NULL REFERENCES Sessions(id) ON DELETE CASCADE,
                    tab_ordinal INTEGER NOT NULL,
                    active_url TEXT NOT NULL,
                    current_used_step_index INTEGER NOT NULL
                );

                CREATE TABLE IF NOT EXISTS SessionUsedSteps (
                    tab_id INTEGER NOT NULL REFERENCES SessionTabs(id) ON DELETE CASCADE,
                    step_ordinal INTEGER NOT NULL,
                    step INTEGER NOT NULL
                );

                CREATE TABLE IF NOT EXISTS SessionHistories (
                    id INTEGER PRIMARY KEY,
                    tab_id INTEGER NOT NULL REFERENCES SessionTabs(id) ON DELETE CASCADE
                );

                CREATE TABLE IF NOT EXISTS SessionNestedHistories (
                    parent_history_id INTEGER NOT NULL,
                    parent_entry_ordinal INTEGER NOT NULL,
                    nested_ordinal INTEGER NOT NULL,
                    nested_history_namespace_id INTEGER NOT NULL,
                    nested_history_local_id INTEGER NOT NULL,
                    child_history_id INTEGER NOT NULL UNIQUE REFERENCES SessionHistories(id) ON DELETE CASCADE,
                    FOREIGN KEY (parent_history_id, parent_entry_ordinal) REFERENCES SessionEntries(history_id, entry_ordinal) ON DELETE CASCADE
                );

                CREATE TABLE IF NOT EXISTS SessionEntries (
                    id INTEGER PRIMARY KEY,
                    history_id INTEGER NOT NULL REFERENCES SessionHistories(id) ON DELETE CASCADE,
                    entry_ordinal INTEGER NOT NULL,
                    step INTEGER NOT NULL,
                    url TEXT NOT NULL,
                    document_state_namespace_id INTEGER NOT NULL,
                    document_state_local_id INTEGER NOT NULL,
                    classic_state BLOB NOT NULL,
                    navigation_state BLOB NOT NULL,
                    navigation_api_key TEXT NOT NULL,
                    navigation_api_id TEXT NOT NULL,
                    scroll_restoration_mode INTEGER NOT NULL,
                    scroll_x_raw INTEGER,
                    scroll_y_raw INTEGER,
                    origin_kind INTEGER NOT NULL,
                    origin_nonce BLOB,
                    origin_scheme TEXT,
                    origin_host TEXT,
                    origin_port INTEGER,
                    origin_domain TEXT,
                    initiator_origin_kind INTEGER NOT NULL,
                    initiator_origin_nonce BLOB,
                    initiator_origin_scheme TEXT,
                    initiator_origin_host TEXT,
                    initiator_origin_port INTEGER,
                    initiator_origin_domain TEXT,
                    referrer_kind INTEGER NOT NULL,
                    referrer_url TEXT,
                    referrer_policy INTEGER NOT NULL,
                    resource_kind INTEGER NOT NULL,
                    resource_string TEXT,
                    about_base_url TEXT,
                    navigable_target_name TEXT NOT NULL,
                    ever_populated INTEGER NOT NULL,
                    reload_pending INTEGER NOT NULL
                );

                CREATE TABLE IF NOT EXISTS SessionPolicyContainers (
                    id INTEGER PRIMARY KEY,
                    history_id INTEGER NOT NULL,
                    entry_ordinal INTEGER NOT NULL,
                    referrer_policy INTEGER NOT NULL,
                    embedder_policy_value INTEGER NOT NULL,
                    embedder_policy_report_only_value INTEGER NOT NULL,
                    embedder_policy_reporting_endpoint TEXT NOT NULL,
                    embedder_policy_report_only_reporting_endpoint TEXT NOT NULL,
                    FOREIGN KEY (history_id, entry_ordinal) REFERENCES SessionEntries(history_id, entry_ordinal) ON DELETE CASCADE
                );

                CREATE TABLE IF NOT EXISTS SessionCspPolicies (
                    id INTEGER PRIMARY KEY,
                    container_id INTEGER NOT NULL REFERENCES SessionPolicyContainers(id) ON DELETE CASCADE,
                    policy_ordinal INTEGER NOT NULL,
                    disposition INTEGER NOT NULL,
                    source INTEGER NOT NULL,
                    self_origin_kind INTEGER NOT NULL,
                    self_origin_nonce BLOB,
                    self_origin_scheme TEXT,
                    self_origin_host TEXT,
                    self_origin_port INTEGER,
                    self_origin_domain TEXT,
                    pre_parsed_policy_string TEXT NOT NULL
                );

                CREATE TABLE IF NOT EXISTS SessionCspDirectives (
                    id INTEGER PRIMARY KEY,
                    policy_id INTEGER NOT NULL REFERENCES SessionCspPolicies(id) ON DELETE CASCADE,
                    directive_ordinal INTEGER NOT NULL,
                    name TEXT NOT NULL
                );

                CREATE TABLE IF NOT EXISTS SessionCspDirectiveValues (
                    directive_id INTEGER NOT NULL REFERENCES SessionCspDirectives(id) ON DELETE CASCADE,
                    value_ordinal INTEGER NOT NULL,
                    value TEXT NOT NULL
                );

                CREATE INDEX IF NOT EXISTS SessionsRetentionIndex
                ON Sessions(kind, close_sequence DESC, closed_time DESC, id DESC);

                CREATE INDEX IF NOT EXISTS SessionTabsBySessionIndex
                ON SessionTabs(session_id);

                CREATE UNIQUE INDEX IF NOT EXISTS SessionUsedStepsByTabIndex
                ON SessionUsedSteps(tab_id, step_ordinal);

                CREATE INDEX IF NOT EXISTS SessionHistoriesByTabIndex
                ON SessionHistories(tab_id);

                CREATE UNIQUE INDEX IF NOT EXISTS SessionNestedHistoriesByParentIndex
                ON SessionNestedHistories(parent_history_id, parent_entry_ordinal, nested_ordinal);

                CREATE UNIQUE INDEX IF NOT EXISTS SessionEntriesByHistoryIndex
                ON SessionEntries(history_id, entry_ordinal);

                CREATE UNIQUE INDEX IF NOT EXISTS SessionPolicyContainersByHistoryIndex
                ON SessionPolicyContainers(history_id, entry_ordinal);

                CREATE UNIQUE INDEX IF NOT EXISTS SessionCspPoliciesByContainerIndex
                ON SessionCspPolicies(container_id, policy_ordinal);

                CREATE UNIQUE INDEX IF NOT EXISTS SessionCspDirectivesByPolicyIndex
                ON SessionCspDirectives(policy_id, directive_ordinal);

                CREATE UNIQUE INDEX IF NOT EXISTS SessionCspDirectiveValuesByDirectiveIndex
                ON SessionCspDirectiveValues(directive_id, value_ordinal);
            )#"sv,
        },
        {
            .version = SESSIONS_SCHEMA_USER_AGENT_INITIATED_VERSION,
            .sql = R"#(
                ALTER TABLE SessionEntries ADD COLUMN user_agent_initiated INTEGER NOT NULL DEFAULT 0;
            )#"sv,
        },
        {
            .version = SESSIONS_SCHEMA_DIRECTIVE_STATE_VERSION,
            .sql = R"#(
                ALTER TABLE SessionEntries ADD COLUMN directive_state_namespace_id INTEGER NOT NULL DEFAULT 0;
                ALTER TABLE SessionEntries ADD COLUMN directive_state_local_id INTEGER NOT NULL DEFAULT 0;
                ALTER TABLE SessionEntries ADD COLUMN directive_state_value TEXT;
            )#"sv,
        },
        {
            .version = SESSIONS_SCHEMA_DOCUMENT_POLICY_VERSION,
            .sql = R"#(
                ALTER TABLE SessionPolicyContainers ADD COLUMN force_load_at_top INTEGER NOT NULL DEFAULT 0;
            )#"sv,
        },
        {
            .version = SESSIONS_SCHEMA_PINNED_TABS_VERSION,
            .sql = R"#(
                ALTER TABLE SessionTabs ADD COLUMN pinned INTEGER NOT NULL DEFAULT 0;
            )#"sv,
        },
        {
            .version = SESSIONS_SCHEMA_SESSION_LIFECYCLE_VERSION,
            .sql = R"#(
                CREATE TABLE IF NOT EXISTS SessionLifecycle (
                    id INTEGER PRIMARY KEY CHECK (id = 1),
                    clean_exit INTEGER NOT NULL,
                    consecutive_unclean_exits INTEGER NOT NULL
                );
            )#"sv,
        },
        {
            .version = SESSIONS_SCHEMA_LAUNCH_RESTORE_VERSION,
            .sql = R"#(
                ALTER TABLE Sessions ADD COLUMN activation_sequence INTEGER NOT NULL DEFAULT 0;
                ALTER TABLE Sessions ADD COLUMN restore_at_launch INTEGER NOT NULL DEFAULT 0;
            )#"sv,
        },
        {
            .version = SESSIONS_SCHEMA_WINDOW_GEOMETRY_VERSION,
            .sql = R"#(
                ALTER TABLE Sessions ADD COLUMN x INTEGER;
                ALTER TABLE Sessions ADD COLUMN y INTEGER;
                ALTER TABLE Sessions ADD COLUMN width INTEGER;
                ALTER TABLE Sessions ADD COLUMN height INTEGER;
                ALTER TABLE Sessions ADD COLUMN maximized INTEGER NOT NULL DEFAULT 0;
            )#"sv,
        },
        {
            .version = SESSIONS_SCHEMA_UPGRADE_INSECURE_REQUESTS_VERSION,
            .sql = R"#(
                ALTER TABLE SessionPolicyContainers ADD COLUMN insecure_requests_policy INTEGER NOT NULL DEFAULT 0;

                CREATE TABLE IF NOT EXISTS SessionUpgradeInsecureNavigations (
                    container_id INTEGER NOT NULL REFERENCES SessionPolicyContainers(id) ON DELETE CASCADE,
                    tuple_ordinal INTEGER NOT NULL,
                    host TEXT NOT NULL,
                    port INTEGER
                );

                CREATE UNIQUE INDEX IF NOT EXISTS SessionUpgradeInsecureNavigationsByContainerIndex
                ON SessionUpgradeInsecureNavigations(container_id, tuple_ordinal);
            )#"sv,
        },
        {
            .version = SESSIONS_SCHEMA_TAB_MODEL_AND_IDENTITY_VERSION,
            .sql = R"#(
                ALTER TABLE Sessions ADD COLUMN tab_model_snapshot TEXT;

                CREATE TABLE SessionTabIdentities (
                    tab_id INTEGER PRIMARY KEY REFERENCES SessionTabs(id) ON DELETE CASCADE,
                    incarnation BLOB NOT NULL UNIQUE CHECK (
                        typeof(incarnation) = 'text'
                        AND length(incarnation) = 32
                        AND incarnation = lower(incarnation)
                        AND incarnation NOT GLOB '*[^0-9a-f]*'
                    )
                );

                INSERT INTO SessionTabIdentities (tab_id, incarnation)
                    SELECT id, lower(hex(randomblob(16))) FROM SessionTabs;

                CREATE TRIGGER CreateSessionTabIdentity AFTER INSERT ON SessionTabs
                BEGIN
                    INSERT INTO SessionTabIdentities (tab_id, incarnation)
                    VALUES (NEW.id, lower(hex(randomblob(16))));
                END;
            )#"sv,
        },
        {
            .version = SESSIONS_SCHEMA_RESTART_VERSION,
            .sql = R"#(
                ALTER TABLE SessionLifecycle ADD COLUMN restart INTEGER NOT NULL DEFAULT 0;
            )#"sv,
        },
        {
            .version = SESSIONS_SCHEMA_LOCAL_FILE_CONTENT_VERSION,
            .sql = R"#(
                ALTER TABLE SessionEntries ADD COLUMN held_local_file_content INTEGER NOT NULL DEFAULT 0;
            )#"sv,
        },
        {
            .version = SESSIONS_SCHEMA_LOCAL_FILE_ROOTS_VERSION,
            .sql = R"#(
                ALTER TABLE SessionEntries DROP COLUMN held_local_file_content;
                ALTER TABLE SessionEntries ADD COLUMN local_file_root_path TEXT;
                ALTER TABLE SessionEntries ADD COLUMN local_file_root_scope INTEGER;
            )#"sv,
        },
        {
            .version = SESSIONS_SCHEMA_LOCAL_FILE_CONTENT_AGAIN_VERSION,
            .sql = R"#(
                ALTER TABLE SessionEntries ADD COLUMN held_local_file_content INTEGER NOT NULL DEFAULT 0;
                UPDATE SessionEntries SET held_local_file_content = 1 WHERE local_file_root_path IS NOT NULL;
                ALTER TABLE SessionEntries DROP COLUMN local_file_root_scope;
                ALTER TABLE SessionEntries DROP COLUMN local_file_root_path;
            )#"sv,
        },
        // Entries saved before SESSIONS_SCHEMA_LOCAL_FILE_CONTENT_VERSION came out of migration with the flag off.
        // A file: entry held local file content if it showed the file, with a file origin, or the PDF viewer for it,
        // which had a resource origin. A page shown in place of a file that could not be loaded has an opaque origin.
        {
            .version = SESSIONS_SCHEMA_LOCAL_FILE_CONTENT_FROM_ORIGIN_VERSION,
            .sql = R"#(
                UPDATE SessionEntries SET held_local_file_content = 1
                WHERE url LIKE 'file:%' AND (origin_kind IN (2, 4) OR (origin_kind = 3 AND origin_scheme IN ('file', 'resource')));
            )#"sv,
        },
    });

    return database.migrate("Sessions"sv, migrations, mode);
}

ErrorOr<Database::MigrationOutcome> SessionStore::migrate_schema(Database::Database& database, Database::MigrationMode mode)
{
    return PersistedStorage::migrate_schema(database, mode);
}

ErrorOr<SessionStore::PersistedStorage> SessionStore::PersistedStorage::create(Database::Database& database)
{
    if (database.options().foreign_keys != Database::Database::ForeignKeys::Yes)
        return Error::from_string_literal("Session storage relies on cascading deletes; open the connection with foreign keys enabled");

    Statements statements {};
    statements.insert_session = TRY(database.prepare_statement("INSERT INTO Sessions (id, kind, closed_time, close_sequence, source_window_id, source_tab_index, origin, active_tab_index) VALUES (:id, :kind, :closed_time, :close_sequence, :source_window_id, :source_tab_index, :origin, :active_tab_index);"sv));
    statements.insert_tab = TRY(database.prepare_statement("INSERT INTO SessionTabs (id, session_id, tab_ordinal, active_url, current_used_step_index) VALUES (:id, :session_id, :tab_ordinal, :active_url, :current_used_step_index);"sv));
    statements.insert_tab_if_missing = TRY(database.prepare_statement("INSERT OR IGNORE INTO SessionTabs (id, session_id, tab_ordinal, active_url, current_used_step_index) VALUES (:id, :session_id, :tab_ordinal, :active_url, :current_used_step_index);"sv));
    statements.update_tab_identity = TRY(database.prepare_statement("UPDATE SessionTabIdentities SET incarnation = :incarnation WHERE tab_id = :tab_id;"sv));
    statements.select_tab_identity = TRY(database.prepare_statement("SELECT incarnation FROM SessionTabIdentities WHERE tab_id = :tab_id;"sv));
    statements.select_tab_model_snapshot = TRY(database.prepare_statement("SELECT tab_model_snapshot FROM Sessions WHERE id = :id AND kind = :open_window_kind;"sv));
    statements.update_tab_model_snapshot = TRY(database.prepare_statement("UPDATE Sessions SET tab_model_snapshot = :snapshot WHERE id = :id AND kind = :open_window_kind;"sv));
    statements.select_open_window_id = TRY(database.prepare_statement("SELECT id FROM Sessions WHERE id = :id AND kind = :open_window_kind;"sv));
    statements.select_window_tab_identities = TRY(database.prepare_statement("SELECT i.tab_id, i.incarnation FROM SessionTabs AS t JOIN SessionTabIdentities AS i ON i.tab_id = t.id WHERE t.session_id = :session_id ORDER BY t.tab_ordinal;"sv));
    statements.update_tab_row = TRY(database.prepare_statement("UPDATE SessionTabs SET active_url = :active_url, current_used_step_index = :current_used_step_index, pinned = :pinned WHERE id = :id;"sv));
    statements.update_tab_placement = TRY(database.prepare_statement("UPDATE SessionTabs SET session_id = :session_id, tab_ordinal = :tab_ordinal, pinned = :pinned WHERE id = :id;"sv));
    statements.update_tab_parent = TRY(database.prepare_statement("UPDATE SessionTabs SET session_id = :session_id, tab_ordinal = :tab_ordinal WHERE id = :id;"sv));
    statements.update_session_closed = TRY(database.prepare_statement("UPDATE Sessions SET kind = :kind, closed_time = :closed_time, close_sequence = :close_sequence, source_window_id = :source_window_id, source_tab_index = :source_tab_index, origin = :origin, active_tab_index = :active_tab_index, restore_at_launch = :restore_at_launch WHERE id = :id;"sv));
    statements.update_session_metadata = TRY(database.prepare_statement("UPDATE Sessions SET active_tab_index = :active_tab_index, activation_sequence = :activation_sequence WHERE id = :id;"sv));
    statements.delete_session = TRY(database.prepare_statement("DELETE FROM Sessions WHERE id = :id;"sv));
    statements.clear_session_restore_at_launch = TRY(database.prepare_statement("UPDATE Sessions SET restore_at_launch = 0 WHERE id = :id;"sv));
    statements.select_session_active_tab_index = TRY(database.prepare_statement("SELECT active_tab_index FROM Sessions WHERE id = :id;"sv));
    statements.update_session_active_tab_index = TRY(database.prepare_statement("UPDATE Sessions SET active_tab_index = :active_tab_index WHERE id = :id;"sv));
    statements.delete_tab = TRY(database.prepare_statement("DELETE FROM SessionTabs WHERE id = :id;"sv));
    statements.prune_closed = TRY(database.prepare_statement(R"#(
        DELETE FROM Sessions
        WHERE kind = :kind AND NOT (kind = :closed_window_kind AND origin = :startup_recovery_origin)
        AND id NOT IN (
            SELECT id FROM Sessions
            WHERE kind = :kind AND NOT (kind = :closed_window_kind AND origin = :startup_recovery_origin)
            ORDER BY close_sequence DESC, closed_time DESC, id DESC LIMIT :max_units);
    )#"sv));
    statements.select_max_session_id = TRY(database.prepare_statement("SELECT MAX(id) AS maximum_id FROM Sessions;"sv));
    statements.select_max_tab_id = TRY(database.prepare_statement("SELECT MAX(id) AS maximum_id FROM SessionTabs;"sv));
    statements.select_max_close_sequence = TRY(database.prepare_statement("SELECT MAX(close_sequence) AS maximum_id FROM Sessions;"sv));
    statements.select_closed_sessions = TRY(database.prepare_statement("SELECT id, closed_time, close_sequence, source_window_id, source_tab_index, origin, active_tab_index, x, y, width, height, maximized FROM Sessions WHERE kind = :kind ORDER BY close_sequence DESC, closed_time DESC, id DESC;"sv));
    statements.select_session_tabs = TRY(database.prepare_statement("SELECT id, tab_ordinal, active_url, current_used_step_index, pinned FROM SessionTabs WHERE session_id = :session_id ORDER BY tab_ordinal;"sv));
    statements.select_max_activation_sequence = TRY(database.prepare_statement("SELECT MAX(activation_sequence) AS maximum_id FROM Sessions;"sv));
    statements.update_session_geometry = TRY(database.prepare_statement("UPDATE Sessions SET x = :x, y = :y, width = :width, height = :height, maximized = :maximized WHERE id = :id;"sv));
    statements.select_open_sessions = TRY(database.prepare_statement("SELECT id, active_tab_index, activation_sequence, x, y, width, height, maximized FROM Sessions WHERE kind = :open_window_kind ORDER BY activation_sequence, id;"sv));
    statements.select_restore_at_launch_session = TRY(database.prepare_statement("SELECT id, active_tab_index, activation_sequence, x, y, width, height, maximized FROM Sessions WHERE kind = :closed_window_kind AND origin = :close_action_origin AND restore_at_launch != 0 ORDER BY close_sequence DESC, id DESC LIMIT 1;"sv));
    statements.clear_restore_at_launch = TRY(database.prepare_statement("UPDATE Sessions SET restore_at_launch = 0 WHERE restore_at_launch != 0;"sv));
    statements.reopen_closed_session = TRY(database.prepare_statement("UPDATE Sessions SET kind = :open_window_kind, closed_time = 0, close_sequence = 0, source_window_id = NULL, source_tab_index = NULL, origin = :origin, restore_at_launch = 0 WHERE id = :id;"sv));
    statements.recover_open_session = TRY(database.prepare_statement("UPDATE Sessions SET kind = :closed_window_kind, closed_time = :closed_time, close_sequence = :close_sequence, source_window_id = NULL, source_tab_index = NULL, origin = :origin WHERE id = :id;"sv));
    statements.delete_empty_open_sessions = TRY(database.prepare_statement("DELETE FROM Sessions WHERE kind = :open_window_kind AND NOT EXISTS (SELECT 1 FROM SessionTabs WHERE session_id = Sessions.id);"sv));
    statements.delete_closed_units_left_closed = TRY(database.prepare_statement("DELETE FROM Sessions WHERE kind != :open_window_kind AND restore_at_launch = 0;"sv));
    statements.delete_unpinned_tabs = TRY(database.prepare_statement("DELETE FROM SessionTabs WHERE pinned = 0;"sv));
    statements.delete_empty_sessions = TRY(database.prepare_statement("DELETE FROM Sessions WHERE NOT EXISTS (SELECT 1 FROM SessionTabs WHERE session_id = Sessions.id);"sv));
    statements.select_lifecycle = TRY(database.prepare_statement("SELECT clean_exit, consecutive_unclean_exits, restart FROM SessionLifecycle WHERE id = 1;"sv));
    statements.write_lifecycle = TRY(database.prepare_statement("INSERT INTO SessionLifecycle (id, clean_exit, consecutive_unclean_exits, restart) VALUES (1, :clean_exit, :consecutive_unclean_exits, :restart) ON CONFLICT (id) DO UPDATE SET clean_exit = excluded.clean_exit, consecutive_unclean_exits = excluded.consecutive_unclean_exits, restart = excluded.restart;"sv));
    statements.snapshot_statements = TRY(prepare_session_history_snapshot_statements(database));

    return PersistedStorage { database, move(statements) };
}

ErrorOr<NonnullOwnPtr<SessionStore>> SessionStore::create(Database::Database& database, SessionLaunchPolicy policy)
{
    auto persisted_storage = TRY(PersistedStorage::create(database));
    auto store = adopt_own(*new SessionStore(move(persisted_storage)));
    TRY(store->run_startup_recovery(UnixDateTime::now(), policy));

    store->m_flush_timer = Core::Timer::create_repeating(AK::Duration::from_milliseconds(FLUSH_TIMER_INTERVAL_MILLISECONDS), [store = store.ptr()]() {
        store->flush_dirty_state();
    });
    store->m_flush_timer->start();

    return store;
}

NonnullOwnPtr<SessionStore> SessionStore::create()
{
    return adopt_own(*new SessionStore({}));
}

SessionStore::SessionStore(Optional<PersistedStorage> persisted_storage)
    : m_persisted_storage(move(persisted_storage))
{
}

SessionStore::~SessionStore()
{
    if (m_flush_timer)
        m_flush_timer->stop();
    on_closed_units_changed = nullptr;
    flush_dirty_state();
}

void SessionStore::TransientStorage::open_window(SessionWindowId window_id)
{
    m_windows.set(window_id, OpenWindow {});
}

Optional<size_t> SessionStore::TransientStorage::open_tab(SessionWindowId window_id, SessionTabId tab_id, OpenTab tab, Optional<size_t> insertion_index)
{
    auto window = m_windows.find(window_id);
    if (window == m_windows.end())
        return {};

    auto ordinal = min(insertion_index.value_or(window->value.tabs.size()), window->value.tabs.size());
    window->value.tabs.insert(ordinal, tab_id);
    m_tabs.set(tab_id, move(tab));
    return ordinal;
}

SessionStore::OpenTab const* SessionStore::TransientStorage::find_tab(SessionTabId tab_id) const
{
    auto tab = m_tabs.find(tab_id);
    return tab == m_tabs.end() ? nullptr : &tab->value;
}

SessionStore::OpenWindow const* SessionStore::TransientStorage::find_window(SessionWindowId window_id) const
{
    auto window = m_windows.find(window_id);
    return window == m_windows.end() ? nullptr : &window->value;
}

Optional<size_t> SessionStore::TransientStorage::tab_index(SessionTabId tab_id) const
{
    auto const* tab = find_tab(tab_id);
    if (!tab)
        return {};
    auto const* window = find_window(tab->window_id);
    if (!window)
        return {};
    return window->tabs.find_first_index(tab_id);
}

void SessionStore::TransientStorage::set_tab_state(SessionTabId tab_id, Optional<WebView::SessionHistorySnapshot> history, URL::URL url, bool dirty)
{
    auto tab = m_tabs.find(tab_id);
    if (tab == m_tabs.end())
        return;

    tab->value.url = move(url);
    tab->value.history = move(history);
    tab->value.current_used_step_index = tab->value.history.has_value() ? tab->value.history->current_used_step_index : 0;
    tab->value.dirty = dirty;
}

bool SessionStore::TransientStorage::set_tab_pinned(SessionTabId tab_id, bool pinned)
{
    auto tab = m_tabs.find(tab_id);
    if (tab == m_tabs.end())
        return false;
    if (tab->value.pinned == pinned)
        return true;

    tab->value.pinned = pinned;
    // The pin goes out with the window's tab order, which pinning changes too.
    if (auto window = m_windows.find(tab->value.window_id); window != m_windows.end())
        window->value.metadata_dirty = true;
    return true;
}

void SessionStore::TransientStorage::mark_tab_flushed(SessionTabId tab_id, size_t current_used_step_index)
{
    auto tab = m_tabs.find(tab_id);
    if (tab == m_tabs.end())
        return;

    tab->value.dirty = false;
    tab->value.current_used_step_index = current_used_step_index;
    tab->value.history.clear();
}

void SessionStore::TransientStorage::set_active_tab(SessionTabId tab_id)
{
    auto tab = m_tabs.find(tab_id);
    if (tab == m_tabs.end())
        return;

    auto window = m_windows.find(tab->value.window_id);
    if (window == m_windows.end())
        return;
    if (window->value.active_tab == tab_id)
        return;

    window->value.active_tab = tab_id;
    window->value.metadata_dirty = true;
}

void SessionStore::TransientStorage::set_active_tab_for_window(SessionWindowId window_id, Optional<SessionTabId> tab_id)
{
    auto window = m_windows.find(window_id);
    if (window == m_windows.end())
        return;
    auto next_active = tab_id.value_or(0);
    if (next_active != 0) {
        auto tab = m_tabs.find(next_active);
        if (tab == m_tabs.end() || tab->value.window_id != window_id || !window->value.tabs.contains_slow(next_active))
            return;
    }
    if (window->value.active_tab == next_active)
        return;
    window->value.active_tab = next_active;
    window->value.metadata_dirty = true;
}

void SessionStore::TransientStorage::set_activation_sequence(SessionWindowId window_id, i64 activation_sequence)
{
    auto window = m_windows.find(window_id);
    if (window == m_windows.end() || window->value.activation_sequence == activation_sequence)
        return;

    window->value.activation_sequence = activation_sequence;
    window->value.metadata_dirty = true;
}

void SessionStore::TransientStorage::set_geometry(SessionWindowId window_id, SessionWindowGeometry geometry)
{
    auto window = m_windows.find(window_id);
    if (window == m_windows.end() || window->value.geometry == geometry)
        return;

    window->value.geometry = geometry;
    window->value.metadata_dirty = true;
}

void SessionStore::TransientStorage::set_tab_order(SessionWindowId window_id, Vector<SessionTabId> const& ordered_tabs)
{
    auto window = m_windows.find(window_id);
    if (window == m_windows.end())
        return;

    Vector<SessionTabId> tabs;
    tabs.ensure_capacity(ordered_tabs.size());
    for (auto tab_id : ordered_tabs) {
        auto tab = m_tabs.find(tab_id);
        if (tab != m_tabs.end() && tab->value.window_id == window_id)
            tabs.append(tab_id);
    }
    if (window->value.tabs == tabs)
        return;
    window->value.tabs = move(tabs);
    window->value.metadata_dirty = true;
}

Optional<SessionWindowId> SessionStore::TransientStorage::move_tab(SessionTabId tab_id, SessionWindowId new_window_id, size_t ordinal)
{
    auto tab = m_tabs.find(tab_id);
    if (tab == m_tabs.end())
        return {};

    auto new_window = m_windows.find(new_window_id);
    if (new_window == m_windows.end())
        return {};

    auto old_window_id = tab->value.window_id;
    bool was_active = false;
    if (auto old_window = m_windows.find(old_window_id); old_window != m_windows.end()) {
        old_window->value.tabs.remove_all_matching([&](auto candidate) { return candidate == tab_id; });
        if (old_window->value.active_tab == tab_id) {
            was_active = true;
            old_window->value.active_tab = 0;
        }
        old_window->value.metadata_dirty = true;
    }

    auto insert_at = min(ordinal, new_window->value.tabs.size());
    new_window->value.tabs.insert(insert_at, tab_id);
    tab->value.window_id = new_window_id;
    if (was_active && old_window_id == new_window_id)
        new_window->value.active_tab = tab_id;
    new_window->value.metadata_dirty = true;
    return old_window_id;
}

void SessionStore::TransientStorage::remove_tab(SessionTabId tab_id)
{
    auto tab = m_tabs.find(tab_id);
    if (tab == m_tabs.end())
        return;

    if (auto window = m_windows.find(tab->value.window_id); window != m_windows.end()) {
        window->value.tabs.remove_all_matching([&](auto candidate) { return candidate == tab_id; });
        if (window->value.active_tab == tab_id)
            window->value.active_tab = 0;
        window->value.metadata_dirty = true;
    }
    m_tabs.remove(tab_id);
}

void SessionStore::TransientStorage::remove_window(SessionWindowId window_id)
{
    auto window = m_windows.find(window_id);
    if (window == m_windows.end())
        return;

    for (auto tab_id : window->value.tabs)
        m_tabs.remove(tab_id);
    m_windows.remove(window_id);
    if (default_window == window_id)
        default_window.clear();
}

void SessionStore::TransientStorage::mark_window_metadata_clean(SessionWindowId window_id)
{
    auto window = m_windows.find(window_id);
    if (window == m_windows.end())
        return;
    window->value.metadata_dirty = false;
}

void SessionStore::TransientStorage::set_closed_units(Vector<ClosedUnit> closed_units)
{
    m_closed_units = move(closed_units);
}

void SessionStore::TransientStorage::append_closed_unit(ClosedUnit unit)
{
    // A retried close can complete after newer closes.
    size_t insertion_index = m_closed_units.size();
    while (insertion_index > 0) {
        auto const& previous = m_closed_units[insertion_index - 1];
        if (previous.close_sequence < unit.close_sequence)
            break;
        if (previous.close_sequence == unit.close_sequence && previous.closed_time < unit.closed_time)
            break;
        if (previous.close_sequence == unit.close_sequence && previous.closed_time == unit.closed_time && previous.session_id < unit.session_id)
            break;
        --insertion_index;
    }
    m_closed_units.insert(insertion_index, move(unit));
}

Optional<SessionStore::ClosedUnit> SessionStore::TransientStorage::take_closed_unit(SessionWindowId unit_id)
{
    for (size_t i = 0; i < m_closed_units.size(); ++i) {
        if (m_closed_units[i].session_id == unit_id)
            return m_closed_units.take(i);
    }
    return {};
}

void SessionStore::TransientStorage::prune_closed_units(UnitKind kind, u32 max_units)
{
    auto is_ordinary_closed_unit = [kind](auto const& unit) {
        return unit.kind == kind && (kind != UnitKind::ClosedWindow || unit.origin != ClosedSessionUnit::Origin::StartupRecovery);
    };
    size_t count = 0;
    for (auto const& unit : m_closed_units) {
        if (is_ordinary_closed_unit(unit))
            ++count;
    }
    for (size_t i = 0; count > max_units && i < m_closed_units.size();) {
        if (is_ordinary_closed_unit(m_closed_units[i])) {
            m_closed_units.remove(i);
            --count;
        } else {
            ++i;
        }
    }
}

Vector<SessionWindowId> SessionStore::TransientStorage::remove_closed_units_since(UnixDateTime since)
{
    Vector<SessionWindowId> removed_units;
    m_closed_units.remove_all_matching([&](auto const& unit) {
        if (unit.closed_time < since)
            return false;
        removed_units.append(unit.session_id);
        return true;
    });
    return removed_units;
}

// The bounded active_url reads reject an over-cap cell, so writes past the cap durably degrade to
// about:blank; the transient plane keeps the real URL for in-session reopens.
static String persistable_active_url(URL::URL const& url)
{
    auto serialized = url.serialize();
    if (serialized.byte_count() <= MAX_ACTIVE_URL_BYTES)
        return serialized;
    if (WebView::history_debug_enabled())
        dbgln("[History] Active URL exceeds the persisted cap; storing about:blank");
    return URL::about_blank().serialize();
}

ErrorOr<void> SessionStore::PersistedStorage::apply_tab_row_write(TabWrite const& write)
{
    switch (write.snapshot_disposition) {
    case SnapshotDisposition::Preserve:
        break;
    case SnapshotDisposition::Replace:
        TRY(delete_session_history_snapshot(database, statements.snapshot_statements, write.id));
        TRY(store_session_history_snapshot(database, statements.snapshot_statements, write.id, *write.snapshot));
        break;
    case SnapshotDisposition::Clear:
        TRY(delete_session_history_snapshot(database, statements.snapshot_statements, write.id));
        break;
    }

    TRY(database->try_execute_bound_statement(statements.update_tab_row, [&](auto& bind) -> ErrorOr<void> {
        TRY(bind("active_url"sv, persistable_active_url(write.url)));
        TRY(bind("current_used_step_index"sv, write.current_used_step_index));
        TRY(bind("pinned"sv, i64 { write.pinned ? 1 : 0 }));
        TRY(bind("id"sv, write.id));
        return {};
    }));
    return {};
}

ErrorOr<void> SessionStore::PersistedStorage::apply_window_metadata(WindowMetadataWrite const& write)
{
    i64 tab_ordinal = 0;
    for (auto tab_id : write.tabs_in_order) {
        TRY(database->try_execute_bound_statement(statements.update_tab_placement, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind("session_id"sv, write.id));
            TRY(bind("tab_ordinal"sv, tab_ordinal));
            TRY(bind("pinned"sv, i64 { write.pinned_tabs.contains(tab_id) ? 1 : 0 }));
            TRY(bind("id"sv, tab_id));
            return {};
        }));
        ++tab_ordinal;
    }

    TRY(write_session_metadata(write.id, write.active_tab_index, write.activation_sequence));
    // A write for a window that's already closing carries no geometry, and leaves its saved one as it is.
    if (write.geometry.has_value())
        TRY(write_session_geometry(write.id, *write.geometry));
    return {};
}

ErrorOr<void> SessionStore::PersistedStorage::insert_closed_unit_row(ClosedUnitWrite const& write)
{
    return database->try_execute_bound_statement(statements.insert_session, [&](auto& bind) -> ErrorOr<void> {
        TRY(bind("id"sv, write.id));
        TRY(bind("kind"sv, to_underlying(write.kind)));
        TRY(bind("closed_time"sv, write.closed_at));
        TRY(bind("close_sequence"sv, write.close_sequence));
        TRY(bind("source_window_id"sv, write.source_window_id));
        TRY(bind("source_tab_index"sv, write.source_tab_index));
        TRY(bind("origin"sv, to_underlying(write.origin)));
        TRY(bind("active_tab_index"sv, write.active_tab_index));
        return {};
    });
}

ErrorOr<void> SessionStore::PersistedStorage::delete_tab_rows(SessionTabId tab_id)
{
    return database->try_execute_bound_statement(statements.delete_tab, [&](auto& bind) -> ErrorOr<void> {
        return bind("id"sv, tab_id);
    });
}

ErrorOr<void> SessionStore::PersistedStorage::insert_open_window(SessionWindowId window_id)
{
    return database->try_execute_bound_statement(statements.insert_session, [&](auto& bind) -> ErrorOr<void> {
        TRY(bind("id"sv, window_id));
        TRY(bind("kind"sv, to_underlying(UnitKind::OpenWindow)));
        TRY(bind("closed_time"sv, 0));
        TRY(bind("close_sequence"sv, 0));
        TRY(bind("source_window_id"sv, Optional<SessionWindowId> {}));
        TRY(bind("source_tab_index"sv, Optional<i64> {}));
        TRY(bind("origin"sv, to_underlying(ClosedSessionUnit::Origin::CloseAction)));
        TRY(bind("active_tab_index"sv, 0));
        return {};
    });
}

ErrorOr<void> SessionStore::PersistedStorage::insert_open_tab_row(TabWrite const& tab, String const& incarnation)
{
    TRY(database->try_execute_bound_statement(statements.insert_tab, [&](auto& bind) -> ErrorOr<void> {
        TRY(bind("id"sv, tab.id));
        TRY(bind("session_id"sv, tab.window_id));
        TRY(bind("tab_ordinal"sv, tab.tab_ordinal));
        TRY(bind("active_url"sv, persistable_active_url(tab.url)));
        TRY(bind("current_used_step_index"sv, tab.current_used_step_index));
        return {};
    }));
    TRY(database->try_execute_bound_statement(statements.update_tab_identity, [&](auto& bind) -> ErrorOr<void> {
        TRY(bind("tab_id"sv, tab.id));
        TRY(bind("incarnation"sv, incarnation));
        return {};
    }));
    auto stored_incarnation = TRY(tab_incarnation(tab.id));
    if (!stored_incarnation.has_value() || stored_incarnation.value() != incarnation)
        return Error::from_string_literal("Unable to persist logical tab identity");
    return {};
}

ErrorOr<bool> SessionStore::PersistedStorage::open_tab(OpenTabWrite const& write)
{
    bool unit_is_gone = false;
    TRY(database->transaction([&]() -> ErrorOr<void> {
        if (!write.reopened_from_unit.has_value())
            TRY(insert_open_tab_row(write.tab, write.incarnation));
        TRY(apply_window_metadata(write.window));
        if (write.reopened_from_unit.has_value())
            unit_is_gone = TRY(compact_closed_unit(*write.reopened_from_unit));
        return {};
    }));
    return unit_is_gone;
}

ErrorOr<void> SessionStore::PersistedStorage::append_tabs(Vector<TabWrite> const& tabs, ReadonlySpan<String> incarnations, WindowMetadataWrite const& window, String const& stack_snapshot)
{
    if (tabs.size() != incarnations.size())
        return Error::from_string_literal("Mismatched tab and identity count in bookmark import");
    return database->transaction([&]() -> ErrorOr<void> {
        for (size_t index = 0; index < tabs.size(); ++index)
            TRY(insert_open_tab_row(tabs[index], incarnations[index]));
        TRY(apply_window_metadata(window));
        return write_tab_model_stack_snapshot(window.id, stack_snapshot);
    });
}

ErrorOr<Optional<String>> SessionStore::PersistedStorage::tab_incarnation(SessionTabId tab_id) const
{
    Optional<String> incarnation;
    TRY(database->try_execute_bound_statement(
        statements.select_tab_identity,
        [&](auto& bind) -> ErrorOr<void> { return bind("tab_id"sv, tab_id); },
        [&](Database::ResultRow& row) -> ErrorOr<void> {
            if (incarnation.has_value())
                return Error::from_string_literal("Duplicate logical tab incarnation rows");
            auto value = TRY(row.read_text("incarnation"sv, 32));
            if (!WebView::LogicalTabIdentity { tab_id, value }.is_valid())
                return Error::from_string_literal("Invalid logical tab incarnation");
            incarnation = move(value);
            return {};
        }));
    return incarnation;
}

ErrorOr<Vector<WebView::LogicalTabIdentity>> SessionStore::PersistedStorage::tab_identities_for_window(SessionWindowId window_id) const
{
    Vector<WebView::LogicalTabIdentity> identities;
    TRY(database->try_execute_bound_statement(
        statements.select_window_tab_identities,
        [&](auto& bind) -> ErrorOr<void> { return bind("session_id"sv, window_id); },
        [&](Database::ResultRow& row) -> ErrorOr<void> {
            auto tab_id = TRY(row.read_integer<i64>("tab_id"sv));
            auto incarnation = TRY(row.read_text("incarnation"sv, 32));
            auto identity = WebView::LogicalTabIdentity { tab_id, incarnation };
            if (!identity.is_valid())
                return Error::from_string_literal("Invalid logical tab identity in session window");
            identities.append(move(identity));
            return {};
        }));
    return identities;
}

ErrorOr<Optional<String>> SessionStore::PersistedStorage::tab_model_stack_snapshot(SessionWindowId window_id) const
{
    Optional<String> snapshot;
    TRY(database->try_execute_bound_statement(
        statements.select_tab_model_snapshot,
        [&](auto& bind) -> ErrorOr<void> {
            TRY(bind("id"sv, window_id));
            return bind("open_window_kind"sv, to_underlying(UnitKind::OpenWindow));
        },
        [&](Database::ResultRow& row) -> ErrorOr<void> {
            if (snapshot.has_value())
                return Error::from_string_literal("Duplicate open-window snapshot rows");
            snapshot = TRY(row.read_optional_text("tab_model_snapshot"sv, WebView::TabModelStackSnapshot::maximum_serialized_bytes));
            return {};
        }));
    return snapshot;
}

ErrorOr<void> SessionStore::PersistedStorage::write_tab_model_stack_snapshot(SessionWindowId window_id, String const& snapshot)
{
    if (snapshot.byte_count() > WebView::TabModelStackSnapshot::maximum_serialized_bytes)
        return Error::from_string_literal("Tab stack metadata exceeds the storage limit");
    size_t matching_windows = 0;
    TRY(database->try_execute_bound_statement(
        statements.select_open_window_id,
        [&](auto& bind) -> ErrorOr<void> {
            TRY(bind("id"sv, window_id));
            return bind("open_window_kind"sv, to_underlying(UnitKind::OpenWindow));
        },
        [&](Database::ResultRow&) -> ErrorOr<void> {
            ++matching_windows;
            return {};
        }));
    if (matching_windows != 1)
        return Error::from_string_literal("Native session window changed before saving stack metadata");
    return database->try_execute_bound_statement(statements.update_tab_model_snapshot, [&](auto& bind) -> ErrorOr<void> {
        TRY(bind("snapshot"sv, snapshot));
        TRY(bind("id"sv, window_id));
        return bind("open_window_kind"sv, to_underlying(UnitKind::OpenWindow));
    });
}

ErrorOr<void> SessionStore::PersistedStorage::flush_tab(TabWrite const& write)
{
    return database->transaction([&]() -> ErrorOr<void> {
        return apply_tab_row_write(write);
    });
}

ErrorOr<void> SessionStore::PersistedStorage::write_windows_metadata(Vector<WindowMetadataWrite> const& writes)
{
    return database->transaction([&]() -> ErrorOr<void> {
        for (auto const& write : writes)
            TRY(apply_window_metadata(write));
        return {};
    });
}

ErrorOr<void> SessionStore::PersistedStorage::transfer_stack_windows(WindowMetadataWrite const& source, ReadonlySpan<SessionTabId> source_tabs_before, Optional<String> const& expected_source_snapshot, String const& source_snapshot, WindowMetadataWrite const& target, ReadonlySpan<SessionTabId> target_tabs_before, Optional<String> const& expected_target_snapshot, String const& target_snapshot)
{
    return database->transaction([&]() -> ErrorOr<void> {
        auto verify_window = [&](SessionWindowId window_id, ReadonlySpan<SessionTabId> expected_tabs, Optional<String> const& expected_snapshot) -> ErrorOr<void> {
            Vector<SessionTabId> actual_tabs;
            TRY(database->try_execute_bound_statement(
                statements.select_session_tabs,
                [&](auto& bind) -> ErrorOr<void> { return bind("session_id"sv, window_id); },
                [&](Database::ResultRow& row) -> ErrorOr<void> {
                    auto tab_id = TRY(row.read_integer<i64>("id"sv));
                    auto ordinal = TRY(row.read_integer<i64>("tab_ordinal"sv));
                    if (ordinal < 0 || static_cast<size_t>(ordinal) != actual_tabs.size())
                        return Error::from_string_literal("Native tab order changed before stack transfer");
                    actual_tabs.append(tab_id);
                    return {};
                }));
            if (actual_tabs.size() != expected_tabs.size())
                return Error::from_string_literal("Native tab membership changed before stack transfer");
            for (size_t index = 0; index < actual_tabs.size(); ++index) {
                if (actual_tabs[index] != expected_tabs[index])
                    return Error::from_string_literal("Native tab order changed before stack transfer");
            }
            auto current_snapshot = TRY(tab_model_stack_snapshot(window_id));
            if (current_snapshot != expected_snapshot)
                return Error::from_string_literal("Saved stack metadata changed before stack transfer");
            return {};
        };

        TRY(verify_window(source.id, source_tabs_before, expected_source_snapshot));
        TRY(verify_window(target.id, target_tabs_before, expected_target_snapshot));
        TRY(apply_window_metadata(source));
        TRY(apply_window_metadata(target));
        TRY(write_tab_model_stack_snapshot(source.id, source_snapshot));
        TRY(write_tab_model_stack_snapshot(target.id, target_snapshot));
        return {};
    });
}

ErrorOr<void> SessionStore::PersistedStorage::close_tab(ClosedTabWrite const& write)
{
    return database->transaction([&]() -> ErrorOr<void> {
        TRY(insert_closed_unit_row(write.unit));
        // Retried closes may no longer have their original tab row.
        TRY(database->try_execute_bound_statement(statements.insert_tab_if_missing, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind("id"sv, write.tab.id));
            TRY(bind("session_id"sv, write.unit.id));
            TRY(bind("tab_ordinal"sv, 0));
            TRY(bind("active_url"sv, persistable_active_url(write.tab.url)));
            TRY(bind("current_used_step_index"sv, write.tab.current_used_step_index));
            return {};
        }));
        TRY(database->try_execute_bound_statement(statements.update_tab_parent, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind("session_id"sv, write.unit.id));
            TRY(bind("tab_ordinal"sv, 0));
            TRY(bind("id"sv, write.tab.id));
            return {};
        }));
        TRY(apply_tab_row_write(write.tab));
        if (write.remaining_window.has_value())
            TRY(apply_window_metadata(*write.remaining_window));
        return prune_closed_units(UnitKind::ClosedTab, write.retention_limit);
    });
}

ErrorOr<void> SessionStore::PersistedStorage::close_window(ClosedWindowWrite const& write)
{
    return database->transaction([&]() -> ErrorOr<void> {
        i64 tab_ordinal = 0;
        for (auto const& member : write.members) {
            TRY(apply_tab_row_write(member));
            TRY(database->try_execute_bound_statement(statements.update_tab_parent, [&](auto& bind) -> ErrorOr<void> {
                TRY(bind("session_id"sv, write.unit.id));
                TRY(bind("tab_ordinal"sv, tab_ordinal));
                TRY(bind("id"sv, member.id));
                return {};
            }));
            ++tab_ordinal;
        }
        TRY(database->try_execute_bound_statement(statements.update_session_closed, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind("kind"sv, to_underlying(write.unit.kind)));
            TRY(bind("closed_time"sv, write.unit.closed_at));
            TRY(bind("close_sequence"sv, write.unit.close_sequence));
            TRY(bind("source_window_id"sv, write.unit.source_window_id));
            TRY(bind("source_tab_index"sv, write.unit.source_tab_index));
            TRY(bind("origin"sv, to_underlying(write.unit.origin)));
            TRY(bind("active_tab_index"sv, write.unit.active_tab_index));
            TRY(bind("restore_at_launch"sv, i64 { write.unit.restore_at_launch ? 1 : 0 }));
            TRY(bind("id"sv, write.unit.id));
            return {};
        }));
        return prune_closed_units(UnitKind::ClosedWindow, write.retention_limit);
    });
}

ErrorOr<void> SessionStore::PersistedStorage::discard_tab(DiscardTabWrite const& write)
{
    return database->transaction([&]() -> ErrorOr<void> {
        TRY(delete_tab_rows(write.id));
        if (write.remaining_window.has_value())
            TRY(apply_window_metadata(*write.remaining_window));
        return {};
    });
}

ErrorOr<void> SessionStore::PersistedStorage::clear_closed_units(ClearClosedUnitsWrite const& write)
{
    return database->transaction([&]() -> ErrorOr<void> {
        for (auto closed_unit : write.closed_units) {
            TRY(database->try_execute_bound_statement(statements.delete_session, [&](auto& bind) -> ErrorOr<void> {
                return bind("id"sv, closed_unit);
            }));
        }
        for (auto const& pending_tab : write.pending_tabs) {
            TRY(delete_tab_rows(pending_tab.id));
            if (pending_tab.remaining_window.has_value())
                TRY(apply_window_metadata(*pending_tab.remaining_window));
        }
        for (auto pending_window : write.pending_windows) {
            TRY(database->try_execute_bound_statement(statements.delete_session, [&](auto& bind) -> ErrorOr<void> {
                return bind("id"sv, pending_window);
            }));
        }
        return {};
    });
}

ErrorOr<void> SessionStore::PersistedStorage::write_session_metadata(SessionWindowId window_id, i64 active_tab_index, i64 activation_sequence)
{
    return database->try_execute_bound_statement(statements.update_session_metadata, [&](auto& bind) -> ErrorOr<void> {
        TRY(bind("active_tab_index"sv, active_tab_index));
        TRY(bind("activation_sequence"sv, activation_sequence));
        TRY(bind("id"sv, window_id));
        return {};
    });
}

ErrorOr<void> SessionStore::PersistedStorage::write_session_geometry(SessionWindowId window_id, SessionWindowGeometry const& geometry)
{
    return database->try_execute_bound_statement(statements.update_session_geometry, [&](auto& bind) -> ErrorOr<void> {
        TRY(bind("x"sv, i64 { geometry.x }));
        TRY(bind("y"sv, i64 { geometry.y }));
        TRY(bind("width"sv, i64 { geometry.width }));
        TRY(bind("height"sv, i64 { geometry.height }));
        TRY(bind("maximized"sv, i64 { geometry.maximized ? 1 : 0 }));
        TRY(bind("id"sv, window_id));
        return {};
    });
}

ErrorOr<void> SessionStore::PersistedStorage::clear_restore_at_launch()
{
    return database->try_execute_bound_statement(statements.clear_restore_at_launch, [](auto&) -> ErrorOr<void> { return {}; });
}

ErrorOr<void> SessionStore::PersistedStorage::demote_to_startup_recovery_unit(SessionWindowId window_id, UnixDateTime recovered_at, IdAllocator& close_sequence_allocator)
{
    auto close_sequence = TRY(close_sequence_allocator.allocate());
    return database->try_execute_bound_statement(statements.recover_open_session, [&](auto& bind) -> ErrorOr<void> {
        TRY(bind("closed_window_kind"sv, to_underlying(UnitKind::ClosedWindow)));
        TRY(bind("closed_time"sv, recovered_at));
        TRY(bind("close_sequence"sv, close_sequence));
        TRY(bind("origin"sv, to_underlying(ClosedSessionUnit::Origin::StartupRecovery)));
        TRY(bind("id"sv, window_id));
        return {};
    });
}

ErrorOr<void> SessionStore::PersistedStorage::reopen_session(SessionWindowId window_id)
{
    return database->try_execute_bound_statement(statements.reopen_closed_session, [&](auto& bind) -> ErrorOr<void> {
        TRY(bind("open_window_kind"sv, to_underlying(UnitKind::OpenWindow)));
        TRY(bind("origin"sv, to_underlying(ClosedSessionUnit::Origin::CloseAction)));
        TRY(bind("id"sv, window_id));
        return {};
    });
}

// A row that fails validation is deleted, so the window keeps only tabs it can restore.
ErrorOr<Vector<SessionStore::RecoveredTab>> SessionStore::PersistedStorage::read_recovered_tabs(SessionWindowId window_id)
{
    Vector<RecoveredTab> tabs;
    Vector<SessionTabId> corrupt_tabs;
    TRY(database->try_execute_bound_statement(
        statements.select_session_tabs,
        [&](auto& bind) -> ErrorOr<void> {
            return bind("session_id"sv, window_id);
        },
        [&](Database::ResultRow& row) -> ErrorOr<void> {
            auto tab_id = row.read_integer<SessionTabId>("id"sv);
            if (tab_id.is_error())
                return {};
            auto tab = [&]() -> ErrorOr<RecoveredTab> {
                auto url = URL::Parser::basic_parse(TRY(row.read_text("active_url"sv, MAX_ACTIVE_URL_BYTES)));
                if (!url.has_value())
                    return Error::from_string_literal("Session tab has an unparseable active url");
                return RecoveredTab {
                    .id = tab_id.value(),
                    .ordinal = TRY(row.read_integer<i64>("tab_ordinal"sv)),
                    .url = url.release_value(),
                    .current_used_step_index = TRY(row.read_integer<size_t>("current_used_step_index"sv)),
                    .pinned = TRY(row.read_integer<i64>("pinned"sv)) != 0,
                };
            }();
            if (tab.is_error())
                corrupt_tabs.append(tab_id.value());
            else
                tabs.append(tab.release_value());
            return {};
        }));

    // Buffered so the deletes never run while the select is still stepping.
    for (auto tab_id : corrupt_tabs)
        TRY(delete_tab_rows(tab_id));
    return tabs;
}

ErrorOr<void> SessionStore::PersistedStorage::reparent_tabs(SessionWindowId window_id, Vector<RecoveredTab> const& tabs)
{
    i64 tab_ordinal = 0;
    for (auto const& tab : tabs) {
        TRY(database->try_execute_bound_statement(statements.update_tab_parent, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind("session_id"sv, window_id));
            TRY(bind("tab_ordinal"sv, tab_ordinal));
            TRY(bind("id"sv, tab.id));
            return {};
        }));
        ++tab_ordinal;
    }
    return {};
}

ErrorOr<SessionStore::RecoveryResult> SessionStore::PersistedStorage::recover_open_windows(RecoveryWrite const& write, IdAllocator& session_id_allocator, IdAllocator& close_sequence_allocator)
{
    RecoveryResult result;
    TRY(database->transaction([&]() -> ErrorOr<void> {
        auto run_start = TRY(record_run_start());
        result.consecutive_unclean_exits = run_start.consecutive_unclean_exits;
        result.follows_restart = run_start.follows_restart;
        auto policy = result.consecutive_unclean_exits >= UNCLEAN_EXITS_THAT_STOP_LAUNCH_RESTORE ? SessionLaunchPolicy::None : write.policy;
        if (result.follows_restart)
            policy = SessionLaunchPolicy::Everything;

        TRY(database->try_execute_bound_statement(statements.delete_empty_open_sessions, [&](auto& bind) -> ErrorOr<void> {
            return bind("open_window_kind"sv, to_underlying(UnitKind::OpenWindow));
        }));

        struct Candidate {
            SessionWindowId id { 0 };
            i64 active_tab_index { 0 };
            i64 activation_sequence { 0 };
            bool was_open { true };
            Optional<SessionWindowGeometry> geometry;
        };
        Vector<Candidate> candidates;
        auto read_candidate = [&](Database::ResultRow& row, bool was_open) -> ErrorOr<void> {
            auto geometry = read_window_geometry(row);
            candidates.append({
                .id = TRY(row.read_integer<SessionWindowId>("id"sv)),
                .active_tab_index = TRY(row.read_integer<i64>("active_tab_index"sv)),
                .activation_sequence = TRY(row.read_integer<i64>("activation_sequence"sv)),
                .was_open = was_open,
                .geometry = geometry.is_error() ? Optional<SessionWindowGeometry> {} : geometry.release_value(),
            });
            return {};
        };
        TRY(database->try_execute_bound_statement(
            statements.select_open_sessions,
            [&](auto& bind) -> ErrorOr<void> {
                return bind("open_window_kind"sv, to_underlying(UnitKind::OpenWindow));
            },
            [&](Database::ResultRow& row) { return read_candidate(row, true); }));

        // With no window left open, the last window closed counts as left open.
        if (candidates.is_empty() && policy != SessionLaunchPolicy::None) {
            TRY(database->try_execute_bound_statement(
                statements.select_restore_at_launch_session,
                [&](auto& bind) -> ErrorOr<void> {
                    TRY(bind("closed_window_kind"sv, to_underlying(UnitKind::ClosedWindow)));
                    TRY(bind("close_action_origin"sv, to_underlying(ClosedSessionUnit::Origin::CloseAction)));
                    return {};
                },
                [&](Database::ResultRow& row) { return read_candidate(row, false); }));
        }
        TRY(clear_restore_at_launch());

        for (auto const& candidate : candidates) {
            if (policy == SessionLaunchPolicy::None) {
                if (candidate.was_open)
                    TRY(demote_to_startup_recovery_unit(candidate.id, write.recovered_at, close_sequence_allocator));
                continue;
            }

            auto tabs = TRY(read_recovered_tabs(candidate.id));
            auto active_tab = tabs.find_first_index_if([&](auto const& tab) { return tab.ordinal == candidate.active_tab_index; });

            Vector<RecoveredTab> pinned_tabs;
            Vector<RecoveredTab> unpinned_tabs;
            Optional<size_t> active_pinned_tab;
            Optional<size_t> active_unpinned_tab;
            for (size_t i = 0; i < tabs.size(); ++i) {
                auto is_active = active_tab == i;
                if (tabs[i].pinned) {
                    if (is_active)
                        active_pinned_tab = pinned_tabs.size();
                    pinned_tabs.append(move(tabs[i]));
                } else {
                    if (is_active)
                        active_unpinned_tab = unpinned_tabs.size();
                    unpinned_tabs.append(move(tabs[i]));
                }
            }

            if (policy == SessionLaunchPolicy::Everything) {
                if (pinned_tabs.is_empty() && unpinned_tabs.is_empty()) {
                    TRY(delete_session_rows(candidate.id));
                    continue;
                }
                if (!candidate.was_open)
                    TRY(reopen_session(candidate.id));

                // The pinned tabs always lead their window, so a saved order with an unpinned tab ahead of a pinned one
                // is put right here, with the same tab active.
                auto active_tab_index = index_as_i64(active_pinned_tab.value_or(active_unpinned_tab.has_value() ? pinned_tabs.size() + *active_unpinned_tab : 0));
                auto window_tabs = move(pinned_tabs);
                window_tabs.extend(move(unpinned_tabs));
                TRY(reparent_tabs(candidate.id, window_tabs));
                TRY(write_session_metadata(candidate.id, active_tab_index, candidate.activation_sequence));
                result.windows.append({ .id = candidate.id, .tabs = move(window_tabs), .active_tab_index = active_tab_index, .activation_sequence = candidate.activation_sequence, .geometry = candidate.geometry });
                continue;
            }

            if (!pinned_tabs.is_empty()) {
                auto pinned_window_id = TRY(session_id_allocator.allocate());
                TRY(insert_open_window(pinned_window_id));
                TRY(reparent_tabs(pinned_window_id, pinned_tabs));
                auto pinned_active_tab_index = index_as_i64(active_pinned_tab.value_or(0));
                TRY(write_session_metadata(pinned_window_id, pinned_active_tab_index, candidate.activation_sequence));
                if (candidate.geometry.has_value())
                    TRY(write_session_geometry(pinned_window_id, *candidate.geometry));
                result.windows.append({ .id = pinned_window_id, .tabs = move(pinned_tabs), .active_tab_index = pinned_active_tab_index, .activation_sequence = candidate.activation_sequence, .geometry = candidate.geometry });
            }

            if (unpinned_tabs.is_empty()) {
                // Any tab rows that were kept have moved, so deleting the window takes nothing else with it.
                TRY(delete_session_rows(candidate.id));
            } else {
                TRY(reparent_tabs(candidate.id, unpinned_tabs));
                TRY(write_session_metadata(candidate.id, index_as_i64(active_unpinned_tab.value_or(0)), candidate.activation_sequence));
                if (candidate.was_open)
                    TRY(demote_to_startup_recovery_unit(candidate.id, write.recovered_at, close_sequence_allocator));
            }
        }

        // Pending recovery windows stay in the closed stack until the user restores or clears them. Only
        // windows that are still open (or the latest ordinary close marked for launch) enter the launch plan.
        TRY(prune_closed_units(UnitKind::ClosedTab, write.closed_tab_limit));
        return prune_closed_units(UnitKind::ClosedWindow, write.closed_window_limit);
    }));
    return result;
}

ErrorOr<void> SessionStore::PersistedStorage::delete_session_rows(SessionWindowId window_id)
{
    return database->try_execute_bound_statement(statements.delete_session, [&](auto& bind) -> ErrorOr<void> {
        return bind("id"sv, window_id);
    });
}

ErrorOr<void> SessionStore::PersistedStorage::write_lifecycle(bool clean_exit, u32 consecutive_unclean_exits, bool restart)
{
    return database->try_execute_bound_statement(statements.write_lifecycle, [&](auto& bind) -> ErrorOr<void> {
        TRY(bind("clean_exit"sv, i64 { clean_exit ? 1 : 0 }));
        TRY(bind("consecutive_unclean_exits"sv, i64 { consecutive_unclean_exits }));
        TRY(bind("restart"sv, i64 { restart ? 1 : 0 }));
        return {};
    });
}

// Only the windows that the next launch brings back stay: those left open, and the last window closed, which counts as
// left open. Their unpinned tabs, and every tab and window closed before, go with all of their history.
ErrorOr<void> SessionStore::PersistedStorage::forget_all_but_pinned_tabs()
{
    TRY(database->transaction([&]() -> ErrorOr<void> {
        TRY(database->try_execute_bound_statement(statements.delete_closed_units_left_closed, [&](auto& bind) -> ErrorOr<void> {
            return bind("open_window_kind"sv, to_underlying(UnitKind::OpenWindow));
        }));
        TRY(database->try_execute_bound_statement(statements.delete_unpinned_tabs, [](auto&) -> ErrorOr<void> { return {}; }));
        TRY(database->try_execute_bound_statement(statements.delete_empty_sessions, [](auto&) -> ErrorOr<void> { return {}; }));
        return {};
    }));

    // A deleted row stays in the files, in the space that it took up and in the write-ahead log, until something writes
    // over it. Rewriting the database leaves only what remains, which is little, and emptying the log removes the rest.
    TRY(database->execute_raw("VACUUM;"));
    TRY(database->execute_raw("PRAGMA wal_checkpoint(TRUNCATE);"));
    return {};
}

// Runs inside the recovery transaction, so it opens none of its own.
ErrorOr<SessionStore::PersistedStorage::RunStart> SessionStore::PersistedStorage::record_run_start()
{
    // A first run has no row yet, and counts as following a clean exit.
    bool last_run_exited_cleanly = true;
    bool last_run_restarts = false;
    u32 consecutive_unclean_exits = 0;
    TRY(database->try_execute_bound_statement(
        statements.select_lifecycle,
        [](auto&) -> ErrorOr<void> { return {}; },
        [&](Database::ResultRow& row) -> ErrorOr<void> {
            // A row that fails to read (a value that isn't an integer, or a count outside u32) counts the same way as a
            // first run, so the write below repairs it. Failing recovery instead would leave every later launch with a
            // transient store, since nothing else ever rewrites the row.
            auto clean_exit = row.read_integer<i64>("clean_exit"sv);
            auto unclean_exits = row.read_integer<u32>("consecutive_unclean_exits"sv);
            auto restart = row.read_integer<i64>("restart"sv);
            if (clean_exit.is_error() || unclean_exits.is_error() || restart.is_error())
                return {};
            last_run_exited_cleanly = clean_exit.value() != 0;
            last_run_restarts = restart.value() != 0;
            consecutive_unclean_exits = unclean_exits.value();
            return {};
        }));

    if (last_run_exited_cleanly)
        consecutive_unclean_exits = 0;
    else if (consecutive_unclean_exits < NumericLimits<u32>::max())
        ++consecutive_unclean_exits;

    // This run counts as unclean until mark_clean_exit() says otherwise. A run that ended to restart the browser brings
    // back every window that it left open, and only the run right after it does.
    TRY(write_lifecycle(false, consecutive_unclean_exits));
    return RunStart { .consecutive_unclean_exits = consecutive_unclean_exits, .follows_restart = last_run_exited_cleanly && last_run_restarts };
}

ErrorOr<void> SessionStore::PersistedStorage::prune_closed_units(UnitKind kind, u32 max_units)
{
    return database->try_execute_bound_statement(statements.prune_closed, [&](auto& bind) -> ErrorOr<void> {
        TRY(bind("kind"sv, to_underlying(kind)));
        TRY(bind("closed_window_kind"sv, to_underlying(UnitKind::ClosedWindow)));
        TRY(bind("startup_recovery_origin"sv, to_underlying(ClosedSessionUnit::Origin::StartupRecovery)));
        TRY(bind("max_units"sv, max_units));
        return {};
    });
}

ErrorOr<SessionStore::IdAllocator> SessionStore::IdAllocator::create_from_maximum(Database::Database& database, Database::StatementID statement_id)
{
    auto maximum = TRY(database.try_execute_bound_statement_one<Optional<i64>>(
        statement_id,
        [](auto&) -> ErrorOr<void> { return {}; },
        [](Database::ResultRow& row) -> ErrorOr<Optional<i64>> {
            return row.read_optional_integer<i64>("maximum_id"sv);
        }));
    return IdAllocator { maximum.value_or(0) };
}

ErrorOr<i64> SessionStore::IdAllocator::allocate()
{
    Checked<i64> next_id = m_last_used;
    next_id += 1;
    if (next_id.has_overflow())
        return Error::from_string_literal("Id allocator has exhausted its id space");
    m_last_used = next_id.value();
    return m_last_used;
}

ErrorOr<SessionStore::IdAllocators> SessionStore::PersistedStorage::create_id_allocators()
{
    return IdAllocators {
        .session_ids = TRY(IdAllocator::create_from_maximum(database, statements.select_max_session_id)),
        .tab_ids = TRY(IdAllocator::create_from_maximum(database, statements.select_max_tab_id)),
        .close_sequences = TRY(IdAllocator::create_from_maximum(database, statements.select_max_close_sequence)),
        .activation_sequences = TRY(IdAllocator::create_from_maximum(database, statements.select_max_activation_sequence)),
    };
}

ErrorOr<WebView::SessionHistorySnapshot> SessionStore::PersistedStorage::load_tab_snapshot(SessionTabId tab_id, size_t current_used_step_index)
{
    return load_session_history_snapshot(database, statements.snapshot_statements, tab_id, current_used_step_index);
}

ErrorOr<Vector<SessionStore::ClosedUnit>> SessionStore::PersistedStorage::load_closed_units()
{
    // Buffered so the invalid-unit deletes below never run while this select is still stepping.
    struct SessionRow {
        Optional<i64> session_id;
        Optional<UnixDateTime> closed_time;
        Optional<SessionCloseSequence> close_sequence;
        Optional<SessionWindowId> source_window_id;
        Optional<i64> source_tab_index;
        Optional<ClosedSessionUnit::Origin> origin;
        // Empty when the stored index is not a usable one, which retires only this unit.
        Optional<i64> active_tab_index;
        Optional<SessionWindowGeometry> geometry;
    };

    Vector<ClosedUnit> units;
    for (auto kind : { UnitKind::ClosedTab, UnitKind::ClosedWindow }) {
        Vector<SessionRow> session_rows;
        TRY(database->try_execute_bound_statement(
            statements.select_closed_sessions,
            [&](auto& bind) -> ErrorOr<void> {
                return bind("kind"sv, to_underlying(kind));
            },
            [&](Database::ResultRow& row) -> ErrorOr<void> {
                auto active_tab_index = row.read_integer<i64>("active_tab_index"sv);
                auto close_sequence = row.read_integer<SessionCloseSequence>("close_sequence"sv);
                auto source_window_id = row.read_optional_integer<SessionWindowId>("source_window_id"sv);
                auto source_tab_index = row.read_optional_integer<i64>("source_tab_index"sv);
                auto origin = row.read_integer<i64>("origin"sv);
                auto session_id = row.read_integer<i64>("id"sv);
                auto closed_time = row.read_integer<i64>("closed_time"sv);
                auto geometry = read_window_geometry(row);

                Optional<ClosedSessionUnit::Origin> validated_origin;
                if (!origin.is_error()) {
                    if (origin.value() == to_underlying(ClosedSessionUnit::Origin::CloseAction))
                        validated_origin = ClosedSessionUnit::Origin::CloseAction;
                    else if (origin.value() == to_underlying(ClosedSessionUnit::Origin::StartupRecovery))
                        validated_origin = ClosedSessionUnit::Origin::StartupRecovery;
                }

                session_rows.append({
                    .session_id = !session_id.is_error() ? Optional<i64> { session_id.value() } : Optional<i64> {},
                    .closed_time = !closed_time.is_error() ? Optional<UnixDateTime> { UnixDateTime::from_milliseconds_since_epoch(closed_time.value()) } : Optional<UnixDateTime> {},
                    .close_sequence = !close_sequence.is_error() && close_sequence.value() >= 0 ? Optional<SessionCloseSequence> { close_sequence.value() } : Optional<SessionCloseSequence> {},
                    .source_window_id = !source_window_id.is_error() && source_window_id.value().value_or(0) > 0 ? source_window_id.value() : Optional<SessionWindowId> {},
                    .source_tab_index = !source_tab_index.is_error() && source_tab_index.value().value_or(-1) >= 0 ? source_tab_index.value() : Optional<i64> {},
                    .origin = validated_origin,
                    .active_tab_index = !active_tab_index.is_error() && active_tab_index.value() >= 0 ? Optional<i64> { active_tab_index.value() } : Optional<i64> {},
                    .geometry = geometry.is_error() ? Optional<SessionWindowGeometry> {} : geometry.release_value(),
                });
                return {};
            }));

        for (auto const& session_row : session_rows) {
            if (!session_row.session_id.has_value())
                continue;

            Vector<ClosedTab> tabs;
            bool unit_invalid = false;
            auto tabs_result = database->try_execute_bound_statement(
                statements.select_session_tabs,
                [&](auto& bind) -> ErrorOr<void> {
                    return bind("session_id"sv, *session_row.session_id);
                },
                [&](Database::ResultRow& row) -> ErrorOr<void> {
                    auto row_result = [&]() -> ErrorOr<void> {
                        if (TRY(row.read_integer<size_t>("tab_ordinal"sv)) != tabs.size())
                            return Error::from_string_literal("Closed session tab ordinals are not contiguous");
                        auto current_used_step_index = TRY(row.read_integer<size_t>("current_used_step_index"sv));
                        auto url = URL::Parser::basic_parse(TRY(row.read_text("active_url"sv, MAX_ACTIVE_URL_BYTES)));
                        if (!url.has_value())
                            return Error::from_string_literal("Closed session tab has an unparseable active url");
                        auto pinned = TRY(row.read_integer<i64>("pinned"sv)) != 0;
                        tabs.append({
                            .active_url = url.release_value(),
                            .tab_id = TRY(row.read_integer<i64>("id"sv)),
                            .current_used_step_index = current_used_step_index,
                            .history = {},
                            .pinned = pinned,
                        });
                        return {};
                    }();
                    if (row_result.is_error())
                        unit_invalid = true;
                    return row_result;
                });

            // Only row-validation failures retire the unit.
            if (tabs_result.is_error() && !unit_invalid)
                return tabs_result.release_error();

            if (unit_invalid || tabs.is_empty() || !session_row.closed_time.has_value() || !session_row.close_sequence.has_value() || !session_row.origin.has_value() || !session_row.active_tab_index.has_value()) {
                // Cleanup is best-effort after the invalid unit leaves the mirror.
                (void)database->try_execute_bound_statement(statements.delete_session, [&](auto& bind) -> ErrorOr<void> {
                    return bind("id"sv, *session_row.session_id);
                });
                continue;
            }

            units.append({
                .session_id = *session_row.session_id,
                .kind = kind,
                .closed_time = *session_row.closed_time,
                .close_sequence = *session_row.close_sequence,
                // A crash can leave the persisted index pointing past tabs that closed before a flush.
                .active_tab_index = min(*session_row.active_tab_index, index_as_i64(tabs.size() - 1)),
                .source_window_id = session_row.source_window_id,
                .source_tab_index = session_row.source_tab_index,
                .origin = *session_row.origin,
                .tabs = move(tabs),
                .geometry = session_row.geometry,
            });
        }
    }

    quick_sort(units, [](auto const& a, auto const& b) {
        if (a.close_sequence != b.close_sequence)
            return a.close_sequence < b.close_sequence;
        if (a.closed_time != b.closed_time)
            return a.closed_time < b.closed_time;
        return a.session_id < b.session_id;
    });
    return units;
}

ErrorOr<Vector<ClosedSessionTab>> SessionStore::PersistedStorage::read_closed_unit(SessionWindowId unit_id)
{
    Vector<ClosedSessionTab> tabs;
    struct TabRow {
        SessionTabId tab_id { 0 };
        URL::URL active_url;
        size_t current_used_step_index { 0 };
        bool pinned { false };
    };
    Vector<TabRow> tab_rows;
    TRY(database->try_execute_bound_statement(
        statements.select_session_tabs,
        [&](auto& bind) -> ErrorOr<void> {
            return bind("session_id"sv, unit_id);
        },
        [&](Database::ResultRow& row) -> ErrorOr<void> {
            auto validated_row = [&]() -> ErrorOr<TabRow> {
                auto tab_id = TRY(row.read_integer<i64>("id"sv));
                auto current_used_step_index = TRY(row.read_integer<size_t>("current_used_step_index"sv));
                auto url = URL::Parser::basic_parse(TRY(row.read_text("active_url"sv, MAX_ACTIVE_URL_BYTES)));
                if (!url.has_value())
                    return Error::from_string_literal("Closed session tab row is not restorable");
                return TabRow {
                    .tab_id = tab_id,
                    .active_url = url.release_value(),
                    .current_used_step_index = current_used_step_index,
                    .pinned = TRY(row.read_integer<i64>("pinned"sv)) != 0,
                };
            }();
            // Skip corrupt tabs without making the closed unit unreopenable.
            if (!validated_row.is_error())
                tab_rows.append(validated_row.release_value());
            return {};
        }));

    for (auto const& tab_row : tab_rows) {
        auto history = load_session_history_snapshot(database, statements.snapshot_statements, tab_row.tab_id, tab_row.current_used_step_index);
        tabs.append({
            .active_url = tab_row.active_url,
            .history = history.is_error() ? Optional<WebView::SessionHistorySnapshot> {} : Optional<WebView::SessionHistorySnapshot> { history.release_value() },
            .pinned = tab_row.pinned,
        });
    }
    return tabs;
}

ErrorOr<Vector<ClosedSessionTab>> SessionStore::PersistedStorage::load_closed_unit(SessionWindowId unit_id)
{
    Vector<ClosedSessionTab> tabs;
    TRY(database->transaction([&]() -> ErrorOr<void> {
        tabs = TRY(read_closed_unit(unit_id));
        return {};
    }));
    return tabs;
}

ErrorOr<Vector<ClosedSessionTab>> SessionStore::PersistedStorage::take_closed_unit(SessionWindowId unit_id)
{
    Vector<ClosedSessionTab> tabs;
    TRY(database->transaction([&]() -> ErrorOr<void> {
        struct TabRow {
            SessionTabId tab_id { 0 };
            URL::URL active_url;
            size_t current_used_step_index { 0 };
            bool pinned { false };
        };
        Vector<TabRow> tab_rows;
        Vector<SessionTabId> corrupt_tabs;
        TRY(database->try_execute_bound_statement(
            statements.select_session_tabs,
            [&](auto& bind) -> ErrorOr<void> {
                return bind("session_id"sv, unit_id);
            },
            [&](Database::ResultRow& row) -> ErrorOr<void> {
                auto tab_id = TRY(row.read_integer<i64>("id"sv));
                auto validated_row = [&]() -> ErrorOr<TabRow> {
                    auto current_used_step_index = TRY(row.read_integer<size_t>("current_used_step_index"sv));
                    (void)TRY(row.read_integer<i64>("tab_ordinal"sv));
                    auto url = URL::Parser::basic_parse(TRY(row.read_text("active_url"sv, MAX_ACTIVE_URL_BYTES)));
                    if (!url.has_value())
                        return Error::from_string_literal("Closed session tab row is not restorable");
                    return TabRow {
                        .tab_id = tab_id,
                        .active_url = url.release_value(),
                        .current_used_step_index = current_used_step_index,
                        .pinned = TRY(row.read_integer<i64>("pinned"sv)) != 0,
                    };
                }();
                // Skip corrupt tabs without making the closed unit unreopenable.
                if (validated_row.is_error())
                    corrupt_tabs.append(tab_id);
                else
                    tab_rows.append(validated_row.release_value());
                return {};
            }));
        for (auto tab_id : corrupt_tabs)
            TRY(delete_tab_rows(tab_id));
        if (!corrupt_tabs.is_empty())
            (void)TRY(compact_closed_unit(unit_id));

        for (auto const& tab_row : tab_rows) {
            auto history = load_session_history_snapshot(database, statements.snapshot_statements, tab_row.tab_id, tab_row.current_used_step_index);
            tabs.append({
                .active_url = tab_row.active_url,
                .history = history.is_error() ? Optional<WebView::SessionHistorySnapshot> {} : Optional<WebView::SessionHistorySnapshot> { history.release_value() },
                .pinned = tab_row.pinned,
                .tab_id = tab_row.tab_id,
                .current_used_step_index = tab_row.current_used_step_index,
            });
        }
        // The rows stay until the tabs that reopen them take them over, so a crash in between loses nothing. But the unit
        // is reopened, so the next launch mustn't reopen it too.
        return database->try_execute_bound_statement(statements.clear_session_restore_at_launch, [&](auto& bind) -> ErrorOr<void> {
            return bind("id"sv, unit_id);
        });
    }));
    return tabs;
}

// A closed unit loads only with its tabs numbered from 0 on, so the tabs left in it close the gaps, and an empty unit goes.
ErrorOr<bool> SessionStore::PersistedStorage::compact_closed_unit(SessionWindowId unit_id)
{
    Optional<i64> active_tab_index;
    TRY(database->try_execute_bound_statement(
        statements.select_session_active_tab_index,
        [&](auto& bind) -> ErrorOr<void> {
            return bind("id"sv, unit_id);
        },
        [&](Database::ResultRow& row) -> ErrorOr<void> {
            active_tab_index = TRY(row.read_integer<i64>("active_tab_index"sv));
            return {};
        }));
    if (!active_tab_index.has_value())
        return true;

    Vector<SessionTabId> tabs;
    Optional<size_t> active_tab;
    TRY(database->try_execute_bound_statement(
        statements.select_session_tabs,
        [&](auto& bind) -> ErrorOr<void> {
            return bind("session_id"sv, unit_id);
        },
        [&](Database::ResultRow& row) -> ErrorOr<void> {
            if (TRY(row.read_integer<i64>("tab_ordinal"sv)) == *active_tab_index)
                active_tab = tabs.size();
            tabs.append(TRY(row.read_integer<i64>("id"sv)));
            return {};
        }));

    if (tabs.is_empty()) {
        TRY(database->try_execute_bound_statement(statements.delete_session, [&](auto& bind) -> ErrorOr<void> {
            return bind("id"sv, unit_id);
        }));
        return true;
    }

    for (size_t i = 0; i < tabs.size(); ++i) {
        TRY(database->try_execute_bound_statement(statements.update_tab_parent, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind("session_id"sv, unit_id));
            TRY(bind("tab_ordinal"sv, index_as_i64(i)));
            TRY(bind("id"sv, tabs[i]));
            return {};
        }));
    }
    auto new_active_tab_index = active_tab.has_value() ? index_as_i64(*active_tab) : clamp<i64>(*active_tab_index, 0, index_as_i64(tabs.size() - 1));
    TRY(database->try_execute_bound_statement(statements.update_session_active_tab_index, [&](auto& bind) -> ErrorOr<void> {
        TRY(bind("active_tab_index"sv, new_active_tab_index));
        TRY(bind("id"sv, unit_id));
        return {};
    }));
    return false;
}

ErrorOr<void> SessionStore::PersistedStorage::delete_closed_unit(SessionWindowId unit_id)
{
    return database->try_execute_bound_statement(statements.delete_session, [&](auto& bind) -> ErrorOr<void> {
        return bind("id"sv, unit_id);
    });
}

static UnixDateTime canonicalized_to_milliseconds(UnixDateTime time)
{
    // Match persisted millisecond precision when ordering closes.
    return UnixDateTime::from_milliseconds_since_epoch(time.milliseconds_since_epoch());
}

static bool is_storable(Optional<WebView::SessionHistorySnapshot> const& history)
{
    if (!history.has_value())
        return false;

    auto result = validate_session_history_snapshot_storable(*history);
    if (result.is_error() && WebView::history_debug_enabled())
        dbgln("[History] Session snapshot degrades to URL-only: {}", result.error());
    return !result.is_error();
}

// Compare every persisted field because scroll and state updates preserve entry identity.
static bool session_history_nested_history_descriptors_match(Vector<Web::HTML::SessionHistoryNestedHistoryDescriptor> const& a, Vector<Web::HTML::SessionHistoryNestedHistoryDescriptor> const& b);

static bool serialized_directives_match(Vector<Web::ContentSecurityPolicy::Directives::SerializedDirective> const& a, Vector<Web::ContentSecurityPolicy::Directives::SerializedDirective> const& b)
{
    if (a.size() != b.size())
        return false;

    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i].name != b[i].name || a[i].value != b[i].value)
            return false;
    }
    return true;
}

static bool serialized_policies_match(Vector<Web::ContentSecurityPolicy::SerializedPolicy> const& a, Vector<Web::ContentSecurityPolicy::SerializedPolicy> const& b)
{
    if (a.size() != b.size())
        return false;

    for (size_t i = 0; i < a.size(); ++i) {
        if (!serialized_directives_match(a[i].directives, b[i].directives)
            || a[i].disposition != b[i].disposition
            || a[i].source != b[i].source
            || a[i].self_origin != b[i].self_origin
            || a[i].pre_parsed_policy_string != b[i].pre_parsed_policy_string)
            return false;
    }
    return true;
}

static bool embedder_policies_match(Web::HTML::EmbedderPolicy const& a, Web::HTML::EmbedderPolicy const& b)
{
    return a.value == b.value
        && a.report_only_value == b.report_only_value
        && a.reporting_endpoint == b.reporting_endpoint
        && a.report_only_reporting_endpoint == b.report_only_reporting_endpoint;
}

static bool serialized_policy_containers_match(Web::HTML::SerializedPolicyContainer const& a, Web::HTML::SerializedPolicyContainer const& b)
{
    return serialized_policies_match(a.csp_list, b.csp_list)
        && embedder_policies_match(a.embedder_policy, b.embedder_policy)
        && a.referrer_policy == b.referrer_policy
        && a.force_load_at_top == b.force_load_at_top
        && a.insecure_requests_policy == b.insecure_requests_policy
        && a.upgrade_insecure_navigations_set.tuples() == b.upgrade_insecure_navigations_set.tuples();
}

static bool history_policy_containers_match(Variant<Web::HTML::SerializedPolicyContainer, Web::HTML::DocumentStateClient> const& a, Variant<Web::HTML::SerializedPolicyContainer, Web::HTML::DocumentStateClient> const& b)
{
    if (auto const* a_serialized_policy_container = a.get_pointer<Web::HTML::SerializedPolicyContainer>()) {
        auto const* b_serialized_policy_container = b.get_pointer<Web::HTML::SerializedPolicyContainer>();
        return b_serialized_policy_container && serialized_policy_containers_match(*a_serialized_policy_container, *b_serialized_policy_container);
    }

    return a.has<Web::HTML::DocumentStateClient>() && b.has<Web::HTML::DocumentStateClient>();
}

static bool session_history_document_state_descriptors_match(Web::HTML::SessionHistoryDocumentStateDescriptor const& a, Web::HTML::SessionHistoryDocumentStateDescriptor const& b)
{
    return a.id == b.id
        && history_policy_containers_match(a.history_policy_container, b.history_policy_container)
        && a.request_referrer == b.request_referrer
        && a.request_referrer_policy == b.request_referrer_policy
        && a.initiator_origin == b.initiator_origin
        && a.origin == b.origin
        && a.about_base_url == b.about_base_url
        && a.resource == b.resource
        && a.reload_pending == b.reload_pending
        && a.ever_populated == b.ever_populated
        && a.user_agent_initiated == b.user_agent_initiated
        && a.navigable_target_name == b.navigable_target_name
        && session_history_nested_history_descriptors_match(a.nested_histories, b.nested_histories);
}

static bool session_history_entry_descriptors_match(Web::HTML::SessionHistoryEntryDescriptor const& a, Web::HTML::SessionHistoryEntryDescriptor const& b)
{
    return a.step == b.step
        && a.url == b.url
        && session_history_document_state_descriptors_match(a.document_state, b.document_state)
        && a.classic_history_api_state == b.classic_history_api_state
        && a.navigation_api_state == b.navigation_api_state
        && a.navigation_api_key == b.navigation_api_key
        && a.navigation_api_id == b.navigation_api_id
        && a.scroll_restoration_mode == b.scroll_restoration_mode
        && a.scroll_position_data.viewport_scroll_position == b.scroll_position_data.viewport_scroll_position;
}

static bool session_history_entry_descriptors_match(Vector<Web::HTML::SessionHistoryEntryDescriptor> const& a, Vector<Web::HTML::SessionHistoryEntryDescriptor> const& b)
{
    if (a.size() != b.size())
        return false;

    for (size_t i = 0; i < a.size(); ++i) {
        if (!session_history_entry_descriptors_match(a[i], b[i]))
            return false;
    }
    return true;
}

static bool session_history_nested_history_descriptors_match(Vector<Web::HTML::SessionHistoryNestedHistoryDescriptor> const& a, Vector<Web::HTML::SessionHistoryNestedHistoryDescriptor> const& b)
{
    if (a.size() != b.size())
        return false;

    for (size_t i = 0; i < a.size(); ++i) {
        if (a[i].id != b[i].id || !session_history_entry_descriptors_match(a[i].entries, b[i].entries))
            return false;
    }
    return true;
}

static bool snapshots_match(Optional<WebView::SessionHistorySnapshot> const& a, Optional<WebView::SessionHistorySnapshot> const& b)
{
    if (a.has_value() != b.has_value())
        return false;
    if (!a.has_value())
        return true;
    if (a->current_used_step_index != b->current_used_step_index || a->used_steps != b->used_steps)
        return false;
    auto const& a_held = a->document_states_holding_local_file_content;
    auto const& b_held = b->document_states_holding_local_file_content;
    if (a_held.size() != b_held.size() || !all_of(a_held, [&](auto id) { return b_held.contains_slow(id); }))
        return false;
    return session_history_entry_descriptors_match(a->entries, b->entries);
}

bool SessionStore::is_tab_worth_keeping(URL::URL const& url)
{
    if (url.scheme().is_empty())
        return false;
    return url != URL::about_blank() && url != URL::about_newtab();
}

u32 SessionStore::max_closed_units(UnitKind kind)
{
    return kind == UnitKind::ClosedTab ? MAX_CLOSED_TABS : MAX_CLOSED_WINDOWS;
}

ErrorOr<void> SessionStore::run_startup_recovery(UnixDateTime recovered_at, SessionLaunchPolicy policy)
{
    auto allocators = TRY(m_persisted_storage->create_id_allocators());
    m_session_id_allocator = allocators.session_ids;
    m_tab_id_allocator = allocators.tab_ids;
    m_close_sequence_allocator = allocators.close_sequences;
    m_activation_sequence_allocator = allocators.activation_sequences;

    auto recovery = TRY(m_persisted_storage->recover_open_windows({
                                                                      .recovered_at = canonicalized_to_milliseconds(recovered_at),
                                                                      .closed_tab_limit = max_closed_units(UnitKind::ClosedTab),
                                                                      .closed_window_limit = max_closed_units(UnitKind::ClosedWindow),
                                                                      .policy = policy,
                                                                  },
        m_session_id_allocator, m_close_sequence_allocator));
    m_consecutive_unclean_exits = recovery.consecutive_unclean_exits;
    m_follows_restart = recovery.follows_restart;

    for (auto& window : recovery.windows)
        m_launch_plan.append(adopt_recovered_window(move(window)));
    m_transient_storage.set_closed_units(TRY(m_persisted_storage->load_closed_units()));
    return {};
}

RestoredSessionWindow SessionStore::adopt_recovered_window(RecoveredWindow window)
{
    m_transient_storage.open_window(window.id);
    RestoredSessionWindow restored { .window_id = window.id, .tabs = {}, .active_tab_index = window.active_tab_index, .geometry = window.geometry };
    for (auto& tab : window.tabs) {
        restored.tabs.append({ .tab_id = tab.id, .url = tab.url, .pinned = tab.pinned });
        (void)m_transient_storage.open_tab(window.id, tab.id,
            OpenTab { .window_id = window.id, .url = move(tab.url), .current_used_step_index = tab.current_used_step_index, .history = {}, .dirty = false, .pinned = tab.pinned });
    }
    if (auto active_tab_index = index_as_size(window.active_tab_index); active_tab_index.has_value() && *active_tab_index < restored.tabs.size())
        m_transient_storage.set_active_tab(restored.tabs[*active_tab_index].tab_id);
    m_transient_storage.set_activation_sequence(window.id, window.activation_sequence);
    if (window.geometry.has_value())
        m_transient_storage.set_geometry(window.id, *window.geometry);
    // Recovery already wrote these windows' rows as they stand.
    m_transient_storage.mark_window_metadata_clean(window.id);
    return restored;
}

ErrorOr<Vector<SessionStore::RecoveredTab>> SessionStore::PersistedStorage::reopen_window_tabs(SessionWindowId id)
{
    Vector<RecoveredTab> tabs;
    TRY(database->transaction([&]() -> ErrorOr<void> {
        tabs = TRY(read_recovered_tabs(id));
        if (tabs.is_empty())
            return Error::from_string_literal("Closed window contains no readable tabs");
        TRY(reopen_session(id));
        // Pinned-only launch may have already moved pinned roots to another window.
        // Keep the remaining tree and verify it against native identities during restore.
        auto encoded = TRY(tab_model_stack_snapshot(id));
        if (!encoded.has_value())
            return {};
        auto decoded = WebView::TabModelStackSnapshot::decode(encoded->bytes_as_string_view());
        if (decoded.is_error() || decoded.value().window_id != id)
            return {};
        auto& snapshot = decoded.value();
        if (snapshot.tabs.size() <= tabs.size())
            return {};
        HashTable<SessionTabId> present;
        for (auto const& tab : tabs)
            present.set(tab.id);
        snapshot.tabs.remove_all_matching([&](auto const& tab) { return !tab.parent_stack.has_value() && !present.contains(tab.identity.tab_id); });
        snapshot.root_children.remove_all_matching([&](auto item) { return item.kind == WebView::ModelItemId::Kind::Tab && !present.contains(item.value); });
        if (snapshot.tiling.has_value() && any_of(snapshot.tiling->nodes, [&](auto const& node) { return node.tab.has_value() && !present.contains(*node.tab); }))
            snapshot.tiling.clear();
        auto updated = snapshot.encode();
        if (!updated.is_error())
            TRY(write_tab_model_stack_snapshot(id, updated.value()));
        return {};
    }));
    return tabs;
}

ErrorOr<Optional<RestoredSessionWindow>> SessionStore::reopen_closed_window(SessionWindowId id)
{
    if (m_reserved_closed_units.contains(id))
        return Optional<RestoredSessionWindow> {};
    auto unit = m_transient_storage.closed_units().first_matching([&](auto const& entry) { return entry.session_id == id; });
    if (!unit.has_value() || unit->kind != UnitKind::ClosedWindow || unit->tabs.is_empty())
        return Optional<RestoredSessionWindow> {};

    // Demotion kept the window and tab identities with the saved stack snapshot.
    // Reopen those same rows so the normal session restore can validate that snapshot.
    RestoredSessionWindow restored;
    if (m_persisted_storage.has_value()) {
        auto tabs = TRY(m_persisted_storage->reopen_window_tabs(id));
        auto active = tabs.find_first_index_if([&](auto const& tab) { return tab.ordinal == unit->active_tab_index; });
        restored = adopt_recovered_window({ .id = id, .tabs = move(tabs), .active_tab_index = index_as_i64(active.value_or(0)), .geometry = unit->geometry });
    } else {
        auto active_index = clamp(unit->active_tab_index, 0, index_as_i64(unit->tabs.size() - 1));
        restored = { .window_id = id, .tabs = {}, .active_tab_index = active_index, .geometry = unit->geometry };
        m_transient_storage.open_window(id);
        for (auto const& tab : unit->tabs) {
            restored.tabs.append({ .tab_id = tab.tab_id, .url = tab.active_url, .pinned = tab.pinned });
            (void)m_transient_storage.open_tab(id, tab.tab_id,
                OpenTab { .window_id = id, .url = tab.active_url, .current_used_step_index = tab.current_used_step_index, .history = tab.history, .dirty = false, .pinned = tab.pinned });
        }
        m_transient_storage.set_active_tab(restored.tabs[active_index].tab_id);
        if (unit->geometry.has_value())
            m_transient_storage.set_geometry(id, *unit->geometry);
    }
    (void)m_transient_storage.take_closed_unit(id);
    if (on_closed_units_changed)
        on_closed_units_changed();
    return Optional<RestoredSessionWindow> { move(restored) };
}

SessionStore::WindowMetadataWrite SessionStore::window_metadata_write(SessionWindowId window_id, OpenWindow const& window) const
{
    WindowMetadataWrite write { .id = window_id, .tabs_in_order = window.tabs, .pinned_tabs = {}, .active_tab_index = 0, .activation_sequence = window.activation_sequence, .geometry = window.geometry };
    for (auto tab_id : window.tabs) {
        if (auto const* tab = m_transient_storage.find_tab(tab_id); tab && tab->pinned)
            write.pinned_tabs.set(tab_id);
    }
    // Pending closes' rows still live in this window's unit; they keep trailing ordinals until
    // their retry demotes or discards them.
    for (auto const& pending : m_pending_tab_closes) {
        if (pending.tab.window_id != window_id)
            continue;
        write.tabs_in_order.append(pending.tab_id);
        if (pending.tab.pinned)
            write.pinned_tabs.set(pending.tab_id);
    }
    write.active_tab_index = index_as_i64(window.tabs.find_first_index(window.active_tab).value_or(0));
    return write;
}

Optional<SessionStore::WindowMetadataWrite> SessionStore::remaining_window_write(SessionWindowId window_id, SessionTabId closing_tab) const
{
    if (auto const* window = m_transient_storage.find_window(window_id)) {
        auto write = window_metadata_write(window_id, *window);
        write.tabs_in_order.remove_all_matching([&](auto id) { return id == closing_tab; });
        write.active_tab_index = index_as_i64(write.tabs_in_order.find_first_index(window->active_tab).value_or(0));
        return write;
    }

    for (auto const& pending : m_pending_window_closes) {
        if (pending.window_id != window_id)
            continue;
        WindowMetadataWrite write { .id = window_id, .tabs_in_order = {}, .pinned_tabs = {}, .active_tab_index = 0, .activation_sequence = pending.activation_sequence, .geometry = {} };
        for (auto const& member : pending.members) {
            if (member.tab_id == closing_tab)
                continue;
            write.tabs_in_order.append(member.tab_id);
            if (member.tab.pinned)
                write.pinned_tabs.set(member.tab_id);
        }
        for (auto const& tab_pending : m_pending_tab_closes) {
            if (tab_pending.tab.window_id != window_id || tab_pending.tab_id == closing_tab || write.tabs_in_order.contains_slow(tab_pending.tab_id))
                continue;
            write.tabs_in_order.append(tab_pending.tab_id);
            if (tab_pending.tab.pinned)
                write.pinned_tabs.set(tab_pending.tab_id);
        }
        auto last_index = write.tabs_in_order.is_empty() ? 0 : index_as_i64(write.tabs_in_order.size() - 1);
        write.active_tab_index = min(pending.active_tab_index, last_index);
        return write;
    }

    return {};
}

SessionStore::TabWrite SessionStore::tab_write_for(SessionTabId tab_id, OpenTab const& tab, i64 tab_ordinal) const
{
    TabWrite write {
        .id = tab_id,
        .window_id = tab.window_id,
        .tab_ordinal = tab_ordinal,
        .url = tab.url,
        .current_used_step_index = index_as_i64(tab.current_used_step_index),
        .snapshot_disposition = SnapshotDisposition::Preserve,
        .snapshot = nullptr,
        .pinned = tab.pinned,
    };
    if (tab.dirty) {
        if (is_storable(tab.history)) {
            write.snapshot_disposition = SnapshotDisposition::Replace;
            write.snapshot = &*tab.history;
            write.current_used_step_index = index_as_i64(tab.history->current_used_step_index);
        } else {
            write.snapshot_disposition = SnapshotDisposition::Clear;
            write.current_used_step_index = 0;
        }
    }
    return write;
}

bool SessionStore::window_has_pending_tab_closes(SessionWindowId window_id) const
{
    for (auto const& pending : m_pending_tab_closes) {
        if (pending.tab.window_id == window_id)
            return true;
    }
    return false;
}

ErrorOr<void> SessionStore::drain_window_metadata()
{
    if (!m_persisted_storage.has_value())
        return {};

    Vector<WindowMetadataWrite> writes;
    for (auto const& retired : m_retired_window_metadata)
        writes.append(retired);
    Vector<SessionWindowId> window_ids;
    m_transient_storage.for_each_window([&](auto window_id, auto const& window) {
        if (!window.metadata_dirty)
            return;
        writes.append(window_metadata_write(window_id, window));
        window_ids.append(window_id);
    });
    if (writes.is_empty())
        return {};

    TRY(m_persisted_storage->write_windows_metadata(writes));
    m_retired_window_metadata.clear();
    for (auto window_id : window_ids)
        m_transient_storage.mark_window_metadata_clean(window_id);
    return {};
}

ErrorOr<SessionWindowId> SessionStore::window_opened()
{
    auto window_id = TRY(m_session_id_allocator.allocate());
    if (m_persisted_storage.has_value()) {
        TRY(m_persisted_storage->insert_open_window(window_id));
        // A window that opens after the last one closed means the closed one no longer counts as left open. The window
        // is already tracked by now, so a failed clear is logged rather than failing the open.
        if (auto result = m_persisted_storage->clear_restore_at_launch(); result.is_error() && WebView::history_debug_enabled())
            dbgln("[History] Failed to clear the restore-at-launch flag: {}", result.error());
    }
    for (auto& pending : m_pending_window_closes)
        pending.restore_at_launch = false;
    m_transient_storage.open_window(window_id);
    return window_id;
}

void SessionStore::window_detached(SessionWindowId window_id)
{
    auto const* window = m_transient_storage.find_window(window_id);
    if (!window || !window->tabs.is_empty())
        return;

    if (!m_persisted_storage.has_value()) {
        m_transient_storage.remove_window(window_id);
        return;
    }

    ErrorOr<void> result;
    bool queue_detach = window_has_pending_tab_closes(window_id);
    if (!queue_detach) {
        result = drain_window_metadata();
        if (!result.is_error())
            result = m_persisted_storage->delete_session_rows(window_id);
        queue_detach = result.is_error();
    }
    if (queue_detach) {
        if (window->metadata_dirty)
            m_retired_window_metadata.append(window_metadata_write(window_id, *window));
        m_pending_window_closes.append({
            .window_id = window_id,
            .members = {},
            .closed_at = {},
            .discard = true,
            .geometry = {},
        });
    }

    m_transient_storage.remove_window(window_id);
}

ErrorOr<SessionWindowId> SessionStore::default_window()
{
    if (!m_transient_storage.default_window.has_value())
        m_transient_storage.default_window = TRY(window_opened());
    return *m_transient_storage.default_window;
}

void SessionStore::window_geometry_changed(SessionWindowId window_id, SessionWindowGeometry geometry)
{
    m_transient_storage.set_geometry(window_id, geometry);
}

void SessionStore::window_activated(SessionWindowId window_id)
{
    if (!m_transient_storage.find_window(window_id))
        return;
    auto activation_sequence = m_activation_sequence_allocator.allocate();
    if (activation_sequence.is_error())
        return;
    m_transient_storage.set_activation_sequence(window_id, activation_sequence.value());
}

ErrorOr<SessionTabId> SessionStore::tab_opened(TabOpened opened, Optional<ReopenedTab> reopened)
{
    // A crash before the tab's first flush must not leave an unparseable URL that
    // startup recovery would treat as row corruption.
    if (opened.initial_url.scheme().is_empty())
        opened.initial_url = URL::about_blank();

    Optional<size_t> insertion_index;
    if (opened.insertion_index.has_value()) {
        insertion_index = index_as_size(*opened.insertion_index);
        if (!insertion_index.has_value())
            return Error::from_string_literal("Tab insertion index is outside the addressable range");
    }

    if (!m_persisted_storage.has_value())
        reopened.clear();

    auto tab_id = reopened.has_value() ? reopened->tab_id : TRY(m_tab_id_allocator.allocate());
    auto current_used_step_index = reopened.has_value() ? reopened->current_used_step_index : 0;
    auto resolved_window_id = opened.window_id.has_value() ? *opened.window_id : TRY(default_window());
    auto const* window = m_transient_storage.find_window(resolved_window_id);
    if (!window)
        return tab_id;

    auto insert_at = min(insertion_index.value_or(window->tabs.size()), window->tabs.size());
    auto incarnation = create_logical_tab_incarnation();
    if (reopened.has_value()) {
        auto previous = TRY(m_persisted_storage->tab_incarnation(tab_id));
        if (!previous.has_value())
            return Error::from_string_literal("Missing identity for reopened tab");
        incarnation = previous.release_value();
    }
    if (m_persisted_storage.has_value()) {
        TRY(drain_window_metadata());

        auto metadata = window_metadata_write(resolved_window_id, *window);
        metadata.tabs_in_order.insert(insert_at, tab_id);
        auto active_tab = opened.is_active == IsActive::Yes ? tab_id : window->active_tab;
        metadata.active_tab_index = index_as_i64(metadata.tabs_in_order.find_first_index(active_tab).value_or(0));

        auto unit_is_gone = TRY(m_persisted_storage->open_tab({
            .tab = {
                .id = tab_id,
                .window_id = resolved_window_id,
                .tab_ordinal = index_as_i64(insert_at),
                .url = opened.initial_url,
                .current_used_step_index = index_as_i64(current_used_step_index),
                .snapshot_disposition = SnapshotDisposition::Preserve,
                .snapshot = nullptr,
            },
            .incarnation = incarnation,
            .window = move(metadata),
            .reopened_from_unit = reopened.has_value() ? Optional<SessionWindowId> { reopened->unit_id } : Optional<SessionWindowId> {},
        }));
        if (unit_is_gone && reopened.has_value())
            m_units_being_reopened.remove(reopened->unit_id);
    }

    m_transient_tab_incarnations.set(tab_id, move(incarnation));
    (void)m_transient_storage.open_tab(resolved_window_id, tab_id,
        OpenTab { .window_id = resolved_window_id, .url = move(opened.initial_url), .current_used_step_index = current_used_step_index, .history = {}, .dirty = false }, insert_at);
    if (opened.is_active == IsActive::Yes)
        m_transient_storage.set_active_tab(tab_id);
    if (m_persisted_storage.has_value())
        m_transient_storage.mark_window_metadata_clean(resolved_window_id);
    return tab_id;
}

ErrorOr<Optional<WebView::LogicalTabIdentity>> SessionStore::logical_tab_identity(SessionTabId tab_id) const
{
    Optional<String> incarnation;
    if (m_persisted_storage.has_value()) {
        incarnation = TRY(m_persisted_storage->tab_incarnation(tab_id));
    } else {
        if (!m_transient_storage.find_tab(tab_id))
            return Optional<WebView::LogicalTabIdentity> {};
        auto it = m_transient_tab_incarnations.find(tab_id);
        if (it == m_transient_tab_incarnations.end())
            return Optional<WebView::LogicalTabIdentity> {};
        incarnation = it->value;
    }
    if (!incarnation.has_value())
        return Optional<WebView::LogicalTabIdentity> {};
    WebView::LogicalTabIdentity identity { tab_id, incarnation.release_value() };
    if (!identity.is_valid())
        return Error::from_string_literal("Stored logical tab identity is invalid");
    return Optional<WebView::LogicalTabIdentity> { move(identity) };
}

ErrorOr<Optional<String>> SessionStore::load_tab_model_stack_snapshot(SessionWindowId window_id) const
{
    if (!m_transient_storage.find_window(window_id))
        return Optional<String> {};
    if (m_persisted_storage.has_value())
        return m_persisted_storage->tab_model_stack_snapshot(window_id);
    auto it = m_transient_tab_model_stack_snapshots.find(window_id);
    if (it == m_transient_tab_model_stack_snapshots.end())
        return Optional<String> {};
    return Optional<String> { it->value };
}

ErrorOr<void> SessionStore::save_tab_model_stack_snapshot(SessionWindowId window_id, String snapshot)
{
    // Persist pending native tab order before comparing snapshot order against the native rows.
    TRY(drain_window_metadata());
    auto const* window = m_transient_storage.find_window(window_id);
    if (!window)
        return Error::from_string_literal("Cannot save stack metadata for an unknown session window");
    auto decoded = TRY(WebView::TabModelStackSnapshot::decode(snapshot.bytes_as_string_view()));
    if (decoded.window_id != window_id)
        return Error::from_string_literal("Stack metadata belongs to a different session window");
    if (TRY(decoded.encode()) != snapshot)
        return Error::from_string_literal("Stack metadata is not in canonical form");
    if (decoded.tabs.size() != window->tabs.size())
        return Error::from_string_literal("Stack metadata does not match the native session tab membership");
    Vector<WebView::LogicalTabIdentity> identities;
    if (m_persisted_storage.has_value()) {
        identities = TRY(m_persisted_storage->tab_identities_for_window(window_id));
    } else {
        identities.ensure_capacity(window->tabs.size());
        for (auto tab_id : window->tabs) {
            auto it = m_transient_tab_incarnations.find(tab_id);
            if (it == m_transient_tab_incarnations.end())
                return Error::from_string_literal("A session tab is missing its logical incarnation");
            identities.append({ tab_id, it->value });
        }
    }
    if (identities.size() != window->tabs.size())
        return Error::from_string_literal("Stack metadata has incomplete native tab identities");
    HashMap<SessionTabId, WebView::LogicalTabIdentity> expected_identities;
    for (size_t index = 0; index < window->tabs.size(); ++index) {
        if (identities[index].tab_id != window->tabs[index] || !identities[index].is_valid())
            return Error::from_string_literal("Native tab identities do not match the session order");
        expected_identities.set(identities[index].tab_id, identities[index]);
    }
    for (auto const& tab : decoded.tabs) {
        auto expected = expected_identities.find(tab.identity.tab_id);
        if (expected == expected_identities.end() || expected->value != tab.identity)
            return Error::from_string_literal("Stack metadata has a stale native tab identity");
    }
    auto ordered_tab_ids = TRY(decoded.ordered_tab_ids());
    if (ordered_tab_ids.size() != window->tabs.size())
        return Error::from_string_literal("Stack metadata does not cover native tabs");
    for (size_t index = 0; index < window->tabs.size(); ++index) {
        if (ordered_tab_ids[index] != window->tabs[index])
            return Error::from_string_literal("Stack metadata changes native tab order");
    }
    if (m_persisted_storage.has_value())
        TRY(m_persisted_storage->write_tab_model_stack_snapshot(window_id, snapshot));
    m_transient_tab_model_stack_snapshots.set(window_id, move(snapshot));
    return {};
}

ErrorOr<void> SessionStore::transfer_tabs_with_stack_snapshots(StackTransfer transfer)
{
    if (m_quitting || transfer.source_window_id <= 0 || transfer.target_window_id <= 0 || transfer.source_window_id == transfer.target_window_id)
        return Error::from_string_literal("Stack transfer requires two open windows in one session");
    if (window_has_pending_tab_closes(transfer.source_window_id) || window_has_pending_tab_closes(transfer.target_window_id))
        return Error::from_string_literal("A pending tab close must finish before moving a stack");

    TRY(drain_window_metadata());
    auto const* source_window = m_transient_storage.find_window(transfer.source_window_id);
    auto const* target_window = m_transient_storage.find_window(transfer.target_window_id);
    if (!source_window || !target_window)
        return Error::from_string_literal("Stack transfer window is no longer open");
    if (source_window->tabs != transfer.source_tabs_before || target_window->tabs != transfer.target_tabs_before)
        return Error::from_string_literal("Native tab membership or order changed before stack transfer");
    if (transfer.moved_tab_ids.is_empty())
        return Error::from_string_literal("Stack transfer has no tabs");

    HashTable<SessionTabId> target_before_ids;
    for (auto tab_id : transfer.target_tabs_before) {
        if (target_before_ids.set(tab_id) != AK::HashSetResult::InsertedNewEntry)
            return Error::from_string_literal("Destination native tab order contains duplicates");
    }

    HashTable<SessionTabId> moved_ids;
    for (auto tab_id : transfer.moved_tab_ids) {
        if (moved_ids.contains(tab_id) || target_before_ids.contains(tab_id) || !transfer.source_tabs_before.contains_slow(tab_id))
            return Error::from_string_literal("Stack transfer has duplicate or non-source tabs");
        auto const* tab = m_transient_storage.find_tab(tab_id);
        if (!tab || tab->window_id != transfer.source_window_id || tab->pinned)
            return Error::from_string_literal("Pinned or stale tabs cannot be moved with a stack");
        moved_ids.set(tab_id);
    }

    Vector<SessionTabId> expected_source_after;
    expected_source_after.ensure_capacity(transfer.source_tabs_before.size());
    for (auto tab_id : transfer.source_tabs_before) {
        if (!moved_ids.contains(tab_id))
            expected_source_after.append(tab_id);
    }
    if (expected_source_after != transfer.source_tabs_after
        || transfer.target_tabs_after.size() != transfer.target_tabs_before.size() + transfer.moved_tab_ids.size())
        return Error::from_string_literal("Stack transfer changes native tab order or membership unexpectedly");

    // The target may insert a stack at any root position, but it cannot reorder
    // existing tabs or the moved subtree. Removing the moved IDs from the target
    // result must recover its exact old order.
    size_t next_existing_tab = 0;
    size_t next_moved_tab = 0;
    for (auto tab_id : transfer.target_tabs_after) {
        if (next_existing_tab < transfer.target_tabs_before.size() && tab_id == transfer.target_tabs_before[next_existing_tab]) {
            ++next_existing_tab;
            continue;
        }
        if (next_moved_tab < transfer.moved_tab_ids.size() && tab_id == transfer.moved_tab_ids[next_moved_tab]) {
            ++next_moved_tab;
            continue;
        }
        return Error::from_string_literal("Stack transfer reorders or duplicates destination tabs");
    }
    if (next_existing_tab != transfer.target_tabs_before.size() || next_moved_tab != transfer.moved_tab_ids.size())
        return Error::from_string_literal("Stack transfer omits destination or moved tabs");

    size_t pinned_prefix_size = 0;
    while (pinned_prefix_size < transfer.target_tabs_before.size()) {
        auto const* tab = m_transient_storage.find_tab(transfer.target_tabs_before[pinned_prefix_size]);
        if (!tab || !tab->pinned)
            break;
        ++pinned_prefix_size;
    }
    if (pinned_prefix_size > transfer.target_tabs_after.size())
        return Error::from_string_literal("Stack transfer changes the destination pinned prefix");
    for (size_t index = 0; index < pinned_prefix_size; ++index) {
        if (transfer.target_tabs_after[index] != transfer.target_tabs_before[index])
            return Error::from_string_literal("Stack transfer moves an unpinned tab ahead of pinned tabs");
    }
    if (transfer.source_active_tab_after.has_value() && !transfer.source_tabs_after.contains_slow(*transfer.source_active_tab_after))
        return Error::from_string_literal("Source active tab is outside the transferred window");
    if (transfer.target_active_tab_after.has_value() && !transfer.target_tabs_after.contains_slow(*transfer.target_active_tab_after))
        return Error::from_string_literal("Destination active tab is outside the transferred window");

    auto current_source_snapshot = TRY(load_tab_model_stack_snapshot(transfer.source_window_id));
    auto current_target_snapshot = TRY(load_tab_model_stack_snapshot(transfer.target_window_id));
    if (current_source_snapshot != transfer.expected_source_stack_snapshot || current_target_snapshot != transfer.expected_target_stack_snapshot)
        return Error::from_string_literal("Saved stack metadata changed before stack transfer");

    auto source_snapshot = TRY(WebView::TabModelStackSnapshot::decode(transfer.source_stack_snapshot.bytes_as_string_view()));
    auto target_snapshot = TRY(WebView::TabModelStackSnapshot::decode(transfer.target_stack_snapshot.bytes_as_string_view()));
    if (TRY(source_snapshot.encode()) != transfer.source_stack_snapshot || TRY(target_snapshot.encode()) != transfer.target_stack_snapshot)
        return Error::from_string_literal("Stack transfer snapshots are not canonical");
    if (source_snapshot.window_id != transfer.source_window_id || target_snapshot.window_id != transfer.target_window_id)
        return Error::from_string_literal("Stack transfer snapshot belongs to another window");
    auto source_snapshot_order = TRY(source_snapshot.ordered_tab_ids());
    auto target_snapshot_order = TRY(target_snapshot.ordered_tab_ids());
    if (source_snapshot_order != transfer.source_tabs_after || target_snapshot_order != transfer.target_tabs_after)
        return Error::from_string_literal("Stack transfer snapshots do not match native tab order");
    if (source_snapshot.tabs.size() != transfer.source_tabs_after.size() || target_snapshot.tabs.size() != transfer.target_tabs_after.size())
        return Error::from_string_literal("Stack transfer snapshots do not cover native tab membership");

    if (!transfer.expected_source_stack_snapshot.has_value())
        return Error::from_string_literal("The source stack metadata is unavailable for an atomic transfer");
    auto previous_source_snapshot = TRY(WebView::TabModelStackSnapshot::decode(transfer.expected_source_stack_snapshot->bytes_as_string_view()));
    if (previous_source_snapshot.window_id != transfer.source_window_id
        || TRY(previous_source_snapshot.ordered_tab_ids()) != transfer.source_tabs_before
        || TRY(previous_source_snapshot.encode()) != transfer.expected_source_stack_snapshot.value())
        return Error::from_string_literal("Saved source stack metadata no longer matches native membership");
    Optional<WebView::TabModelStackSnapshot> previous_target_snapshot;
    if (transfer.expected_target_stack_snapshot.has_value()) {
        previous_target_snapshot = TRY(WebView::TabModelStackSnapshot::decode(transfer.expected_target_stack_snapshot->bytes_as_string_view()));
        if (TRY(previous_target_snapshot->ordered_tab_ids()) != transfer.target_tabs_before
            || TRY(previous_target_snapshot->encode()) != transfer.expected_target_stack_snapshot.value())
            return Error::from_string_literal("Saved destination stack metadata no longer matches native membership");
    }

    HashMap<SessionTabId, WebView::LogicalTabIdentity> identities;
    auto collect_identities = [&](SessionWindowId window_id, ReadonlySpan<SessionTabId> tab_ids) -> ErrorOr<void> {
        if (m_persisted_storage.has_value()) {
            auto window_identities = TRY(m_persisted_storage->tab_identities_for_window(window_id));
            if (window_identities.size() != tab_ids.size())
                return Error::from_string_literal("Native session identities changed before stack transfer");
            for (size_t index = 0; index < window_identities.size(); ++index) {
                auto const& identity = window_identities[index];
                if (identity.tab_id != tab_ids[index])
                    return Error::from_string_literal("Native session identity order changed before stack transfer");
                identities.set(identity.tab_id, identity);
            }
        } else {
            for (auto tab_id : tab_ids) {
                auto it = m_transient_tab_incarnations.find(tab_id);
                if (it == m_transient_tab_incarnations.end())
                    return Error::from_string_literal("A native tab is missing its logical incarnation");
                identities.set(tab_id, { tab_id, it->value });
            }
        }
        return {};
    };
    // Read the two existing membership sets once, then validate both after-snapshots against
    // the same incarnation map. Incarnations travel with native rows and never change on moves.
    TRY(collect_identities(transfer.source_window_id, transfer.source_tabs_before));
    TRY(collect_identities(transfer.target_window_id, transfer.target_tabs_before));

    auto validate_identities = [&](WebView::TabModelStackSnapshot const& snapshot, ReadonlySpan<SessionTabId> tab_ids) -> ErrorOr<void> {
        HashTable<SessionTabId> seen;
        for (auto const& tab : snapshot.tabs) {
            auto expected = identities.find(tab.identity.tab_id);
            if (expected == identities.end() || expected->value != tab.identity || !tab.identity.is_valid() || seen.contains(tab.identity.tab_id))
                return Error::from_string_literal("Stack transfer snapshot has a stale native tab identity");
            seen.set(tab.identity.tab_id);
        }
        if (seen.size() != tab_ids.size())
            return Error::from_string_literal("Stack transfer snapshot identity membership is incomplete");
        for (auto tab_id : tab_ids) {
            if (!seen.contains(tab_id))
                return Error::from_string_literal("Stack transfer snapshot omits a native tab identity");
        }
        return {};
    };
    TRY(validate_identities(source_snapshot, transfer.source_tabs_after));
    TRY(validate_identities(target_snapshot, transfer.target_tabs_after));

    HashTable<WebView::StackId> stack_ids;
    HashTable<WebView::StackId> previous_stack_ids;
    for (auto const& stack : previous_source_snapshot.stacks)
        previous_stack_ids.set(stack.id);
    if (previous_target_snapshot.has_value()) {
        if (previous_target_snapshot->window_id != transfer.target_window_id)
            return Error::from_string_literal("Saved destination stack metadata belongs to another window");
        for (auto const& stack : previous_target_snapshot->stacks) {
            if (previous_stack_ids.contains(stack.id))
                return Error::from_string_literal("Existing windows have duplicate stack identities");
            previous_stack_ids.set(stack.id);
        }
    }
    for (auto const& stack : source_snapshot.stacks)
        stack_ids.set(stack.id);
    for (auto const& stack : target_snapshot.stacks) {
        if (stack_ids.contains(stack.id))
            return Error::from_string_literal("Stack transfer snapshots contain duplicate stack identities");
        stack_ids.set(stack.id);
    }
    if (stack_ids.size() != previous_stack_ids.size())
        return Error::from_string_literal("Stack transfer changes the stack identity set");
    for (auto const& stack_id : previous_stack_ids) {
        if (!stack_ids.contains(stack_id))
            return Error::from_string_literal("Stack transfer loses a stack identity");
    }

    auto make_window_write = [&](SessionWindowId window_id, ReadonlySpan<SessionTabId> tab_ids, Optional<SessionTabId> active) -> ErrorOr<WindowMetadataWrite> {
        auto const* window = m_transient_storage.find_window(window_id);
        if (!window)
            return Error::from_string_literal("Stack transfer window is no longer open");
        WindowMetadataWrite write {
            .id = window_id,
            .tabs_in_order = Vector<SessionTabId> {},
            .pinned_tabs = {},
            .active_tab_index = 0,
            .activation_sequence = window->activation_sequence,
            .geometry = window->geometry,
        };
        write.tabs_in_order.ensure_capacity(tab_ids.size());
        for (auto tab_id : tab_ids)
            write.tabs_in_order.append(tab_id);
        for (auto tab_id : tab_ids) {
            auto const* tab = m_transient_storage.find_tab(tab_id);
            if (!tab || (tab->window_id != transfer.source_window_id && tab->window_id != transfer.target_window_id))
                return Error::from_string_literal("Stack transfer native tab changed ownership");
            if (tab->pinned)
                write.pinned_tabs.set(tab_id);
        }
        write.active_tab_index = index_as_i64(active.has_value() ? write.tabs_in_order.find_first_index(*active).value_or(0) : 0);
        return write;
    };
    auto source_write = TRY(make_window_write(transfer.source_window_id, transfer.source_tabs_after, transfer.source_active_tab_after));
    auto target_write = TRY(make_window_write(transfer.target_window_id, transfer.target_tabs_after, transfer.target_active_tab_after));

    if (m_persisted_storage.has_value()) {
        TRY(m_persisted_storage->transfer_stack_windows(source_write, transfer.source_tabs_before, transfer.expected_source_stack_snapshot, transfer.source_stack_snapshot,
            target_write, transfer.target_tabs_before, transfer.expected_target_stack_snapshot, transfer.target_stack_snapshot));
    }

    for (auto tab_id : transfer.moved_tab_ids) {
        auto target_index = transfer.target_tabs_after.find_first_index(tab_id);
        VERIFY(target_index.has_value());
        VERIFY(m_transient_storage.move_tab(tab_id, transfer.target_window_id, *target_index).has_value());
    }
    m_transient_storage.set_tab_order(transfer.source_window_id, transfer.source_tabs_after);
    m_transient_storage.set_tab_order(transfer.target_window_id, transfer.target_tabs_after);
    m_transient_storage.set_active_tab_for_window(transfer.source_window_id, transfer.source_active_tab_after);
    m_transient_storage.set_active_tab_for_window(transfer.target_window_id, transfer.target_active_tab_after);
    m_transient_storage.mark_window_metadata_clean(transfer.source_window_id);
    m_transient_storage.mark_window_metadata_clean(transfer.target_window_id);
    m_transient_tab_model_stack_snapshots.set(transfer.source_window_id, move(transfer.source_stack_snapshot));
    m_transient_tab_model_stack_snapshots.set(transfer.target_window_id, move(transfer.target_stack_snapshot));
    return {};
}

ErrorOr<Vector<SessionTabId>> SessionStore::append_tabs_with_typed_stack_snapshot(SessionWindowId window_id, Vector<URL::URL> urls, TabModelStackSnapshotBuilder builder)
{
    if (m_quitting || window_id <= 0 || !builder)
        return Error::from_string_literal("Bookmark stack import is unavailable for this session");
    if (window_has_pending_tab_closes(window_id))
        return Error::from_string_literal("A pending tab close must finish before importing a bookmark stack");
    TRY(drain_window_metadata());

    auto const* window = m_transient_storage.find_window(window_id);
    if (!window)
        return Error::from_string_literal("Bookmark stack import targets an unknown session window");
    auto existing_tab_ids = window->tabs;
    auto existing_window_metadata = window_metadata_write(window_id, *window);

    Vector<WebView::LogicalTabIdentity> existing_tab_identities;
    if (m_persisted_storage.has_value()) {
        existing_tab_identities = TRY(m_persisted_storage->tab_identities_for_window(window_id));
    } else {
        existing_tab_identities.ensure_capacity(existing_tab_ids.size());
        for (auto tab_id : existing_tab_ids) {
            auto it = m_transient_tab_incarnations.find(tab_id);
            if (it == m_transient_tab_incarnations.end())
                return Error::from_string_literal("A session tab is missing its logical incarnation");
            existing_tab_identities.append({ tab_id, it->value });
        }
    }
    if (existing_tab_identities.size() != existing_tab_ids.size())
        return Error::from_string_literal("A session tab is missing its logical incarnation");
    for (size_t index = 0; index < existing_tab_ids.size(); ++index) {
        if (existing_tab_identities[index].tab_id != existing_tab_ids[index] || !existing_tab_identities[index].is_valid())
            return Error::from_string_literal("Session tab identities do not match the native tab order");
    }

    auto previous_snapshot = TRY(load_tab_model_stack_snapshot(window_id));
    Vector<SessionTabId> new_tab_ids;
    Vector<WebView::LogicalTabIdentity> new_tab_identities;
    Vector<String> new_incarnations;
    new_tab_ids.ensure_capacity(urls.size());
    new_tab_identities.ensure_capacity(urls.size());
    new_incarnations.ensure_capacity(urls.size());
    for (size_t index = 0; index < urls.size(); ++index) {
        auto tab_id = TRY(m_tab_id_allocator.allocate());
        auto incarnation = create_logical_tab_incarnation();
        WebView::LogicalTabIdentity identity { tab_id, incarnation };
        if (!identity.is_valid())
            return Error::from_string_literal("Unable to create a valid logical tab identity");
        new_tab_ids.append(tab_id);
        new_tab_identities.append(identity);
        new_incarnations.append(move(incarnation));
        if (urls[index].scheme().is_empty())
            urls[index] = URL::about_blank();
    }

    auto stack_snapshot = TRY(builder(new_tab_ids, new_tab_identities, existing_tab_ids, existing_tab_identities,
        previous_snapshot.has_value() ? Optional<StringView> { previous_snapshot->bytes_as_string_view() } : Optional<StringView> {}));
    if (stack_snapshot.byte_count() > WebView::TabModelStackSnapshot::maximum_serialized_bytes)
        return Error::from_string_literal("Bookmark stack metadata exceeds the storage limit");
    auto decoded_snapshot = TRY(WebView::TabModelStackSnapshot::decode(stack_snapshot.bytes_as_string_view()));
    if (decoded_snapshot.window_id != window_id || decoded_snapshot.tabs.size() != existing_tab_ids.size() + new_tab_ids.size())
        return Error::from_string_literal("Bookmark stack metadata does not match the native session window");
    if (TRY(decoded_snapshot.encode()) != stack_snapshot)
        return Error::from_string_literal("Bookmark stack metadata is not in canonical form");

    HashMap<SessionTabId, WebView::LogicalTabIdentity> expected_identities;
    for (auto const& identity : existing_tab_identities)
        expected_identities.set(identity.tab_id, identity);
    for (auto const& identity : new_tab_identities)
        expected_identities.set(identity.tab_id, identity);
    HashMap<SessionTabId, Optional<WebView::StackId>> memberships;
    for (auto const& tab : decoded_snapshot.tabs) {
        auto expected = expected_identities.find(tab.identity.tab_id);
        if (expected == expected_identities.end() || expected->value != tab.identity || memberships.contains(tab.identity.tab_id))
            return Error::from_string_literal("Bookmark stack metadata contains a stale logical tab identity");
        memberships.set(tab.identity.tab_id, tab.parent_stack);
    }
    if (memberships.size() != expected_identities.size())
        return Error::from_string_literal("Bookmark stack metadata omits a native session tab");

    auto ordered_leaves = TRY(decoded_snapshot.ordered_tab_ids());
    if (ordered_leaves.size() != existing_tab_ids.size() + new_tab_ids.size())
        return Error::from_string_literal("Bookmark stack metadata does not cover every native tab");
    for (size_t index = 0; index < existing_tab_ids.size(); ++index) {
        if (ordered_leaves[index] != existing_tab_ids[index])
            return Error::from_string_literal("Bookmark stack metadata changes native tab order");
    }
    for (size_t index = 0; index < new_tab_ids.size(); ++index) {
        if (ordered_leaves[existing_tab_ids.size() + index] != new_tab_ids[index])
            return Error::from_string_literal("Bookmark stack metadata changes bookmark append order");
    }

    auto window_metadata = move(existing_window_metadata);
    for (auto tab_id : new_tab_ids)
        window_metadata.tabs_in_order.append(tab_id);
    Vector<TabWrite> writes;
    writes.ensure_capacity(new_tab_ids.size());
    for (size_t index = 0; index < new_tab_ids.size(); ++index) {
        writes.append({
            .id = new_tab_ids[index],
            .window_id = window_id,
            .tab_ordinal = index_as_i64(existing_tab_ids.size() + index),
            .url = urls[index],
            .current_used_step_index = 0,
            .snapshot_disposition = SnapshotDisposition::Preserve,
            .snapshot = nullptr,
            .pinned = false,
        });
    }
    if (m_persisted_storage.has_value())
        TRY(m_persisted_storage->append_tabs(writes, new_incarnations, window_metadata, stack_snapshot));

    for (size_t index = 0; index < new_tab_ids.size(); ++index) {
        auto inserted = m_transient_storage.open_tab(window_id, new_tab_ids[index], OpenTab { .window_id = window_id, .url = move(urls[index]), .current_used_step_index = 0, .history = {}, .dirty = false, .pinned = false });
        if (!inserted.has_value())
            return Error::from_string_literal("Unable to publish appended tabs into the native session");
        m_transient_tab_incarnations.set(new_tab_ids[index], move(new_incarnations[index]));
    }
    m_transient_tab_model_stack_snapshots.set(window_id, move(stack_snapshot));
    if (m_persisted_storage.has_value())
        m_transient_storage.mark_window_metadata_clean(window_id);
    return new_tab_ids;
}

void SessionStore::update_tab_state(TabStateUpdate update)
{
    auto const* tab = m_transient_storage.find_tab(update.tab_id);
    if (!tab)
        return;

    // A clean persisted tab has dropped its snapshot, so there is nothing to compare a push against.
    auto cache_is_authoritative = !m_persisted_storage.has_value() || tab->dirty;
    if (cache_is_authoritative && tab->url == update.url && snapshots_match(tab->history, update.history))
        return;

    m_transient_storage.set_tab_state(update.tab_id, move(update.history), move(update.url), m_persisted_storage.has_value());
}

void SessionStore::active_tab_changed(SessionTabId tab_id)
{
    m_transient_storage.set_active_tab(tab_id);
}

void SessionStore::tab_order_changed(TabOrderChanged changed)
{
    m_transient_storage.set_tab_order(changed.window_id, changed.ordered_tabs);
}

ErrorOr<void> SessionStore::tab_pinned_changed(SessionTabId tab_id, bool pinned)
{
    if (!m_transient_storage.set_tab_pinned(tab_id, pinned))
        return {};
    return drain_window_metadata();
}

void SessionStore::tab_moved(TabMoved moved)
{
    auto ordinal = index_as_size(moved.ordinal);
    if (!ordinal.has_value())
        return;

    auto old_window_id = m_transient_storage.move_tab(moved.tab_id, moved.new_window_id, *ordinal);
    if (!old_window_id.has_value())
        return;

    // On failure the next barrier drain rewrites every dirty window atomically.
    (void)drain_window_metadata();
}

ErrorOr<void> SessionStore::flush_tab(SessionTabId tab_id, OpenTab const& tab)
{
    auto write = tab_write_for(tab_id, tab, 0);
    TRY(m_persisted_storage->flush_tab(write));

    // Retain only the metadata needed to demote the persisted rows.
    m_transient_storage.mark_tab_flushed(tab_id, static_cast<size_t>(write.current_used_step_index));
    return {};
}

void SessionStore::append_closed_tab_unit(PendingTabClose const& pending)
{
    size_t mirror_step_index = pending.tab.current_used_step_index;
    if (pending.tab.dirty)
        mirror_step_index = is_storable(pending.tab.history) ? pending.tab.history->current_used_step_index : 0;

    ClosedUnit unit {
        .session_id = pending.unit_id,
        .kind = UnitKind::ClosedTab,
        .closed_time = pending.closed_at,
        .close_sequence = pending.close_sequence,
        .active_tab_index = 0,
        .source_window_id = pending.tab.window_id,
        .source_tab_index = pending.source_tab_index,
        .origin = ClosedSessionUnit::Origin::CloseAction,
        .tabs = {},
        .geometry = {},
    };
    unit.tabs.append({
        .active_url = pending.tab.url,
        .tab_id = pending.tab_id,
        .current_used_step_index = mirror_step_index,
        .history = m_persisted_storage.has_value() ? Optional<WebView::SessionHistorySnapshot> {} : pending.tab.history,
        .pinned = pending.tab.pinned,
    });
    m_transient_storage.append_closed_unit(move(unit));
}

void SessionStore::append_closed_window_unit(PendingWindowClose const& pending)
{
    ClosedUnit unit {
        .session_id = pending.window_id,
        .kind = UnitKind::ClosedWindow,
        .closed_time = pending.closed_at,
        .close_sequence = pending.close_sequence,
        .active_tab_index = min(pending.active_tab_index, pending.members.is_empty() ? 0 : index_as_i64(pending.members.size() - 1)),
        .source_window_id = pending.window_id,
        .source_tab_index = {},
        .origin = ClosedSessionUnit::Origin::CloseAction,
        .tabs = {},
        .geometry = pending.geometry,
    };
    for (auto const& member : pending.members) {
        size_t mirror_step_index = member.tab.current_used_step_index;
        if (member.tab.dirty)
            mirror_step_index = is_storable(member.tab.history) ? member.tab.history->current_used_step_index : 0;
        unit.tabs.append({
            .active_url = member.tab.url,
            .tab_id = member.tab_id,
            .current_used_step_index = mirror_step_index,
            .history = m_persisted_storage.has_value() ? Optional<WebView::SessionHistorySnapshot> {} : member.tab.history,
            .pinned = member.tab.pinned,
        });
    }
    m_transient_storage.append_closed_unit(move(unit));
}

ErrorOr<void> SessionStore::finish_tab_close(PendingTabClose const& pending)
{
    if (!is_tab_worth_keeping(pending.tab.url)) {
        if (m_persisted_storage.has_value()) {
            TRY(m_persisted_storage->discard_tab({
                .id = pending.tab_id,
                .remaining_window = remaining_window_write(pending.tab.window_id, pending.tab_id),
            }));
        }
        return {};
    }

    if (m_persisted_storage.has_value()) {
        TRY(m_persisted_storage->close_tab({
            .unit = {
                .id = pending.unit_id,
                .kind = UnitKind::ClosedTab,
                .closed_at = pending.closed_at,
                .close_sequence = pending.close_sequence,
                .source_window_id = pending.tab.window_id,
                .source_tab_index = pending.source_tab_index,
                .origin = ClosedSessionUnit::Origin::CloseAction,
                .active_tab_index = 0,
            },
            .tab = tab_write_for(pending.tab_id, pending.tab, 0),
            .remaining_window = remaining_window_write(pending.tab.window_id, pending.tab_id),
            .retention_limit = max_closed_units(UnitKind::ClosedTab),
        }));
    }
    append_closed_tab_unit(pending);
    m_transient_storage.prune_closed_units(UnitKind::ClosedTab, max_closed_units(UnitKind::ClosedTab));
    return {};
}

ErrorOr<void> SessionStore::finish_window_close(PendingWindowClose const& pending)
{
    bool any_tab_worth_keeping = false;
    for (auto const& member : pending.members)
        any_tab_worth_keeping |= is_tab_worth_keeping(member.tab.url);

    if (pending.members.is_empty() || !any_tab_worth_keeping) {
        if (m_persisted_storage.has_value())
            TRY(m_persisted_storage->delete_session_rows(pending.window_id));
        return {};
    }

    if (m_persisted_storage.has_value()) {
        ClosedWindowWrite write {
            .unit = {
                .id = pending.window_id,
                .kind = UnitKind::ClosedWindow,
                .closed_at = pending.closed_at,
                .close_sequence = pending.close_sequence,
                .source_window_id = pending.window_id,
                .source_tab_index = {},
                .origin = ClosedSessionUnit::Origin::CloseAction,
                .active_tab_index = min(pending.active_tab_index, index_as_i64(pending.members.size() - 1)),
                .restore_at_launch = pending.restore_at_launch,
            },
            .members = {},
            .retention_limit = max_closed_units(UnitKind::ClosedWindow),
        };
        for (auto const& member : pending.members)
            write.members.append(tab_write_for(member.tab_id, member.tab, 0));
        TRY(m_persisted_storage->close_window(write));
    }
    append_closed_window_unit(pending);
    m_transient_storage.prune_closed_units(UnitKind::ClosedWindow, max_closed_units(UnitKind::ClosedWindow));
    return {};
}

ErrorOr<void> SessionStore::tab_closed(TabClosed closed)
{
    auto const* tab = m_transient_storage.find_tab(closed.tab_id);
    if (!tab)
        return {};

    if (m_quitting) {
        ErrorOr<void> result;
        if (m_persisted_storage.has_value() && tab->dirty)
            result = flush_tab(closed.tab_id, *tab);
        m_transient_storage.remove_tab(closed.tab_id);
        m_transient_tab_incarnations.remove(closed.tab_id);
        return result;
    }

    Optional<i64> source_tab_index;
    if (auto index = m_transient_storage.tab_index(closed.tab_id); index.has_value()) {
        source_tab_index = index_as_i64(*index);
    }

    auto discard_without_undo = [&]() -> ErrorOr<void> {
        if (!m_persisted_storage.has_value()) {
            m_transient_storage.remove_tab(closed.tab_id);
            m_transient_tab_incarnations.remove(closed.tab_id);
            return {};
        }
        auto tab_window_id = tab->window_id;
        auto discard_result = drain_window_metadata();
        if (!discard_result.is_error())
            discard_result = m_persisted_storage->discard_tab({ .id = closed.tab_id, .remaining_window = remaining_window_write(tab_window_id, closed.tab_id) });
        if (discard_result.is_error()) {
            PendingTabClose discard {
                .tab_id = closed.tab_id,
                .unit_id = 0,
                .tab = *tab,
                .closed_at = canonicalized_to_milliseconds(closed.closed_at),
                .close_sequence = 0,
                .source_tab_index = source_tab_index,
                .discard = true,
            };
            m_pending_tab_closes.append(move(discard));
        }
        m_transient_storage.remove_tab(closed.tab_id);
        m_transient_tab_incarnations.remove(closed.tab_id);
        if (discard_result.is_error())
            return discard_result;
        m_transient_storage.mark_window_metadata_clean(tab_window_id);
        return {};
    };

    if (closed.keep_for_reopening == KeepForReopening::No)
        return discard_without_undo();

    auto close_sequence = m_close_sequence_allocator.allocate();
    if (close_sequence.is_error()) {
        auto result = discard_without_undo();
        if (WebView::history_debug_enabled())
            dbgln("[History] Tab closed without undo: {}", close_sequence.error());
        return result;
    }

    // Closes must retire the transient tab even when no unit id is allocatable for the demotion, and
    // the closed tab's rows must be discarded so startup recovery cannot resurrect it.
    auto unit_id = m_session_id_allocator.allocate();
    if (unit_id.is_error()) {
        auto result = discard_without_undo();
        if (WebView::history_debug_enabled())
            dbgln("[History] Tab closed without undo: {}", unit_id.error());
        return result;
    }

    PendingTabClose close {
        .tab_id = closed.tab_id,
        .unit_id = unit_id.value(),
        .tab = *tab,
        .closed_at = canonicalized_to_milliseconds(closed.closed_at),
        .close_sequence = close_sequence.value(),
        .source_tab_index = source_tab_index,
        .discard = false,
    };
    auto window_id = close.tab.window_id;

    auto result = drain_window_metadata();
    if (!result.is_error())
        result = finish_tab_close(close);
    if (result.is_error() && m_persisted_storage.has_value()) {
        // A clean tab's only snapshot is its rows; reads can still work while writes fail, so
        // rescue it rather than let the retry depend on the rows surviving.
        if (!close.tab.dirty) {
            if (auto snapshot = m_persisted_storage->load_tab_snapshot(closed.tab_id, close.tab.current_used_step_index); !snapshot.is_error()) {
                close.tab.history = snapshot.release_value();
                close.tab.dirty = true;
            }
        }
        m_pending_tab_closes.append(move(close));
    }

    m_transient_storage.remove_tab(closed.tab_id);
    m_transient_tab_incarnations.remove(closed.tab_id);
    if (!result.is_error() && m_persisted_storage.has_value())
        m_transient_storage.mark_window_metadata_clean(window_id);
    return result;
}

void SessionStore::tab_detached(SessionTabId tab_id)
{
    auto const* tab = m_transient_storage.find_tab(tab_id);
    if (!tab)
        return;

    if (!m_persisted_storage.has_value()) {
        m_transient_storage.remove_tab(tab_id);
        m_transient_tab_incarnations.remove(tab_id);
        return;
    }

    auto window_id = tab->window_id;
    auto result = drain_window_metadata();
    if (!result.is_error())
        result = m_persisted_storage->discard_tab({ .id = tab_id, .remaining_window = remaining_window_write(window_id, tab_id) });
    if (result.is_error()) {
        PendingTabClose discard {
            .tab_id = tab_id,
            .unit_id = 0,
            .tab = *tab,
            .closed_at = canonicalized_to_milliseconds(UnixDateTime::now()),
            .source_tab_index = {},
            .discard = true,
        };
        m_pending_tab_closes.append(move(discard));
    }

    m_transient_storage.remove_tab(tab_id);
    if (!result.is_error())
        m_transient_storage.mark_window_metadata_clean(window_id);
}

ErrorOr<void> SessionStore::window_closing(WindowClosing closing)
{
    auto const* window = m_transient_storage.find_window(closing.window_id);
    if (!window)
        return {};

    if (m_quitting) {
        if (m_persisted_storage.has_value()) {
            for (auto member_id : window->tabs) {
                if (auto const* tab = m_transient_storage.find_tab(member_id); tab && tab->dirty)
                    TRY(flush_tab(member_id, *tab));
            }
            if (window->metadata_dirty)
                m_retired_window_metadata.append(window_metadata_write(closing.window_id, *window));
        }
        m_transient_storage.remove_window(closing.window_id);
        return {};
    }

    auto closed_at = canonicalized_to_milliseconds(closing.closed_at);
    closing.active_tab_index = max(closing.active_tab_index, 0);

    // The last window closing counts as left open, until another window opens.
    auto restore_at_launch = m_transient_storage.window_count() == 1;

    auto make_pending_close = [&](SessionCloseSequence close_sequence, bool discard) {
        PendingWindowClose close {
            .window_id = closing.window_id,
            .members = {},
            .active_tab_index = closing.active_tab_index,
            .closed_at = closed_at,
            .close_sequence = close_sequence,
            .discard = discard,
            .restore_at_launch = restore_at_launch,
            .activation_sequence = window->activation_sequence,
            .geometry = window->geometry,
        };
        for (auto member_id : window->tabs) {
            if (auto const* tab = m_transient_storage.find_tab(member_id))
                close.members.append({ .tab_id = member_id, .unit_id = 0, .tab = *tab, .closed_at = closed_at, .source_tab_index = {}, .discard = false });
        }
        return close;
    };

    auto close_sequence = m_close_sequence_allocator.allocate();
    if (close_sequence.is_error()) {
        auto close = make_pending_close(0, true);
        ErrorOr<void> result;
        if (m_persisted_storage.has_value())
            result = m_persisted_storage->delete_session_rows(closing.window_id);
        if (result.is_error() && m_persisted_storage.has_value()) {
            if (window->metadata_dirty)
                m_retired_window_metadata.append(window_metadata_write(closing.window_id, *window));
            m_pending_window_closes.append(move(close));
        }
        m_transient_storage.remove_window(closing.window_id);
        if (WebView::history_debug_enabled())
            dbgln("[History] Window closed without undo: {}", close_sequence.error());
        return result;
    }

    // Resolve pending child closes before changing the window unit's kind.
    bool topology_is_current = true;
    if (m_persisted_storage.has_value()) {
        topology_is_current = !drain_window_metadata().is_error();
        if (topology_is_current) {
            for (size_t i = 0; i < m_pending_tab_closes.size();) {
                auto const& pending = m_pending_tab_closes[i];
                if (pending.tab.window_id != closing.window_id) {
                    ++i;
                    continue;
                }
                ErrorOr<void> result;
                if (pending.discard)
                    result = m_persisted_storage->discard_tab({ .id = pending.tab_id, .remaining_window = remaining_window_write(closing.window_id, pending.tab_id) });
                else
                    result = finish_tab_close(pending);
                if (result.is_error())
                    ++i;
                else
                    m_pending_tab_closes.remove(i);
            }
        }
    }

    auto close = make_pending_close(close_sequence.value(), false);

    ErrorOr<void> result;
    bool queue_close = m_persisted_storage.has_value() && (!topology_is_current || window_has_pending_tab_closes(closing.window_id));
    if (!queue_close) {
        result = finish_window_close(close);
        queue_close = result.is_error() && m_persisted_storage.has_value();
    }
    if (queue_close) {
        // A retired window leaves the drain's reach; carry its stale topology until a drain commits.
        if (window->metadata_dirty)
            m_retired_window_metadata.append(window_metadata_write(closing.window_id, *window));
        m_pending_window_closes.append(move(close));
    }
    m_transient_storage.remove_window(closing.window_id);
    return result;
}

void SessionStore::application_quitting()
{
    m_quitting = true;
    flush_dirty_state();
}

void SessionStore::application_quit_aborted()
{
    m_quitting = false;
}

// A run that the next launch doesn't bring back whole leaves nothing of itself on disk but the pinned tabs.
void SessionStore::mark_clean_exit(AfterExit after_exit)
{
    m_consecutive_unclean_exits = 0;
    if (!m_persisted_storage.has_value())
        return;
    if (after_exit == AfterExit::KeepPinnedTabs) {
        // Which tabs are pinned has to be on disk first, or a tab that was pinned since the last write would go too.
        if (auto result = drain_window_metadata(); result.is_error())
            dbgln("Unable to save which tabs are pinned, so the session stays in the session store: {}", result.error());
        else if (auto result = discard_pending_closes(); result.is_error())
            dbgln("Unable to remove what was closed, so the session stays in the session store: {}", result.error());
        else if (auto result = m_persisted_storage->forget_all_but_pinned_tabs(); result.is_error())
            dbgln("Unable to remove the session from the session store: {}", result.error());
    }
    if (auto result = m_persisted_storage->write_lifecycle(true, 0, after_exit == AfterExit::Restart); result.is_error())
        dbgln("Unable to record a clean exit in the session store: {}", result.error());
}

// A close that failed to write leaves what it closed among the open windows and tabs, where a pinned tab would be kept,
// and would write it back once it is tried again. Nothing closed is kept, so such a close removes its rows instead. Only
// the window that the next launch brings back is written as it was closed, since its pending close alone holds the latest
// state of its tabs, unless deleting browsing data took it.
ErrorOr<void> SessionStore::discard_pending_closes()
{
    for (auto const& pending : m_pending_tab_closes)
        TRY(m_persisted_storage->discard_tab({ .id = pending.tab_id, .remaining_window = remaining_window_write(pending.tab.window_id, pending.tab_id) }));
    m_pending_tab_closes.clear();

    for (auto const& pending : m_pending_window_closes) {
        if (pending.discard || !pending.restore_at_launch)
            TRY(m_persisted_storage->delete_session_rows(pending.window_id));
        else
            TRY(finish_window_close(pending));
    }
    m_pending_window_closes.clear();
    return {};
}

bool SessionStore::has_closed_units() const
{
    return any_of(m_transient_storage.closed_units(), [&](auto const& unit) { return !m_reserved_closed_units.contains(unit.session_id); });
}

Vector<RestoredSessionWindow> SessionStore::take_launch_plan()
{
    return move(m_launch_plan);
}

Optional<WebView::SessionHistorySnapshot> SessionStore::load_tab_history(SessionTabId tab_id)
{
    auto const* tab = m_transient_storage.find_tab(tab_id);
    if (!tab)
        return {};
    if (tab->dirty || !m_persisted_storage.has_value())
        return tab->history;

    auto snapshot = m_persisted_storage->load_tab_snapshot(tab_id, tab->current_used_step_index);
    if (snapshot.is_error()) {
        if (WebView::history_debug_enabled())
            dbgln("[History] Failed to load tab {} history: {}", tab_id, snapshot.error());
        return {};
    }
    return snapshot.release_value();
}

ErrorOr<Optional<ClosedSessionUnit>> SessionStore::take_most_recently_closed()
{
    auto const& closed_units = m_transient_storage.closed_units();
    for (size_t i = closed_units.size(); i > 0; --i) {
        auto id = closed_units[i - 1].session_id;
        if (!m_reserved_closed_units.contains(id))
            return take_closed_unit(id);
    }
    return Optional<ClosedSessionUnit> {};
}

Vector<RecentlyClosedSessionUnit> SessionStore::recently_closed_units(size_t limit) const
{
    Vector<RecentlyClosedSessionUnit> units;
    auto const& closed_units = m_transient_storage.closed_units();
    for (size_t i = closed_units.size(); i > 0 && units.size() < limit; --i) {
        auto const& unit = closed_units[i - 1];
        if (unit.tabs.is_empty() || m_reserved_closed_units.contains(unit.session_id))
            continue;
        auto active_tab_index = clamp(unit.active_tab_index, 0, index_as_i64(unit.tabs.size() - 1));
        units.append({
            .id = unit.session_id,
            .active_url = unit.tabs[active_tab_index].active_url,
            .tab_count = unit.tabs.size(),
            .was_window = unit.kind == UnitKind::ClosedWindow,
            .from_startup_recovery = unit.origin == ClosedSessionUnit::Origin::StartupRecovery,
            .closed_at = unit.closed_time,
            .source_tab_index = unit.source_tab_index,
            .pinned = unit.tabs[active_tab_index].pinned,
        });
    }
    return units;
}

ErrorOr<Optional<ClosedSessionUnit>> SessionStore::take_closed_unit(SessionWindowId unit_id)
{
    if (m_reserved_closed_units.contains(unit_id))
        return Optional<ClosedSessionUnit> {};
    auto unit = m_transient_storage.closed_units().first_matching([&](auto const& unit) { return unit.session_id == unit_id; });
    if (!unit.has_value())
        return Optional<ClosedSessionUnit> {};

    ClosedSessionUnit result {
        .id = unit_id,
        .tabs = {},
        .active_tab_index = unit->active_tab_index,
        .was_window = unit->kind == UnitKind::ClosedWindow,
        .source_window_id = unit->source_window_id,
        .source_tab_index = unit->source_tab_index,
        .origin = unit->origin,
        .geometry = unit->geometry,
    };

    if (m_persisted_storage.has_value()) {
        result.tabs = TRY(m_persisted_storage->take_closed_unit(unit_id));
        if (!result.tabs.is_empty())
            m_units_being_reopened.set(unit_id, unit->closed_time);
        (void)m_transient_storage.take_closed_unit(unit_id);
    } else {
        auto taken = m_transient_storage.take_closed_unit(unit_id).release_value();
        for (auto& tab : taken.tabs)
            result.tabs.append({ .active_url = move(tab.active_url), .history = move(tab.history), .pinned = tab.pinned, .tab_id = {}, .current_used_step_index = 0 });
    }

    if (result.tabs.is_empty())
        return Optional<ClosedSessionUnit> {};
    result.active_tab_index = min(result.active_tab_index, index_as_i64(result.tabs.size() - 1));
    return Optional<ClosedSessionUnit> { move(result) };
}

ErrorOr<Optional<ClosedSessionUnit>> SessionStore::reserve_closed_unit(SessionWindowId unit_id)
{
    if (m_reserved_closed_units.contains(unit_id))
        return Optional<ClosedSessionUnit> {};
    auto unit = m_transient_storage.closed_units().first_matching([&](auto const& unit) { return unit.session_id == unit_id; });
    if (!unit.has_value())
        return Optional<ClosedSessionUnit> {};

    ClosedSessionUnit result {
        .id = unit_id,
        .tabs = {},
        .active_tab_index = unit->active_tab_index,
        .was_window = unit->kind == UnitKind::ClosedWindow,
        .source_window_id = unit->source_window_id,
        .source_tab_index = unit->source_tab_index,
        .origin = unit->origin,
        .geometry = unit->geometry,
    };
    if (m_persisted_storage.has_value()) {
        result.tabs = TRY(m_persisted_storage->load_closed_unit(unit_id));
    } else {
        for (auto const& tab : unit->tabs)
            result.tabs.append({ .active_url = tab.active_url, .history = tab.history, .pinned = tab.pinned });
    }
    if (result.tabs.is_empty())
        return Optional<ClosedSessionUnit> {};
    result.active_tab_index = min(result.active_tab_index, index_as_i64(result.tabs.size() - 1));
    m_reserved_closed_units.set(unit_id);
    if (on_closed_units_changed)
        on_closed_units_changed();
    return Optional<ClosedSessionUnit> { move(result) };
}

ErrorOr<void> SessionStore::complete_closed_unit_restore(SessionWindowId unit_id, Vector<SessionTabId> const& restored_tab_ids)
{
    if (!m_reserved_closed_units.contains(unit_id))
        return {};
    auto closed_unit = m_transient_storage.closed_units().first_matching([&](auto const& unit) { return unit.session_id == unit_id; });
    if (!closed_unit.has_value())
        return Error::from_string_literal("The reserved closed unit is no longer available");
    if (restored_tab_ids.size() != closed_unit->tabs.size())
        return Error::from_string_literal("Not every tab in the closed unit finished restoring");

    Vector<ClosedSessionTab> original_tabs;
    if (m_persisted_storage.has_value()) {
        if (restored_tab_ids.is_empty())
            return Error::from_string_literal("A persisted closed unit cannot be consumed before its restored tabs are saved");
        original_tabs = TRY(m_persisted_storage->load_closed_unit(unit_id));
    } else {
        for (auto const& tab : closed_unit->tabs)
            original_tabs.append({ .active_url = tab.active_url, .history = tab.history, .pinned = tab.pinned });
    }
    if (original_tabs.size() != restored_tab_ids.size())
        return Error::from_string_literal("The closed unit no longer has a complete set of restorable tabs");

    for (size_t i = 0; i < restored_tab_ids.size(); ++i) {
        auto tab_id = restored_tab_ids[i];
        auto const* tab = m_transient_storage.find_tab(tab_id);
        if (!tab)
            return Error::from_string_literal("A restored session tab closed before it was persisted");
        if (tab->url != original_tabs[i].active_url)
            return Error::from_string_literal("A restored session tab has not reached its saved URL");
        if (original_tabs[i].history.has_value()) {
            if (!tab->history.has_value() || tab->history->current_used_step_index >= tab->history->used_steps.size())
                return Error::from_string_literal("A restored session tab has not saved its session history");
            auto current_step = tab->history->used_steps[tab->history->current_used_step_index];
            auto current_entry = tab->history->entries.first_matching([&](auto const& entry) { return entry.step == current_step; });
            if (!current_entry.has_value() || current_entry->url != original_tabs[i].active_url)
                return Error::from_string_literal("A restored session tab has not saved the expected history entry");
        }
    }

    if (m_persisted_storage.has_value()) {
        for (auto tab_id : restored_tab_ids) {
            auto const* tab = m_transient_storage.find_tab(tab_id);
            TRY(flush_tab(tab_id, *tab));
        }
    }
    if (m_persisted_storage.has_value())
        TRY(m_persisted_storage->delete_closed_unit(unit_id));
    (void)m_transient_storage.take_closed_unit(unit_id);
    m_reserved_closed_units.remove(unit_id);
    if (on_closed_units_changed)
        on_closed_units_changed();
    return {};
}

void SessionStore::cancel_closed_unit_restore(SessionWindowId unit_id)
{
    if (!m_reserved_closed_units.remove(unit_id))
        return;
    if (on_closed_units_changed)
        on_closed_units_changed();
}

ErrorOr<void> SessionStore::remove_entries_accessed_since(UnixDateTime since)
{
    auto closed_units = m_transient_storage.remove_closed_units_since(since);

    if (!m_persisted_storage.has_value()) {
        m_pending_tab_closes.remove_all_matching([&](auto const& pending) { return pending.closed_at >= since; });
        m_pending_window_closes.remove_all_matching([&](auto const& pending) { return pending.closed_at >= since; });
        return {};
    }

    if (!m_pending_clear_closed_units.has_value())
        m_pending_clear_closed_units = PendingClearClosedUnits {};
    auto& pending_clear = *m_pending_clear_closed_units;
    for (auto const& [unit_id, closed_at] : m_units_being_reopened) {
        if (closed_at >= since)
            closed_units.append(unit_id);
    }
    m_units_being_reopened.remove_all_matching([&](auto, auto closed_at) { return closed_at >= since; });

    for (auto closed_unit : closed_units) {
        if (!pending_clear.closed_units.contains_slow(closed_unit))
            pending_clear.closed_units.append(closed_unit);
    }

    // Convert matching pending closes into deletion retries.
    for (auto& pending : m_pending_tab_closes) {
        if (pending.closed_at < since)
            continue;
        pending.discard = true;
        if (!pending_clear.pending_tabs.contains_slow(pending.tab_id))
            pending_clear.pending_tabs.append(pending.tab_id);
    }
    for (auto& pending : m_pending_window_closes) {
        if (pending.closed_at < since)
            continue;
        pending.discard = true;
        if (!pending_clear.pending_windows.contains_slow(pending.window_id))
            pending_clear.pending_windows.append(pending.window_id);
    }

    return retry_pending_clear_closed_units();
}

ErrorOr<void> SessionStore::retry_pending_clear_closed_units()
{
    VERIFY(m_persisted_storage.has_value());
    VERIFY(m_pending_clear_closed_units.has_value());

    auto const& pending_clear = *m_pending_clear_closed_units;
    ClearClosedUnitsWrite write { .closed_units = pending_clear.closed_units, .pending_tabs = {}, .pending_windows = {} };
    for (auto const& pending : m_pending_tab_closes) {
        if (pending_clear.pending_tabs.contains_slow(pending.tab_id))
            write.pending_tabs.append({ .id = pending.tab_id, .remaining_window = remaining_window_write(pending.tab.window_id, pending.tab_id) });
    }
    for (auto const& pending : m_pending_window_closes) {
        if (pending_clear.pending_windows.contains_slow(pending.window_id))
            write.pending_windows.append(pending.window_id);
    }

    TRY(drain_window_metadata());
    TRY(m_persisted_storage->clear_closed_units(write));

    m_pending_tab_closes.remove_all_matching([&](auto const& pending) { return pending_clear.pending_tabs.contains_slow(pending.tab_id); });
    m_pending_window_closes.remove_all_matching([&](auto const& pending) { return pending_clear.pending_windows.contains_slow(pending.window_id); });
    m_pending_clear_closed_units.clear();
    return {};
}

void SessionStore::flush_dirty_state()
{
    if (!m_persisted_storage.has_value())
        return;

    if (m_pending_clear_closed_units.has_value())
        (void)retry_pending_clear_closed_units();

    // Pending retries rewrite ordinals, so they only run once the persisted topology is current.
    bool any_close_completed = false;
    if (!drain_window_metadata().is_error()) {
        for (size_t i = 0; i < m_pending_tab_closes.size();) {
            auto const& pending = m_pending_tab_closes[i];
            ErrorOr<void> result;
            if (pending.discard) {
                result = m_persisted_storage->discard_tab({ .id = pending.tab_id, .remaining_window = remaining_window_write(pending.tab.window_id, pending.tab_id) });
            } else {
                result = finish_tab_close(pending);
                if (!result.is_error())
                    any_close_completed = true;
            }
            if (result.is_error())
                ++i;
            else
                m_pending_tab_closes.remove(i);
        }

        for (size_t i = 0; i < m_pending_window_closes.size();) {
            auto const& pending = m_pending_window_closes[i];
            // The persisted unit must stay open until every pending child row has left it.
            if (!pending.discard && window_has_pending_tab_closes(pending.window_id)) {
                ++i;
                continue;
            }
            ErrorOr<void> result;
            if (pending.discard) {
                result = m_persisted_storage->delete_session_rows(pending.window_id);
            } else {
                result = finish_window_close(pending);
                if (!result.is_error())
                    any_close_completed = true;
            }
            if (result.is_error())
                ++i;
            else
                m_pending_window_closes.remove(i);
        }
    }

    Vector<SessionTabId> dirty_tabs;
    m_transient_storage.for_each_tab([&](auto tab_id, auto const& tab) {
        if (tab.dirty)
            dirty_tabs.append(tab_id);
    });
    for (auto tab_id : dirty_tabs) {
        if (auto const* tab = m_transient_storage.find_tab(tab_id))
            (void)flush_tab(tab_id, *tab);
    }

    if (any_close_completed && on_closed_units_changed)
        on_closed_units_changed();
}

}
