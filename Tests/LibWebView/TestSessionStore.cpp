/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Random.h>
#include <AK/ScopeGuard.h>
#include <LibCore/Directory.h>
#include <LibCore/StandardPaths.h>
#include <LibDatabase/Database.h>
#include <LibDatabase/ResultRow.h>
#include <LibFileSystem/FileSystem.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebView/SessionStore.h>
#include <LibWebView/TabModelSnapshot.h>

using namespace WebView;

static URL::URL parse_url(StringView url)
{
    auto parsed_url = URL::Parser::basic_parse(url);
    VERIFY(parsed_url.has_value());
    return parsed_url.release_value();
}

static Web::HTML::SessionHistoryEntryDescriptor make_entry(i32 step, StringView url, u64 document_state_id, u8 state_byte)
{
    Web::HTML::SessionHistoryEntryDescriptor entry;
    entry.step = step;
    entry.url = parse_url(url);
    entry.document_state.id = { 1, document_state_id };
    entry.document_state.ever_populated = true;
    entry.document_state.history_policy_container = Web::HTML::DocumentStateClient::Tag;
    entry.classic_history_api_state = Web::HTML::StorageSerializationRecord { MUST(ByteBuffer::copy({ &state_byte, 1 })) };
    entry.navigation_api_state = Web::HTML::StorageSerializationRecord { MUST(ByteBuffer::copy({ &state_byte, 1 })) };
    entry.directive_state_id = { 2, document_state_id };
    entry.directive_state_value = "text=target"_string;
    return entry;
}

static SessionHistorySnapshot make_snapshot(Vector<StringView> urls, u8 state_byte = 0x11)
{
    SessionHistorySnapshot snapshot;
    for (size_t i = 0; i < urls.size(); ++i) {
        snapshot.entries.append(make_entry(static_cast<i32>(i), urls[i], i + 1, state_byte));
        snapshot.used_steps.append(static_cast<i32>(i));
    }
    snapshot.current_used_step_index = urls.size() - 1;
    return snapshot;
}

static i64 select_i64(Database::Database& database, String const& sql)
{
    auto statement = MUST(database.prepare_statement(sql));
    i64 value = -1;
    database.execute_statement(statement, [&](auto statement_id) -> ErrorOr<void> {
        value = database.result_column<i64>(statement_id, 0);
        return {};
    });
    return value;
}

static NonnullRefPtr<Database::Database> create_session_database()
{
    auto database = MUST(Database::Database::create_memory_backed({ .foreign_keys = Database::Database::ForeignKeys::Yes }));
    MUST(SessionStore::migrate_schema(*database));
    return database;
}

static i64 count_entry_rows(Database::Database& database, i64 tab_id)
{
    return select_i64(database, MUST(String::formatted("SELECT COUNT(*) FROM SessionEntries INNER JOIN SessionHistories ON SessionEntries.history_id = SessionHistories.id WHERE SessionHistories.tab_id = {};", tab_id)));
}

static SessionTabId open_tab(SessionStore& store, SessionWindowId window, StringView url)
{
    return MUST(store.tab_opened({ .window_id = window, .initial_url = parse_url(url), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
}

static String make_tab_model_json(SessionWindowId window, Vector<SessionTabId> const& tab_ids, StringView title = "snapshot"sv)
{
    TabModel model;
    auto title_string = MUST(String::from_utf8(title));
    for (auto tab_id : tab_ids)
        MUST(model.insert_tab({ .id = tab_id, .window_id = window, .title = title_string, .url = parse_url("https://snapshot.example/"sv) }));
    return MUST(MUST(TabModelSnapshot::capture(model, window)).encode());
}

static TabModelSnapshot make_tab_model_snapshot(SessionWindowId window, Vector<SessionTabId> const& tab_ids, StringView title = "snapshot"sv)
{
    return MUST(TabModelSnapshot::decode(make_tab_model_json(window, tab_ids, title)));
}

static TabModelSnapshot make_release_snapshot(SessionWindowId window, SessionTabId tab_id, URL::URL url, TabLifecycle lifecycle, u64 generation)
{
    TabModel model;
    MUST(model.insert_tab({
        .id = tab_id,
        .window_id = window,
        .title = "release candidate"_string,
        .url = move(url),
        .lifecycle = lifecycle,
        .generation = generation,
    }));
    return MUST(TabModelSnapshot::capture(model, window));
}

static void drop_hibernation_candidate_schema(Database::Database& database)
{
    for (auto trigger : { "GuardHibernationCandidateTabDelete"sv, "GuardHibernationCandidateTabUpdate"sv, "GuardHibernationCandidateWindowTabDelete"sv, "GuardHibernationCandidateWindowTabUpdate"sv, "GuardHibernationCandidateWindowInsert"sv, "GuardHibernationCandidateWindowDelete"sv, "GuardHibernationCandidateWindowKind"sv, "GuardHibernationCandidateWindowMetadata"sv, "GuardHibernationCandidateSnapshot"sv })
        MUST(database.execute_raw(ByteString::formatted("DROP TRIGGER IF EXISTS {};", trigger)));
    MUST(database.execute_raw("PRAGMA foreign_keys = OFF;"sv));
    for (auto table : { "HibernationCandidateCspDirectiveValues"sv, "HibernationCandidateCspDirectives"sv, "HibernationCandidateCspPolicies"sv, "HibernationCandidateUpgradeInsecureNavigations"sv, "HibernationCandidatePolicyContainers"sv, "HibernationCandidateNestedHistories"sv, "HibernationCandidateEntries"sv, "HibernationCandidateHistories"sv, "HibernationCandidateUsedSteps"sv, "TabHibernationCandidates"sv })
        MUST(database.execute_raw(ByteString::formatted("DROP TABLE IF EXISTS {};", table)));
    MUST(database.execute_raw("PRAGMA foreign_keys = ON;"sv));
}

static void recreate_empty_v14_candidate_table(Database::Database& database)
{
    MUST(database.execute_raw("DROP TABLE TabHibernationCandidates;"sv));
    MUST(database.execute_raw(R"SQL(CREATE TABLE TabHibernationCandidates ( tab_id INTEGER PRIMARY KEY REFERENCES SessionTabs(id) ON DELETE CASCADE, window_id INTEGER NOT NULL REFERENCES Sessions(id) ON DELETE CASCADE, source_generation INTEGER NOT NULL CHECK (typeof(source_generation) = 'integer' AND source_generation > 0 AND source_generation < 9223372036854775806), target_generation INTEGER NOT NULL CHECK (typeof(target_generation) = 'integer' AND target_generation = source_generation + 1 AND target_generation < 9223372036854775807), operation_nonce INTEGER NOT NULL CHECK (typeof(operation_nonce) = 'integer' AND operation_nonce > 0), source_boot_id TEXT NOT NULL CHECK (typeof(source_boot_id) = 'text' AND length(source_boot_id) > 0 AND length(source_boot_id) <= 128), source_pid INTEGER NOT NULL CHECK (typeof(source_pid) = 'integer' AND source_pid > 0), source_start_time_ticks INTEGER NOT NULL CHECK (typeof(source_start_time_ticks) = 'integer' AND source_start_time_ticks > 0), source_child_id INTEGER NOT NULL CHECK (typeof(source_child_id) = 'integer' AND source_child_id > 0), source_page_id INTEGER NOT NULL CHECK (typeof(source_page_id) = 'integer' AND source_page_id > 0), phase INTEGER NOT NULL CHECK (typeof(phase) = 'integer' AND phase BETWEEN 0 AND 3), storage_payload BLOB NOT NULL CHECK (typeof(storage_payload) = 'blob' AND length(storage_payload) > 0 AND length(storage_payload) <= 16777216), storage_digest TEXT NOT NULL CHECK (typeof(storage_digest) = 'text' AND length(storage_digest) = 64), history_current_used_step_index INTEGER, pending_window_snapshot TEXT, wake_nonce INTEGER, wake_target_generation INTEGER, wake_boot_id TEXT, wake_pid INTEGER, wake_start_time_ticks INTEGER, wake_child_id INTEGER, wake_page_id INTEGER, CHECK ((phase IN (0, 2) AND typeof(pending_window_snapshot) = 'text' AND length(CAST(pending_window_snapshot AS BLOB)) <= 16777216) OR (phase IN (1, 3) AND pending_window_snapshot IS NULL)), CHECK ((phase = 3 AND history_current_used_step_index IS NULL) OR (phase IN (0, 1, 2) AND typeof(history_current_used_step_index) = 'integer' AND history_current_used_step_index >= 0)), CHECK ((phase IN (0, 1) AND wake_nonce IS NULL AND wake_target_generation IS NULL AND wake_boot_id IS NULL AND wake_pid IS NULL AND wake_start_time_ticks IS NULL AND wake_child_id IS NULL AND wake_page_id IS NULL) OR (phase IN (2, 3) AND typeof(wake_nonce) = 'integer' AND wake_nonce > 0 AND typeof(wake_target_generation) = 'integer' AND wake_target_generation = target_generation + 1 AND ((wake_pid IS NULL AND wake_boot_id IS NULL AND wake_start_time_ticks IS NULL AND wake_child_id IS NULL AND wake_page_id IS NULL AND phase = 2) OR (wake_pid IS NOT NULL AND typeof(wake_pid) = 'integer' AND wake_pid > 0 AND typeof(wake_boot_id) = 'text' AND length(wake_boot_id) > 0 AND length(wake_boot_id) <= 128 AND wake_start_time_ticks IS NOT NULL AND typeof(wake_start_time_ticks) = 'integer' AND wake_start_time_ticks > 0 AND wake_child_id IS NOT NULL AND typeof(wake_child_id) = 'integer' AND wake_child_id > 0 AND wake_page_id IS NOT NULL AND typeof(wake_page_id) = 'integer' AND wake_page_id > 0)))) ))SQL"sv));
    MUST(database.execute_raw("CREATE INDEX TabHibernationCandidatesByWindow ON TabHibernationCandidates(window_id, tab_id);"sv));
    MUST(database.execute_raw("CREATE UNIQUE INDEX OneActiveHibernationCandidatePerWindow ON TabHibernationCandidates(window_id) WHERE phase IN (0, 2);"sv));
    MUST(database.execute_raw("UPDATE SchemaVersions SET version = 14 WHERE store = 'Sessions';"sv));
}

static void create_legacy_pending_release_table(Database::Database& database)
{
    MUST(database.execute_raw("CREATE TABLE PendingTabReleases (operation_nonce INTEGER PRIMARY KEY CHECK (operation_nonce > 0), window_id INTEGER NOT NULL, tab_id INTEGER NOT NULL UNIQUE, host_generation INTEGER NOT NULL CHECK (host_generation > 0));"sv));
    MUST(database.execute_raw("CREATE INDEX PendingTabReleasesByWindow ON PendingTabReleases(window_id, tab_id);"sv));
}

static ErrorOr<String> make_append_tab_model_snapshot(SessionWindowId window, Vector<SessionTabId> const& existing_ids, Vector<URL::URL> const& existing_urls, Vector<bool> const& existing_pins, Optional<SessionTabId> selected, Optional<SessionTabId> active, ReadonlySpan<SessionTabId> new_ids, Vector<URL::URL> const& new_urls, StackId new_stack_id, TabLifecycle new_lifecycle = TabLifecycle::Dormant, bool new_pinned = false, bool new_keep_awake = false, u64 new_generation = 0)
{
    if (existing_ids.size() != existing_urls.size() || existing_ids.size() != existing_pins.size() || new_ids.size() != new_urls.size())
        return Error::from_string_literal("Invalid test tab snapshot fixture");

    TabModel model;
    Vector<TabModelRecord> existing_records;
    for (size_t i = 0; i < existing_ids.size(); ++i)
        existing_records.append({ .id = existing_ids[i], .window_id = window, .title = MUST(String::formatted("Existing {}", existing_ids[i])), .url = existing_urls[i], .pinned = existing_pins[i] });
    TRY(model.insert_tabs(move(existing_records)));
    TRY(model.create_stack({ .id = new_stack_id, .window_id = window, .name = "Imported folder"_string }));

    Vector<TabModelRecord> new_records;
    for (size_t i = 0; i < new_ids.size(); ++i)
        new_records.append({ .id = new_ids[i], .window_id = window, .parent_stack = new_stack_id, .title = MUST(String::formatted("Imported {}", i)), .url = new_urls[i], .pinned = new_pinned, .keep_awake = new_keep_awake, .lifecycle = new_lifecycle, .generation = new_generation });
    TRY(model.insert_tabs(move(new_records)));
    TRY(model.restore_window_state(window, selected, active));
    return TRY(MUST(TabModelSnapshot::capture(model, window)).encode());
}

static ErrorOr<TabModelSnapshot> make_append_tab_model_snapshot_typed(SessionWindowId window, Vector<SessionTabId> const& existing_ids, Vector<URL::URL> const& existing_urls, Vector<bool> const& existing_pins, Optional<SessionTabId> selected, Optional<SessionTabId> active, ReadonlySpan<SessionTabId> new_ids, Vector<URL::URL> const& new_urls, StackId new_stack_id, TabLifecycle new_lifecycle = TabLifecycle::Dormant)
{
    auto serialized = TRY(make_append_tab_model_snapshot(window, existing_ids, existing_urls, existing_pins, selected, active, new_ids, new_urls, new_stack_id, new_lifecycle));
    return TabModelSnapshot::decode(serialized.bytes_as_string_view());
}

// Takes the schema back to SESSIONS_SCHEMA_DOCUMENT_POLICY_VERSION, so every migration after it runs again.
static void rewind_sessions_schema_to_version_4(Database::Database& database)
{
    drop_hibernation_candidate_schema(database);
    MUST(database.execute_raw("DROP TRIGGER IF EXISTS GuardPendingReleaseTabDelete;"sv));
    MUST(database.execute_raw("DROP TRIGGER IF EXISTS GuardPendingReleaseTabUpdate;"sv));
    MUST(database.execute_raw("DROP TRIGGER IF EXISTS GuardPendingReleaseWindowDelete;"sv));
    MUST(database.execute_raw("DROP TRIGGER IF EXISTS GuardPendingReleaseWindowKind;"sv));
    MUST(database.execute_raw("DROP TRIGGER IF EXISTS GuardPendingReleaseSnapshot;"sv));
    MUST(database.execute_raw("DROP TRIGGER IF EXISTS GuardPendingReleaseTabInsert;"sv));
    MUST(database.execute_raw("DROP TABLE IF EXISTS PendingTabReleases;"sv));
    MUST(database.execute_raw("DROP TABLE SessionUpgradeInsecureNavigations;"sv));
    MUST(database.execute_raw("ALTER TABLE SessionPolicyContainers DROP COLUMN insecure_requests_policy;"sv));
    MUST(database.execute_raw("ALTER TABLE Sessions DROP COLUMN maximized;"sv));
    MUST(database.execute_raw("ALTER TABLE Sessions DROP COLUMN height;"sv));
    MUST(database.execute_raw("ALTER TABLE Sessions DROP COLUMN width;"sv));
    MUST(database.execute_raw("ALTER TABLE Sessions DROP COLUMN y;"sv));
    MUST(database.execute_raw("ALTER TABLE Sessions DROP COLUMN x;"sv));
    MUST(database.execute_raw("ALTER TABLE Sessions DROP COLUMN restore_at_launch;"sv));
    MUST(database.execute_raw("ALTER TABLE Sessions DROP COLUMN activation_sequence;"sv));
    MUST(database.execute_raw("DROP TABLE SessionLifecycle;"sv));
    MUST(database.execute_raw("ALTER TABLE SessionTabs DROP COLUMN pinned;"sv));
    MUST(database.execute_raw("ALTER TABLE Sessions DROP COLUMN tab_model_snapshot;"sv));
    MUST(database.execute_raw("UPDATE SchemaVersions SET version = 4 WHERE store = 'Sessions';"sv));
}

// What the frontend does at Quit: Every window closes in quitting mode, and the run then ends normally.
static void quit_cleanly(SessionStore& store, Vector<SessionWindowId> const& windows)
{
    store.application_quitting();
    for (auto window : windows)
        MUST(store.window_closing({ .window_id = window, .active_tab_index = 0, .closed_at = UnixDateTime::now() }));
    store.mark_clean_exit();
}

TEST_CASE(fresh_database_migrates_to_the_latest_schema)
{
    auto database = TRY_OR_FAIL(Database::Database::create_memory_backed({ .foreign_keys = Database::Database::ForeignKeys::Yes }));
    EXPECT_EQ(TRY_OR_FAIL(WebView::SessionStore::migrate_schema(*database)), Database::MigrationOutcome::Success);

    for (auto table : { "Sessions"sv, "SessionTabs"sv, "SessionUsedSteps"sv, "SessionHistories"sv, "SessionNestedHistories"sv, "SessionEntries"sv, "SessionUpgradeInsecureNavigations"sv, "TabHibernationCandidates"sv, "HibernationCandidateUsedSteps"sv, "HibernationCandidateHistories"sv, "HibernationCandidateNestedHistories"sv, "HibernationCandidateEntries"sv })
        EXPECT(TRY_OR_FAIL(database->table_exists(table)));
    EXPECT(!TRY_OR_FAIL(database->table_exists("PendingTabReleases"sv)));
    EXPECT_EQ(TRY_OR_FAIL(database->schema_version("Sessions"sv)), Optional<u32> { 15u });
}

TEST_CASE(version_9_database_migrates_to_the_latest_schema)
{
    auto database = create_session_database();
    drop_hibernation_candidate_schema(*database);
    TRY_OR_FAIL(database->execute_raw("ALTER TABLE Sessions DROP COLUMN tab_model_snapshot;"sv));
    TRY_OR_FAIL(database->execute_raw("UPDATE SchemaVersions SET version = 9 WHERE store = 'Sessions';"sv));
    EXPECT_EQ(TRY_OR_FAIL(SessionStore::migrate_schema(*database)), Database::MigrationOutcome::Success);
    EXPECT_EQ(TRY_OR_FAIL(database->schema_version("Sessions"sv)), Optional<u32> { 15u });
    EXPECT(TRY_OR_FAIL(database->table_exists("TabHibernationCandidates"sv)));
    EXPECT(!TRY_OR_FAIL(database->table_exists("PendingTabReleases"sv)));

    TRY_OR_FAIL(database->execute_raw("INSERT INTO Sessions (id, kind, closed_time, active_tab_index) VALUES (1, 0, 0, 0);"sv));
    EXPECT_EQ(select_i64(*database, "SELECT tab_model_snapshot IS NULL FROM Sessions WHERE id = 1;"_string), 1);
}

TEST_CASE(version_11_database_migrates_to_candidate_schema)
{
    auto database = create_session_database();
    drop_hibernation_candidate_schema(*database);
    create_legacy_pending_release_table(*database);
    MUST(database->execute_raw("UPDATE SchemaVersions SET version = 11 WHERE store = 'Sessions';"sv));

    EXPECT_EQ(MUST(SessionStore::migrate_schema(*database)), Database::MigrationOutcome::Success);
    EXPECT_EQ(MUST(database->schema_version("Sessions"sv)), Optional<u32> { 15u });
    EXPECT(TRY_OR_FAIL(database->table_exists("TabHibernationCandidates"sv)));
    EXPECT(!TRY_OR_FAIL(database->table_exists("PendingTabReleases"sv)));
}

TEST_CASE(version_11_pending_release_blocks_migration_before_schema_changes)
{
    auto database = create_session_database();
    drop_hibernation_candidate_schema(*database);
    create_legacy_pending_release_table(*database);
    MUST(database->execute_raw("UPDATE SchemaVersions SET version = 11 WHERE store = 'Sessions';"sv));

    constexpr SessionWindowId window = 801;
    constexpr SessionTabId tab = 901;
    constexpr i64 generation = 17;
    auto snapshot = MUST(make_release_snapshot(window, tab, parse_url("https://migrated-pending.example/"sv), TabLifecycle::Hibernating, generation).encode());
    MUST(database->execute_raw(ByteString::formatted("INSERT INTO Sessions (id, kind, closed_time, active_tab_index, tab_model_snapshot) VALUES (801, 0, 0, 0, '{}');", snapshot)));
    MUST(database->execute_raw("INSERT INTO SessionTabs (id, session_id, tab_ordinal, active_url, current_used_step_index, pinned) VALUES (901, 801, 0, 'https://migrated-pending.example/', 0, 0);"sv));
    MUST(database->execute_raw("INSERT INTO PendingTabReleases (operation_nonce, window_id, tab_id, host_generation) VALUES (2049, 801, 901, 17);"sv));

    EXPECT(SessionStore::migrate_schema(*database).is_error());
    EXPECT_EQ(MUST(database->schema_version("Sessions"sv)), Optional<u32> { 11u });
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM sqlite_master WHERE type = 'table' AND name = 'TabHibernationCandidates';"_string), 0);
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM PendingTabReleases WHERE operation_nonce = 2049 AND window_id = 801 AND tab_id = 901 AND host_generation = 17;"_string), 1);
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM SessionTabs WHERE id = 901 AND session_id = 801;"_string), 1);
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM Sessions WHERE id = 801 AND kind = 0;"_string), 1);

    EXPECT(SessionStore::create(*database).is_error());
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM PendingTabReleases WHERE operation_nonce = 2049 AND window_id = 801 AND tab_id = 901 AND host_generation = 17;"_string), 1);
}

TEST_CASE(malformed_legacy_pending_release_schema_blocks_migration)
{
    auto database = create_session_database();
    drop_hibernation_candidate_schema(*database);
    MUST(database->execute_raw("UPDATE SchemaVersions SET version = 10 WHERE store = 'Sessions';"sv));
    MUST(database->execute_raw("CREATE VIEW PendingTabReleases AS SELECT 1 AS operation_nonce;"sv));

    EXPECT(SessionStore::migrate_schema(*database).is_error());
    EXPECT_EQ(MUST(database->schema_version("Sessions"sv)), Optional<u32> { 10u });
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM sqlite_master WHERE type = 'view' AND name = 'PendingTabReleases';"_string), 1);
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM sqlite_master WHERE type = 'table' AND name = 'TabHibernationCandidates';"_string), 0);
}

TEST_CASE(current_sessions_schema_rejects_malformed_candidate_objects)
{
    auto database = create_session_database();
    MUST(database->execute_raw("DROP INDEX OneActiveHibernationCandidatePerWindow;"sv));
    MUST(database->execute_raw("CREATE UNIQUE INDEX OneActiveHibernationCandidatePerWindow ON TabHibernationCandidates(window_id);"sv));

    EXPECT(SessionStore::migrate_schema(*database).is_error());
    EXPECT_EQ(MUST(database->schema_version("Sessions"sv)), Optional<u32> { 15u });
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM sqlite_master WHERE type = 'index' AND name = 'OneActiveHibernationCandidatePerWindow' AND sql NOT LIKE '%WHERE phase IN (0, 2)%';"_string), 1);
}

TEST_CASE(current_sessions_schema_rejects_malformed_candidate_guard_trigger)
{
    auto database = create_session_database();
    MUST(database->execute_raw("DROP TRIGGER GuardHibernationCandidateTabDelete;"sv));
    MUST(database->execute_raw("CREATE TRIGGER GuardHibernationCandidateTabDelete BEFORE DELETE ON SessionTabs BEGIN SELECT 1; END;"sv));

    EXPECT(SessionStore::migrate_schema(*database).is_error());
    EXPECT_EQ(MUST(database->schema_version("Sessions"sv)), Optional<u32> { 15u });
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM sqlite_master WHERE type = 'trigger' AND name = 'GuardHibernationCandidateTabDelete' AND sql LIKE '%SELECT 1%';"_string), 1);
}

TEST_CASE(current_sessions_schema_rejects_a_missing_candidate_membership_guard)
{
    auto database = create_session_database();
    MUST(database->execute_raw("DROP TRIGGER GuardHibernationCandidateWindowTabUpdate;"sv));

    EXPECT(SessionStore::migrate_schema(*database).is_error());
    EXPECT_EQ(MUST(database->schema_version("Sessions"sv)), Optional<u32> { 15u });
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM TabHibernationCandidates;"_string), 0);
}

TEST_CASE(empty_exact_v14_candidate_schema_migrates_to_verified_v15)
{
    auto database = create_session_database();
    recreate_empty_v14_candidate_table(*database);

    EXPECT_EQ(MUST(database->schema_version("Sessions"sv)), Optional<u32> { 14u });
    EXPECT_EQ(MUST(SessionStore::migrate_schema(*database)), Database::MigrationOutcome::Success);
    EXPECT_EQ(MUST(database->schema_version("Sessions"sv)), Optional<u32> { 15u });
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM TabHibernationCandidates;"_string), 0);
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM HibernationCandidateEntries;"_string), 0);
}

TEST_CASE(populated_exact_v14_candidate_schema_refuses_lossy_identity_migration)
{
    auto database = create_session_database();
    SessionWindowId window = 0;
    SessionTabId tab = 0;
    {
        auto store = MUST(SessionStore::create(*database));
        window = MUST(store->window_opened());
        tab = open_tab(*store, window, "https://v14-candidate.example/"sv);
    }
    recreate_empty_v14_candidate_table(*database);
    MUST(database->execute_raw(ByteString::formatted("INSERT INTO TabHibernationCandidates (tab_id, window_id, source_generation, target_generation, operation_nonce, source_boot_id, source_pid, source_start_time_ticks, source_child_id, source_page_id, phase, storage_payload, storage_digest, history_current_used_step_index, pending_window_snapshot) VALUES ({}, {}, 3, 4, 9, 'legacy-boot-id', 4242, 100, 7, 99, 1, x'01', '{}', 0, NULL);", tab, window, "aaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaaa"_string)));

    EXPECT(SessionStore::migrate_schema(*database).is_error());
    EXPECT_EQ(MUST(database->schema_version("Sessions"sv)), Optional<u32> { 14u });
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT COUNT(*) FROM TabHibernationCandidates WHERE tab_id = {} AND window_id = {} AND operation_nonce = 9 AND source_boot_id = 'legacy-boot-id';", tab, window))), 1);
}

TEST_CASE(version_4_database_migrates_to_candidate_schema)
{
    auto database = create_session_database();
    TRY_OR_FAIL(database->execute_raw("INSERT INTO Sessions (id, kind, closed_time, active_tab_index) VALUES (1, 0, 0, 0);"sv));
    TRY_OR_FAIL(database->execute_raw("INSERT INTO SessionTabs (id, session_id, tab_ordinal, active_url, current_used_step_index) VALUES (2, 1, 0, 'https://a.example/', 0);"sv));
    rewind_sessions_schema_to_version_4(*database);

    EXPECT_EQ(TRY_OR_FAIL(SessionStore::migrate_schema(*database)), Database::MigrationOutcome::Success);
    EXPECT_EQ(TRY_OR_FAIL(database->schema_version("Sessions"sv)), Optional<u32> { 15u });
    EXPECT(TRY_OR_FAIL(database->table_exists("SessionUpgradeInsecureNavigations"sv)));
    EXPECT(TRY_OR_FAIL(database->table_exists("TabHibernationCandidates"sv)));
    EXPECT_EQ(select_i64(*database, "SELECT pinned FROM SessionTabs WHERE id = 2;"_string), 0);
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM Sessions WHERE id = 1 AND width IS NULL;"_string), 1);
    EXPECT_EQ(select_i64(*database, "SELECT maximized FROM Sessions WHERE id = 1;"_string), 0);
}

TEST_CASE(deleting_a_session_cascades_through_its_tabs)
{
    auto database = create_session_database();

    TRY_OR_FAIL(database->execute_raw("INSERT INTO Sessions (id, kind, closed_time, active_tab_index) VALUES (1, 0, 0, 0);"sv));
    TRY_OR_FAIL(database->execute_raw("INSERT INTO SessionTabs (id, session_id, tab_ordinal, active_url, current_used_step_index) VALUES (2, 1, 0, 'https://a.example/', 0);"sv));
    TRY_OR_FAIL(database->execute_raw("INSERT INTO SessionUsedSteps (tab_id, step_ordinal, step) VALUES (2, 0, 0);"sv));

    TRY_OR_FAIL(database->execute_raw("DELETE FROM Sessions WHERE id = 1;"sv));

    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM SessionTabs;"_string), 0);
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM SessionUsedSteps;"_string), 0);
}

TEST_CASE(duplicate_snapshot_row_ordinals_are_rejected)
{
    auto database = create_session_database();

    TRY_OR_FAIL(database->execute_raw("INSERT INTO Sessions (id, kind, closed_time, active_tab_index) VALUES (1, 0, 0, 0);"sv));
    TRY_OR_FAIL(database->execute_raw("INSERT INTO SessionTabs (id, session_id, tab_ordinal, active_url, current_used_step_index) VALUES (2, 1, 0, 'https://a.example/', 0);"sv));
    TRY_OR_FAIL(database->execute_raw("INSERT INTO SessionUsedSteps (tab_id, step_ordinal, step) VALUES (2, 0, 0);"sv));

    EXPECT(database->execute_raw("INSERT INTO SessionUsedSteps (tab_id, step_ordinal, step) VALUES (2, 0, 1);"sv).is_error());
}

TEST_CASE(newer_sessions_schema_reports_database_too_new)
{
    auto database = TRY_OR_FAIL(Database::Database::create_memory_backed());

    TRY_OR_FAIL(database->execute_raw("CREATE TABLE SchemaVersions (store TEXT PRIMARY KEY, version INTEGER NOT NULL);"sv));
    TRY_OR_FAIL(database->execute_raw("INSERT INTO SchemaVersions (store, version) VALUES ('Sessions', 99);"sv));

    EXPECT_EQ(TRY_OR_FAIL(WebView::SessionStore::migrate_schema(*database)), Database::MigrationOutcome::DatabaseTooNew);
    EXPECT_EQ(TRY_OR_FAIL(WebView::SessionStore::migrate_schema(*database, Database::MigrationMode::CheckOnly)), Database::MigrationOutcome::DatabaseTooNew);
}

TEST_CASE(version_4_database_migrates_to_the_latest_schema)
{
    auto database = create_session_database();
    TRY_OR_FAIL(database->execute_raw("INSERT INTO Sessions (id, kind, closed_time, active_tab_index) VALUES (1, 0, 0, 0);"sv));
    TRY_OR_FAIL(database->execute_raw("INSERT INTO SessionTabs (id, session_id, tab_ordinal, active_url, current_used_step_index) VALUES (2, 1, 0, 'https://a.example/', 0);"sv));
    rewind_sessions_schema_to_version_4(*database);

    EXPECT_EQ(TRY_OR_FAIL(SessionStore::migrate_schema(*database)), Database::MigrationOutcome::Success);
    EXPECT_EQ(TRY_OR_FAIL(database->schema_version("Sessions"sv)), Optional<u32> { 15u });
    EXPECT(TRY_OR_FAIL(database->table_exists("SessionUpgradeInsecureNavigations"sv)));
    EXPECT_EQ(select_i64(*database, "SELECT pinned FROM SessionTabs WHERE id = 2;"_string), 0);
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM Sessions WHERE id = 1 AND width IS NULL;"_string), 1);
    EXPECT_EQ(select_i64(*database, "SELECT maximized FROM Sessions WHERE id = 1;"_string), 0);
}

TEST_CASE(tab_model_snapshot_survives_database_store_reopen)
{
    auto database_directory = ByteString::formatted(
        "{}/ladybird-session-store-snapshot-test-{}",
        Core::StandardPaths::tempfile_directory(),
        generate_random_uuid());
    MUST(Core::Directory::create(database_directory, Core::Directory::CreateDirectories::Yes));
    auto cleanup = ScopeGuard([&] {
        MUST(FileSystem::remove(database_directory, FileSystem::RecursionMode::Allowed));
    });
    SessionWindowId window_id = 0;
    String encoded_snapshot;
    {
        auto database = MUST(Database::Database::create(database_directory, "Sessions"sv, { .foreign_keys = Database::Database::ForeignKeys::Yes }));
        MUST(SessionStore::migrate_schema(*database));
        auto store = MUST(SessionStore::create(*database));
        window_id = MUST(store->window_opened());
        auto tab_id = open_tab(*store, window_id, "https://current.example/"sv);
        encoded_snapshot = make_tab_model_json(window_id, { tab_id });
        MUST(store->save_tab_model_snapshot(window_id, encoded_snapshot));
        auto url_statement = MUST(database->prepare_statement(MUST(String::formatted("SELECT active_url FROM SessionTabs WHERE id = {};", tab_id))));
        String active_url;
        database->execute_statement(url_statement, [&](auto statement_id) -> ErrorOr<void> {
            active_url = database->result_column<String>(statement_id, 0);
            return {};
        });
        EXPECT_EQ(active_url, "https://current.example/"_string);
    }

    {
        auto database = MUST(Database::Database::create(database_directory, "Sessions"sv, { .foreign_keys = Database::Database::ForeignKeys::Yes }));
        MUST(SessionStore::migrate_schema(*database));
        auto reopened_store = MUST(SessionStore::create(*database));
        auto loaded = MUST(reopened_store->load_tab_model_snapshot(window_id));
        EXPECT(loaded.has_value());
        EXPECT_EQ(loaded.value(), encoded_snapshot);
    }
}

TEST_CASE(bulk_tab_append_persists_three_thousand_leaves_and_reopens_topology)
{
    auto database = create_session_database();
    SessionWindowId window = 0;
    {
        auto store = MUST(SessionStore::create(*database));
        window = MUST(store->window_opened());
        Vector<URL::URL> urls;
        urls.ensure_capacity(3000);
        for (size_t i = 0; i < 3000; ++i)
            urls.append(parse_url("https://bulk.example/duplicate"sv));

        auto ids = MUST(store->append_tabs_with_model_snapshot(window, urls, [&](ReadonlySpan<SessionTabId> new_ids) {
            Vector<SessionTabId> no_existing_ids;
            Vector<URL::URL> no_existing_urls;
            Vector<bool> no_existing_pins;
            Optional<SessionTabId> no_selection;
            Optional<SessionTabId> no_active;
            return make_append_tab_model_snapshot(window, no_existing_ids, no_existing_urls, no_existing_pins, no_selection, no_active, new_ids, urls, StackId { 500 });
        }));
        EXPECT_EQ(ids.size(), 3000uz);
        EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT COUNT(*) FROM SessionTabs WHERE session_id = {};", window))), 3000);
        EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT active_tab_index FROM Sessions WHERE id = {};", window))), 0);
        auto serialized = MUST(store->load_tab_model_snapshot(window));
        ASSERT(serialized.has_value());
        auto restored = MUST(MUST(TabModelSnapshot::decode(serialized->bytes_as_string_view())).restore());
        EXPECT_EQ(restored.tab_count(), 3000uz);
        EXPECT_EQ(restored.descendant_count({ 500 }), 3000uz);
        EXPECT(!restored.selected_tab(window).has_value());
        EXPECT(!restored.active_tab(window).has_value());
    }

    auto reopened_store = MUST(SessionStore::create(*database));
    auto reopened_snapshot = MUST(reopened_store->load_tab_model_snapshot(window));
    ASSERT(reopened_snapshot.has_value());
    auto reopened_model = MUST(MUST(TabModelSnapshot::decode(reopened_snapshot->bytes_as_string_view())).restore());
    EXPECT_EQ(reopened_model.tab_count(), 3000uz);
    EXPECT_EQ(reopened_model.descendant_count({ 500 }), 3000uz);
}

TEST_CASE(typed_bulk_tab_append_shares_validation_reentry_and_transaction_guards)
{
    auto database = create_session_database();
    auto store = MUST(SessionStore::create(*database));
    auto window = MUST(store->window_opened());
    auto first = open_tab(*store, window, "https://typed-first.example/"sv);
    auto second = open_tab(*store, window, "https://typed-second.example/"sv);
    MUST(store->tab_pinned_changed(first, true));
    store->active_tab_changed(first);
    Vector<SessionTabId> existing_ids { first, second };
    Vector<URL::URL> existing_urls { parse_url("https://typed-first.example/"sv), parse_url("https://typed-second.example/"sv) };
    Vector<bool> existing_pins { true, false };
    Optional<SessionTabId> selected { second };
    Optional<SessionTabId> active { first };
    TabModel existing_model;
    Vector<TabModelRecord> existing_records {
        { .id = first, .window_id = window, .title = MUST(String::formatted("Existing {}", first)), .url = existing_urls[0], .pinned = true },
        { .id = second, .window_id = window, .title = MUST(String::formatted("Existing {}", second)), .url = existing_urls[1] },
    };
    MUST(existing_model.insert_tabs(move(existing_records)));
    MUST(existing_model.restore_window_state(window, selected, active));
    auto initial_model_snapshot = MUST(TabModelSnapshot::capture(existing_model, window));
    MUST(store->save_tab_model_snapshot(window, initial_model_snapshot));
    auto baseline = MUST(store->load_tab_model_snapshot(window));
    ASSERT(baseline.has_value());

    Vector<URL::URL> new_urls { parse_url("https://typed-new-a.example/"sv), parse_url("https://typed-new-b.example/"sv) };
    auto make_valid = [&](ReadonlySpan<SessionTabId> new_ids) {
        return make_append_tab_model_snapshot_typed(window, existing_ids, existing_urls, existing_pins, selected, active, new_ids, new_urls, StackId { 760 });
    };

    MUST(database->execute_raw("CREATE TRIGGER FailTypedMidBatch BEFORE INSERT ON SessionTabs WHEN NEW.tab_ordinal = 3 BEGIN SELECT RAISE(ABORT, 'typed append failure'); END;"sv));
    auto failed_transaction = store->append_tabs_with_typed_model_snapshot(window, new_urls, [&](ReadonlySpan<SessionTabId> new_ids, Optional<TabModelSnapshot const&>) -> ErrorOr<TabModelSnapshot> { return make_valid(new_ids); });
    EXPECT(failed_transaction.is_error());
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT COUNT(*) FROM SessionTabs WHERE session_id = {};", window))), 2);
    EXPECT_EQ(MUST(store->load_tab_model_snapshot(window)).value(), baseline.value());
    MUST(database->execute_raw("DROP TRIGGER FailTypedMidBatch;"sv));

    auto rejected_shape = store->append_tabs_with_typed_model_snapshot(window, new_urls, [&](ReadonlySpan<SessionTabId> new_ids, Optional<TabModelSnapshot const&>) -> ErrorOr<TabModelSnapshot> {
        auto snapshot = TRY(make_valid(new_ids));
        snapshot.tabs[2].record.lifecycle = TabLifecycle::Live;
        return snapshot;
    });
    EXPECT(rejected_shape.is_error());
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT COUNT(*) FROM SessionTabs WHERE session_id = {};", window))), 2);
    EXPECT_EQ(MUST(store->load_tab_model_snapshot(window)).value(), baseline.value());

    auto rejected_membership = store->append_tabs_with_typed_model_snapshot(window, new_urls, [&](ReadonlySpan<SessionTabId> new_ids, Optional<TabModelSnapshot const&>) -> ErrorOr<TabModelSnapshot> {
        auto snapshot = TRY(make_valid(new_ids));
        constexpr SessionTabId missing_tab_id = 999999;
        snapshot.tabs[2].record.id = missing_tab_id;
        snapshot.stacks[0].children[0] = ModelItemId::tab(missing_tab_id);
        return snapshot;
    });
    EXPECT(rejected_membership.is_error());
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT COUNT(*) FROM SessionTabs WHERE session_id = {};", window))), 2);
    EXPECT_EQ(MUST(store->load_tab_model_snapshot(window)).value(), baseline.value());

    auto rejected_order = store->append_tabs_with_typed_model_snapshot(window, new_urls, [&](ReadonlySpan<SessionTabId> new_ids, Optional<TabModelSnapshot const&>) -> ErrorOr<TabModelSnapshot> {
        auto snapshot = TRY(make_valid(new_ids));
        snapshot.stacks[0].children[0] = ModelItemId::tab(new_ids[1]);
        snapshot.stacks[0].children[1] = ModelItemId::tab(new_ids[0]);
        return snapshot;
    });
    EXPECT(rejected_order.is_error());
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT COUNT(*) FROM SessionTabs WHERE session_id = {};", window))), 2);
    EXPECT_EQ(MUST(store->load_tab_model_snapshot(window)).value(), baseline.value());

    bool received_exact_previous_snapshot = false;
    bool reentrant_snapshot_write_was_rejected = false;
    bool borrowed_snapshot_stayed_unchanged = false;
    auto reentrant = store->append_tabs_with_typed_model_snapshot(window, new_urls, [&](ReadonlySpan<SessionTabId> new_ids, Optional<TabModelSnapshot const&> previous_snapshot) -> ErrorOr<TabModelSnapshot> {
        if (!previous_snapshot.has_value())
            return Error::from_string_literal("Expected the validated previous tab model snapshot");
        auto const& borrowed_snapshot = previous_snapshot.value();
        auto before = TRY(borrowed_snapshot.encode());
        received_exact_previous_snapshot = borrowed_snapshot.window_id == window && before == baseline.value();

        auto changed_snapshot = borrowed_snapshot;
        changed_snapshot.selected_tab = first;
        reentrant_snapshot_write_was_rejected = store->save_tab_model_snapshot(window, changed_snapshot).is_error();
        borrowed_snapshot_stayed_unchanged = TRY(borrowed_snapshot.encode()) == before;
        store->active_tab_changed(first);
        return make_valid(new_ids);
    });
    EXPECT(reentrant.is_error());
    EXPECT(received_exact_previous_snapshot);
    EXPECT(reentrant_snapshot_write_was_rejected);
    EXPECT(borrowed_snapshot_stayed_unchanged);
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT COUNT(*) FROM SessionTabs WHERE session_id = {};", window))), 2);
    EXPECT_EQ(MUST(store->load_tab_model_snapshot(window)).value(), baseline.value());

    auto committed = MUST(store->append_tabs_with_typed_model_snapshot(window, new_urls, [&](ReadonlySpan<SessionTabId> new_ids, Optional<TabModelSnapshot const&>) -> ErrorOr<TabModelSnapshot> { return make_valid(new_ids); }));
    EXPECT_EQ(committed.size(), 2uz);
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT COUNT(*) FROM SessionTabs WHERE session_id = {};", window))), 4);
    auto saved = MUST(store->load_tab_model_snapshot(window));
    ASSERT(saved.has_value());
    auto restored = MUST(MUST(TabModelSnapshot::decode(saved->bytes_as_string_view())).restore());
    EXPECT_EQ(restored.children(window).last(), ModelItemId::stack(StackId { 760 }));
    auto imported_children = restored.children(window, StackId { 760 });
    ASSERT(imported_children.size() == 2uz);
    EXPECT_EQ(imported_children[0], ModelItemId::tab(committed[0]));
    EXPECT_EQ(imported_children[1], ModelItemId::tab(committed[1]));
    EXPECT_EQ(restored.selected_tab(window), selected);
    EXPECT_EQ(restored.active_tab(window), active);
    EXPECT(restored.tab(first)->pinned);
}

TEST_CASE(typed_append_reuses_only_the_exact_persisted_snapshot)
{
    auto database = create_session_database();
    SessionWindowId window { 0 };
    String fourth_serialized;
    {
        auto store = MUST(SessionStore::create(*database));
        window = MUST(store->window_opened());
        auto first = open_tab(*store, window, "https://append-cache.example/first"sv);
        store->active_tab_changed(first);

        Vector<SessionTabId> existing_ids { first };
        Vector<URL::URL> existing_urls { parse_url("https://append-cache.example/first"sv) };
        Vector<bool> existing_pins { false };
        auto selected = Optional<SessionTabId> { first };
        auto active = Optional<SessionTabId> { first };
        auto empty_snapshot = MUST(make_append_tab_model_snapshot_typed(window, existing_ids, existing_urls, existing_pins, selected, active, {}, {}, StackId { 790 }));
        MUST(store->save_tab_model_snapshot(window, empty_snapshot));
        auto initial_serialized = MUST(store->load_tab_model_snapshot(window)).value();

        Vector<URL::URL> first_batch { parse_url("https://append-cache.example/a"sv) };
        auto first_ids = MUST(store->append_tabs_with_typed_model_snapshot(window, first_batch, [&](ReadonlySpan<SessionTabId> new_ids, Optional<TabModelSnapshot const&> previous) -> ErrorOr<TabModelSnapshot> {
            if (!previous.has_value() || TRY(previous->encode()) != initial_serialized)
                return Error::from_string_literal("First append did not receive its exact stored preimage");
            return make_append_tab_model_snapshot_typed(window, existing_ids, existing_urls, existing_pins, selected, active, new_ids, first_batch, StackId { 791 });
        }));
        ASSERT(first_ids.size() == 1uz);
        auto first_serialized = MUST(store->load_tab_model_snapshot(window)).value();

        existing_ids.append(first_ids[0]);
        existing_urls.append(first_batch[0]);
        existing_pins.append(false);
        Vector<URL::URL> second_batch { parse_url("https://append-cache.example/b"sv) };
        bool failed_builder_received_exact_preimage = false;
        auto failed_builder = store->append_tabs_with_typed_model_snapshot(window, second_batch, [&](ReadonlySpan<SessionTabId>, Optional<TabModelSnapshot const&> previous) -> ErrorOr<TabModelSnapshot> {
            failed_builder_received_exact_preimage = previous.has_value() && TRY(previous->encode()) == first_serialized;
            return Error::from_string_literal("Intentional builder failure");
        });
        EXPECT(failed_builder.is_error());
        EXPECT(failed_builder_received_exact_preimage);

        MUST(database->execute_raw("CREATE TRIGGER FailAppendCacheRetry BEFORE INSERT ON SessionTabs WHEN NEW.tab_ordinal = 2 BEGIN SELECT RAISE(ABORT, 'append cache retry failure'); END;"sv));
        bool failed_transaction_received_exact_preimage = false;
        auto failed_transaction = store->append_tabs_with_typed_model_snapshot(window, second_batch, [&](ReadonlySpan<SessionTabId> new_ids, Optional<TabModelSnapshot const&> previous) -> ErrorOr<TabModelSnapshot> {
            failed_transaction_received_exact_preimage = previous.has_value() && TRY(previous->encode()) == first_serialized;
            return make_append_tab_model_snapshot_typed(window, existing_ids, existing_urls, existing_pins, selected, active, new_ids, second_batch, StackId { 792 });
        });
        EXPECT(failed_transaction.is_error());
        EXPECT(failed_transaction_received_exact_preimage);
        EXPECT_EQ(MUST(store->load_tab_model_snapshot(window)).value(), first_serialized);
        MUST(database->execute_raw("DROP TRIGGER FailAppendCacheRetry;"sv));

        bool retry_received_exact_preimage = false;
        auto second_ids = MUST(store->append_tabs_with_typed_model_snapshot(window, second_batch, [&](ReadonlySpan<SessionTabId> new_ids, Optional<TabModelSnapshot const&> previous) -> ErrorOr<TabModelSnapshot> {
            retry_received_exact_preimage = previous.has_value() && TRY(previous->encode()) == first_serialized;
            return make_append_tab_model_snapshot_typed(window, existing_ids, existing_urls, existing_pins, selected, active, new_ids, second_batch, StackId { 792 });
        }));
        ASSERT(second_ids.size() == 1uz);
        EXPECT(retry_received_exact_preimage);

        existing_ids.append(second_ids[0]);
        existing_urls.append(second_batch[0]);
        existing_pins.append(false);
        auto second_serialized = MUST(store->load_tab_model_snapshot(window)).value();
        auto changed_topology = MUST(TabModelSnapshot::decode(second_serialized.bytes_as_string_view()));
        changed_topology.selected_tab = Optional<SessionTabId> { first_ids[0] };
        MUST(store->save_tab_model_snapshot(window, changed_topology));
        auto changed_serialized = MUST(store->load_tab_model_snapshot(window)).value();
        Vector<URL::URL> third_batch { parse_url("https://append-cache.example/c"sv) };
        bool changed_bytes_were_decoded = false;
        auto third_ids = MUST(store->append_tabs_with_typed_model_snapshot(window, third_batch, [&](ReadonlySpan<SessionTabId> new_ids, Optional<TabModelSnapshot const&> previous) -> ErrorOr<TabModelSnapshot> {
            changed_bytes_were_decoded = previous.has_value() && TRY(previous->encode()) == changed_serialized && previous->selected_tab == Optional<SessionTabId> { first_ids[0] };
            return make_append_tab_model_snapshot_typed(window, existing_ids, existing_urls, existing_pins, Optional<SessionTabId> { first_ids[0] }, active, new_ids, third_batch, StackId { 793 });
        }));
        ASSERT(third_ids.size() == 1uz);
        EXPECT(changed_bytes_were_decoded);
        auto third_serialized = MUST(store->load_tab_model_snapshot(window)).value();

        auto other_window = MUST(store->window_opened());
        auto other_first = open_tab(*store, other_window, "https://append-cache.example/other"sv);
        store->active_tab_changed(other_first);
        Vector<SessionTabId> other_ids { other_first };
        Vector<URL::URL> other_urls { parse_url("https://append-cache.example/other"sv) };
        Vector<bool> other_pins { false };
        auto other_selected = Optional<SessionTabId> { other_first };
        auto other_baseline = MUST(make_append_tab_model_snapshot_typed(other_window, other_ids, other_urls, other_pins, other_selected, other_selected, {}, {}, StackId { 794 }));
        MUST(store->save_tab_model_snapshot(other_window, other_baseline));
        auto other_serialized = MUST(store->load_tab_model_snapshot(other_window)).value();
        Vector<URL::URL> other_batch { parse_url("https://append-cache.example/other-new"sv) };
        bool distinct_window_preimage = false;
        auto other_inserted = MUST(store->append_tabs_with_typed_model_snapshot(other_window, other_batch, [&](ReadonlySpan<SessionTabId> new_ids, Optional<TabModelSnapshot const&> previous) -> ErrorOr<TabModelSnapshot> {
            distinct_window_preimage = previous.has_value() && previous->window_id == other_window && TRY(previous->encode()) == other_serialized;
            return make_append_tab_model_snapshot_typed(other_window, other_ids, other_urls, other_pins, other_selected, other_selected, new_ids, other_batch, StackId { 795 });
        }));
        ASSERT(other_inserted.size() == 1uz);
        EXPECT(distinct_window_preimage);

        Vector<URL::URL> fourth_batch { parse_url("https://append-cache.example/d"sv) };
        bool switched_back_to_exact_window_preimage = false;
        auto fourth_ids = MUST(store->append_tabs_with_typed_model_snapshot(window, fourth_batch, [&](ReadonlySpan<SessionTabId> new_ids, Optional<TabModelSnapshot const&> previous) -> ErrorOr<TabModelSnapshot> {
            switched_back_to_exact_window_preimage = previous.has_value() && previous->window_id == window && TRY(previous->encode()) == third_serialized;
            existing_ids.append(third_ids[0]);
            existing_urls.append(third_batch[0]);
            existing_pins.append(false);
            return make_append_tab_model_snapshot_typed(window, existing_ids, existing_urls, existing_pins, Optional<SessionTabId> { first_ids[0] }, active, new_ids, fourth_batch, StackId { 796 });
        }));
        ASSERT(fourth_ids.size() == 1uz);
        EXPECT(switched_back_to_exact_window_preimage);

        auto serialized_after_fourth = MUST(store->load_tab_model_snapshot(window)).value();
        MUST(database->execute_raw(ByteString::formatted("UPDATE Sessions SET tab_model_snapshot = 'not-json' WHERE id = {};"sv, window)));
        bool malformed_snapshot_reached_builder = false;
        Vector<URL::URL> fifth_batch { parse_url("https://append-cache.example/e"sv) };
        auto malformed_preimage = store->append_tabs_with_typed_model_snapshot(window, fifth_batch, [&](ReadonlySpan<SessionTabId>, Optional<TabModelSnapshot const&>) -> ErrorOr<TabModelSnapshot> {
            malformed_snapshot_reached_builder = true;
            return Error::from_string_literal("Builder must not run for malformed stored bytes");
        });
        EXPECT(malformed_preimage.is_error());
        EXPECT(!malformed_snapshot_reached_builder);

        auto valid_fourth = MUST(TabModelSnapshot::decode(serialized_after_fourth.bytes_as_string_view()));
        MUST(store->save_tab_model_snapshot(window, valid_fourth));
        fourth_serialized = MUST(store->load_tab_model_snapshot(window)).value();
    }

    auto reopened_store = MUST(SessionStore::create(*database, SessionLaunchPolicy::Everything));
    EXPECT_EQ(MUST(reopened_store->load_tab_model_snapshot(window)).value(), fourth_serialized);
    auto launch_plan = reopened_store->take_launch_plan();
    RestoredSessionWindow const* restored_window = nullptr;
    for (auto const& candidate : launch_plan) {
        if (candidate.window_id == window) {
            restored_window = &candidate;
            break;
        }
    }
    ASSERT(restored_window);
    Vector<SessionTabId> reopened_existing_ids;
    Vector<URL::URL> reopened_existing_urls;
    Vector<bool> reopened_existing_pins;
    for (auto const& tab : restored_window->tabs) {
        reopened_existing_ids.append(tab.tab_id);
        reopened_existing_urls.append(tab.url);
        reopened_existing_pins.append(tab.pinned);
    }
    auto reopened_previous = MUST(TabModelSnapshot::decode(fourth_serialized.bytes_as_string_view()));
    Vector<URL::URL> reopened_batch { parse_url("https://append-cache.example/reopened"sv) };
    bool reopened_builder_received_exact_preimage = false;
    auto reopened_inserted = MUST(reopened_store->append_tabs_with_typed_model_snapshot(window, reopened_batch, [&](ReadonlySpan<SessionTabId> new_ids, Optional<TabModelSnapshot const&> previous) -> ErrorOr<TabModelSnapshot> {
        reopened_builder_received_exact_preimage = previous.has_value() && TRY(previous->encode()) == fourth_serialized;
        return make_append_tab_model_snapshot_typed(window, reopened_existing_ids, reopened_existing_urls, reopened_existing_pins,
            reopened_previous.selected_tab, reopened_previous.active_tab, new_ids, reopened_batch, StackId { 797 });
    }));
    ASSERT(reopened_inserted.size() == 1uz);
    EXPECT(reopened_builder_received_exact_preimage);
    auto reopened_after_append = MUST(reopened_store->load_tab_model_snapshot(window));
    ASSERT(reopened_after_append.has_value());
    EXPECT_EQ(MUST(TabModelSnapshot::decode(reopened_after_append->bytes_as_string_view())).tabs.size(), reopened_existing_ids.size() + 1uz);
}

TEST_CASE(typed_tab_append_builder_receives_an_explicitly_missing_preimage)
{
    auto database = create_session_database();
    auto store = MUST(SessionStore::create(*database));
    auto window = MUST(store->window_opened());
    auto existing_url = parse_url("https://typed-no-preimage.example/existing"sv);
    auto existing_id = open_tab(*store, window, existing_url.serialize());
    store->active_tab_changed(existing_id);
    Vector<SessionTabId> existing_ids { existing_id };
    Vector<URL::URL> existing_urls { existing_url };
    Vector<bool> existing_pins { false };
    auto new_url = parse_url("https://typed-no-preimage.example/new"sv);
    Vector<URL::URL> new_urls { new_url };
    bool observed_missing_preimage = false;

    auto inserted = MUST(store->append_tabs_with_typed_model_snapshot(window, new_urls, [&](ReadonlySpan<SessionTabId> new_ids, Optional<TabModelSnapshot const&> previous_snapshot) -> ErrorOr<TabModelSnapshot> {
        observed_missing_preimage = !previous_snapshot.has_value();
        if (!observed_missing_preimage)
            return Error::from_string_literal("Expected no previous tab model snapshot");
        return make_append_tab_model_snapshot_typed(window, existing_ids, existing_urls, existing_pins, existing_id, existing_id, new_ids, new_urls, StackId { 761 });
    }));
    EXPECT(observed_missing_preimage);
    ASSERT(inserted.size() == 1uz);
    auto serialized = MUST(store->load_tab_model_snapshot(window));
    ASSERT(serialized.has_value());
    auto restored = MUST(MUST(TabModelSnapshot::decode(serialized->bytes_as_string_view())).restore());
    EXPECT_EQ(restored.children(window).last(), ModelItemId::stack(StackId { 761 }));
}

TEST_CASE(tab_append_validates_persisted_prefix_and_skips_redundant_placement_updates)
{
    auto database = create_session_database();
    auto store = MUST(SessionStore::create(*database));
    auto window = MUST(store->window_opened());
    auto first = open_tab(*store, window, "https://append-prefix-first.example/"sv);
    auto second = open_tab(*store, window, "https://append-prefix-second.example/"sv);
    MUST(store->tab_pinned_changed(first, true));
    store->active_tab_changed(first);
    Vector<SessionTabId> existing_ids { first, second };
    Vector<URL::URL> existing_urls { parse_url("https://append-prefix-first.example/"sv), parse_url("https://append-prefix-second.example/"sv) };
    Vector<bool> existing_pins { true, false };
    auto baseline = MUST(make_append_tab_model_snapshot(window, existing_ids, existing_urls, existing_pins, second, first, {}, {}, StackId { 782 }));
    MUST(store->save_tab_model_snapshot(window, baseline));
    auto new_url = parse_url("https://append-prefix-new.example/"sv);
    Vector<URL::URL> new_urls { new_url };
    auto append = [&] {
        return store->append_tabs_with_typed_model_snapshot(window, new_urls, [&](ReadonlySpan<SessionTabId> new_ids, Optional<TabModelSnapshot const&>) -> ErrorOr<TabModelSnapshot> {
            return make_append_tab_model_snapshot_typed(window, existing_ids, existing_urls, existing_pins, second, first, new_ids, new_urls, StackId { 782 });
        });
    };
    auto execute_formatted_sql = [&](String sql) { MUST(database->execute_raw(sql.bytes_as_string_view())); };
    auto expect_stale_preimage_rejected = [&](i64 expected_row_count) {
        EXPECT(append().is_error());
        EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT COUNT(*) FROM SessionTabs WHERE session_id = {};"sv, window))), expected_row_count);
        EXPECT_EQ(MUST(store->load_tab_model_snapshot(window)).value(), baseline);
    };

    // An out-of-band pin mutation is not masked by the saved snapshot or in-memory model.
    execute_formatted_sql(MUST(String::formatted("UPDATE SessionTabs SET pinned = 0 WHERE id = {};"sv, first)));
    expect_stale_preimage_rejected(2);
    execute_formatted_sql(MUST(String::formatted("UPDATE SessionTabs SET pinned = 1 WHERE id = {};"sv, first)));

    // A unique but gapped ordinal is still a stale persisted prefix.
    execute_formatted_sql(MUST(String::formatted("UPDATE SessionTabs SET tab_ordinal = 4 WHERE id = {};"sv, second)));
    expect_stale_preimage_rejected(2);
    execute_formatted_sql(MUST(String::formatted("UPDATE SessionTabs SET tab_ordinal = 1 WHERE id = {};"sv, second)));

    // Missing and extra rows both fail closed before publication.
    execute_formatted_sql(MUST(String::formatted("DELETE FROM SessionTabs WHERE id = {};"sv, second)));
    expect_stale_preimage_rejected(1);
    auto restore_second_sql = MUST(String::formatted("INSERT INTO SessionTabs (id, session_id, tab_ordinal, active_url, current_used_step_index, pinned) VALUES ({}, {}, 1, 'https://append-prefix-second.example/', 0, 0);"sv, second, window));
    MUST(database->execute_raw(restore_second_sql.bytes_as_string_view()));
    auto extra_row_sql = MUST(String::formatted("INSERT INTO SessionTabs (id, session_id, tab_ordinal, active_url, current_used_step_index, pinned) VALUES (1000000, {}, 2, 'https://append-prefix-extra.example/', 0, 0);"sv, window));
    MUST(database->execute_raw(extra_row_sql.bytes_as_string_view()));
    expect_stale_preimage_rejected(3);
    MUST(database->execute_raw("DELETE FROM SessionTabs WHERE id = 1000000;"sv));

    MUST(database->execute_raw("CREATE TABLE AppendPlacementUpdateCounter (count INTEGER NOT NULL); INSERT INTO AppendPlacementUpdateCounter VALUES (0);"sv));
    MUST(database->execute_raw("CREATE TRIGGER CountAppendPlacementUpdates AFTER UPDATE OF session_id, tab_ordinal, pinned ON SessionTabs BEGIN UPDATE AppendPlacementUpdateCounter SET count = count + 1; END;"sv));
    auto inserted = MUST(append());
    ASSERT(inserted.size() == 1uz);
    EXPECT_EQ(select_i64(*database, "SELECT count FROM AppendPlacementUpdateCounter;"_string), 0);
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT tab_ordinal FROM SessionTabs WHERE id = {};"sv, first))), 0);
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT tab_ordinal FROM SessionTabs WHERE id = {};"sv, second))), 1);
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT tab_ordinal FROM SessionTabs WHERE id = {};"sv, inserted[0]))), 2);
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT pinned FROM SessionTabs WHERE id = {};"sv, first))), 1);

    // The optimized append path does not change ordinary dirty-order persistence.
    store->tab_order_changed({ .window_id = window, .ordered_tabs = { inserted[0], second, first } });
    store->flush_dirty_state();
    EXPECT_EQ(select_i64(*database, "SELECT count FROM AppendPlacementUpdateCounter;"_string), 3);
}

TEST_CASE(tab_append_refuses_a_window_with_an_unresolved_tab_close)
{
    auto database = create_session_database();
    auto store = MUST(SessionStore::create(*database));
    auto window = MUST(store->window_opened());
    auto first = open_tab(*store, window, "https://append-pending-close-first.example/"sv);
    auto closing = open_tab(*store, window, "https://append-pending-close-second.example/"sv);
    store->active_tab_changed(first);
    auto baseline = MUST(make_append_tab_model_snapshot(window,
        { first, closing },
        { parse_url("https://append-pending-close-first.example/"sv), parse_url("https://append-pending-close-second.example/"sv) },
        { false, false }, first, first, {}, {}, StackId { 784 }));
    MUST(store->save_tab_model_snapshot(window, baseline));
    auto fail_close_trigger_sql = MUST(String::formatted("CREATE TRIGGER FailPendingAppendClose BEFORE UPDATE OF session_id ON SessionTabs WHEN OLD.id = {} AND NEW.session_id != OLD.session_id BEGIN SELECT RAISE(ABORT, 'pending close injected failure'); END;"sv, closing));
    MUST(database->execute_raw(fail_close_trigger_sql.bytes_as_string_view()));
    EXPECT(store->tab_closed({ .tab_id = closing, .closed_at = UnixDateTime::now() }).is_error());

    Vector<SessionTabId> existing_ids { first };
    Vector<URL::URL> existing_urls { parse_url("https://append-pending-close-first.example/"sv) };
    Vector<bool> existing_pins { false };
    Vector<URL::URL> new_urls { parse_url("https://append-pending-close-new.example/"sv) };
    auto append = [&] {
        return store->append_tabs_with_typed_model_snapshot(window, new_urls, [&](ReadonlySpan<SessionTabId> new_ids, Optional<TabModelSnapshot const&>) -> ErrorOr<TabModelSnapshot> {
            return make_append_tab_model_snapshot_typed(window, existing_ids, existing_urls, existing_pins, first, first, new_ids, new_urls, StackId { 784 });
        });
    };
    EXPECT(append().is_error());
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT COUNT(*) FROM SessionTabs WHERE session_id = {};"sv, window))), 2);
    EXPECT_EQ(MUST(store->load_tab_model_snapshot(window)).value(), baseline);

    MUST(database->execute_raw("DROP TRIGGER FailPendingAppendClose;"sv));
    store->flush_dirty_state();
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT COUNT(*) FROM SessionTabs WHERE session_id = {};"sv, window))), 1);
    auto current_snapshot = MUST(make_append_tab_model_snapshot(window, existing_ids, existing_urls, existing_pins, first, first, {}, {}, StackId { 784 }));
    MUST(store->save_tab_model_snapshot(window, current_snapshot));
    auto inserted = MUST(append());
    EXPECT_EQ(inserted.size(), 1uz);
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT COUNT(*) FROM SessionTabs WHERE session_id = {};"sv, window))), 2);
}

TEST_CASE(bulk_tab_append_database_failures_roll_back_rows_order_and_snapshot_then_retry)
{
    auto database = create_session_database();
    auto store = MUST(SessionStore::create(*database));
    auto window = MUST(store->window_opened());
    auto existing_first = open_tab(*store, window, "https://first.example/"sv);
    auto existing_second = open_tab(*store, window, "https://second.example/"sv);
    MUST(store->tab_pinned_changed(existing_first, true));
    store->active_tab_changed(existing_first);
    Vector<SessionTabId> existing_ids { existing_first, existing_second };
    Vector<URL::URL> existing_urls { parse_url("https://first.example/"sv), parse_url("https://second.example/"sv) };
    Vector<bool> existing_pins { true, false };
    auto baseline_snapshot = MUST(make_append_tab_model_snapshot(window, existing_ids, existing_urls, existing_pins, existing_second, existing_first, {}, {}, StackId { 600 }));
    MUST(store->save_tab_model_snapshot(window, baseline_snapshot));
    auto old_snapshot_optional = MUST(store->load_tab_model_snapshot(window));
    ASSERT(old_snapshot_optional.has_value());
    auto old_snapshot = old_snapshot_optional.value();
    Vector<URL::URL> batch_urls { parse_url("https://new-a.example/"sv), parse_url("https://new-b.example/"sv), parse_url("https://new-c.example/"sv), parse_url("https://new-d.example/"sv) };
    Vector<SessionTabId> failed_attempt_ids;

    MUST(database->execute_raw("CREATE TRIGGER FailMidBatch BEFORE INSERT ON SessionTabs WHEN NEW.tab_ordinal = 4 BEGIN SELECT RAISE(ABORT, 'mid batch injected failure'); END;"sv));
    auto failed_batch = store->append_tabs_with_model_snapshot(window, batch_urls, [&](ReadonlySpan<SessionTabId> new_ids) -> ErrorOr<String> {
        failed_attempt_ids.clear();
        for (auto id : new_ids)
            failed_attempt_ids.append(id);
        return make_append_tab_model_snapshot(window, existing_ids, existing_urls, existing_pins, existing_second, existing_first, new_ids, batch_urls, StackId { 600 });
    });
    EXPECT(failed_batch.is_error());
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT COUNT(*) FROM SessionTabs WHERE session_id = {};", window))), 2);
    EXPECT_EQ(MUST(store->load_tab_model_snapshot(window)).value(), old_snapshot);
    MUST(database->execute_raw("DROP TRIGGER FailMidBatch;"sv));

    MUST(database->execute_raw("CREATE TRIGGER FailSnapshotWrite BEFORE UPDATE OF tab_model_snapshot ON Sessions BEGIN SELECT RAISE(ABORT, 'snapshot injected failure'); END;"sv));
    auto failed_snapshot = store->append_tabs_with_model_snapshot(window, batch_urls, [&](ReadonlySpan<SessionTabId> new_ids) -> ErrorOr<String> {
        return make_append_tab_model_snapshot(window, existing_ids, existing_urls, existing_pins, existing_second, existing_first, new_ids, batch_urls, StackId { 600 });
    });
    EXPECT(failed_snapshot.is_error());
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT COUNT(*) FROM SessionTabs WHERE session_id = {};", window))), 2);
    EXPECT_EQ(MUST(store->load_tab_model_snapshot(window)).value(), old_snapshot);
    MUST(database->execute_raw("DROP TRIGGER FailSnapshotWrite;"sv));

    auto committed_ids = MUST(store->append_tabs_with_model_snapshot(window, batch_urls, [&](ReadonlySpan<SessionTabId> new_ids) -> ErrorOr<String> {
        for (auto id : new_ids)
            EXPECT(!failed_attempt_ids.contains_slow(id));
        return make_append_tab_model_snapshot(window, existing_ids, existing_urls, existing_pins, existing_second, existing_first, new_ids, batch_urls, StackId { 600 });
    }));
    EXPECT_EQ(committed_ids.size(), 4uz);
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT COUNT(*) FROM SessionTabs WHERE session_id = {};", window))), 6);
    auto committed_snapshot = MUST(store->load_tab_model_snapshot(window));
    ASSERT(committed_snapshot.has_value());
    auto model = MUST(MUST(TabModelSnapshot::decode(committed_snapshot->bytes_as_string_view())).restore());
    EXPECT_EQ(model.children(window, StackId { 600 }).size(), 4uz);
    EXPECT_EQ(model.selected_tab(window).value(), existing_second);
    EXPECT_EQ(model.active_tab(window).value(), existing_first);
    EXPECT(model.tab(existing_first)->pinned);
}

TEST_CASE(bulk_tab_append_rejects_invalid_snapshots_without_publication_and_guards_builder_reentry)
{
    auto database = create_session_database();
    auto store = MUST(SessionStore::create(*database));
    auto window = MUST(store->window_opened());
    auto existing = open_tab(*store, window, "https://existing.example/"sv);
    MUST(store->tab_pinned_changed(existing, true));
    store->active_tab_changed(existing);
    Vector<SessionTabId> existing_ids { existing };
    Vector<URL::URL> existing_urls { parse_url("https://existing.example/"sv) };
    Vector<bool> existing_pins { true };
    auto baseline = MUST(make_append_tab_model_snapshot(window, existing_ids, existing_urls, existing_pins, existing, existing, {}, {}, StackId { 700 }));
    MUST(store->save_tab_model_snapshot(window, baseline));
    Vector<URL::URL> new_urls { parse_url("https://new.example/"sv) };

    auto reject = [&](auto builder) {
        EXPECT(store->append_tabs_with_model_snapshot(window, new_urls, SessionStore::TabModelSnapshotBuilder { move(builder) }).is_error());
        EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT COUNT(*) FROM SessionTabs WHERE session_id = {};", window))), 1);
        EXPECT_EQ(MUST(store->load_tab_model_snapshot(window)).value(), baseline);
    };

    reject([&]([[maybe_unused]] ReadonlySpan<SessionTabId> new_ids) {
        Vector<URL::URL> no_new_urls;
        return make_append_tab_model_snapshot(window, existing_ids, existing_urls, existing_pins, existing, existing, {}, no_new_urls, StackId { 700 });
    });
    reject([&](ReadonlySpan<SessionTabId> new_ids) {
        Vector<SessionTabId> foreign_ids { existing, existing + 100000 };
        Vector<URL::URL> foreign_urls { existing_urls[0], parse_url("https://foreign.example/"sv) };
        Vector<bool> foreign_pins { true, false };
        return make_append_tab_model_snapshot(window, foreign_ids, foreign_urls, foreign_pins, existing, existing, new_ids, new_urls, StackId { 700 });
    });
    reject([&](ReadonlySpan<SessionTabId> new_ids) {
        Vector<bool> wrong_existing_pin { false };
        return make_append_tab_model_snapshot(window, existing_ids, existing_urls, wrong_existing_pin, existing, existing, new_ids, new_urls, StackId { 700 });
    });
    reject([&](ReadonlySpan<SessionTabId> new_ids) {
        Vector<URL::URL> substituted_urls { parse_url("https://substituted.example/"sv) };
        return make_append_tab_model_snapshot(window, existing_ids, existing_urls, existing_pins, existing, existing, new_ids, substituted_urls, StackId { 700 });
    });
    reject([&](ReadonlySpan<SessionTabId> new_ids) {
        return make_append_tab_model_snapshot(window, existing_ids, existing_urls, existing_pins, existing, existing, new_ids, new_urls, StackId { 700 }, TabLifecycle::Live);
    });
    reject([&](ReadonlySpan<SessionTabId> new_ids) {
        return make_append_tab_model_snapshot(window, existing_ids, existing_urls, existing_pins, existing, existing, new_ids, new_urls, StackId { 700 }, TabLifecycle::Dormant, false, true);
    });
    reject([&](ReadonlySpan<SessionTabId> new_ids) {
        return make_append_tab_model_snapshot(window, existing_ids, existing_urls, existing_pins, existing, existing, new_ids, new_urls, StackId { 700 }, TabLifecycle::Dormant, false, false, 1);
    });
    reject([&]([[maybe_unused]] ReadonlySpan<SessionTabId> new_ids) -> ErrorOr<String> {
        return Error::from_string_literal("builder failed");
    });

    bool reentry_was_rejected = false;
    auto reentrant = store->append_tabs_with_model_snapshot(window, new_urls, [&](ReadonlySpan<SessionTabId> new_ids) {
        reentry_was_rejected = store->tab_opened({ .window_id = window, .initial_url = parse_url("https://reentrant.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }).is_error();
        return make_append_tab_model_snapshot(window, existing_ids, existing_urls, existing_pins, existing, existing, new_ids, new_urls, StackId { 700 });
    });
    EXPECT(reentrant.is_error());
    EXPECT(reentry_was_rejected);
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT COUNT(*) FROM SessionTabs WHERE session_id = {};", window))), 1);

    bool unsafe_url_builder_called = false;
    Vector<URL::URL> unsafe_urls { parse_url("javascript:alert(1)"sv) };
    auto unsafe_url = store->append_tabs_with_model_snapshot(window, unsafe_urls, [&](ReadonlySpan<SessionTabId>) -> ErrorOr<String> {
        unsafe_url_builder_called = true;
        return Error::from_string_literal("unsafe URL must be rejected before planning");
    });
    EXPECT(unsafe_url.is_error());
    EXPECT(!unsafe_url_builder_called);
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT COUNT(*) FROM SessionTabs WHERE session_id = {};", window))), 1);
}

TEST_CASE(empty_and_private_tab_batches_publish_atomically_without_activation)
{
    auto private_store = SessionStore::create();
    auto private_window = MUST(private_store->window_opened());
    auto empty_ids = MUST(private_store->append_tabs_with_model_snapshot(private_window, {}, [&](ReadonlySpan<SessionTabId> ids) {
        Vector<SessionTabId> no_existing_ids;
        Vector<URL::URL> no_existing_urls;
        Vector<bool> no_existing_pins;
        return make_append_tab_model_snapshot(private_window, no_existing_ids, no_existing_urls, no_existing_pins, {}, {}, ids, {}, StackId { 800 });
    }));
    EXPECT(empty_ids.is_empty());
    auto empty_serialized = MUST(private_store->load_tab_model_snapshot(private_window));
    ASSERT(empty_serialized.has_value());
    auto empty_model = MUST(MUST(TabModelSnapshot::decode(empty_serialized->bytes_as_string_view())).restore());
    EXPECT_EQ(empty_model.stack_count(), 1uz);
    EXPECT_EQ(empty_model.tab_count(), 0uz);
    EXPECT(!empty_model.selected_tab(private_window).has_value());
    EXPECT(!empty_model.active_tab(private_window).has_value());

    Vector<URL::URL> urls { parse_url("https://private-a.example/"sv), parse_url("https://private-b.example/"sv) };
    auto ids = MUST(private_store->append_tabs_with_model_snapshot(private_window, urls, [&](ReadonlySpan<SessionTabId> new_ids) {
        Vector<SessionTabId> no_existing_ids;
        Vector<URL::URL> no_existing_urls;
        Vector<bool> no_existing_pins;
        return make_append_tab_model_snapshot(private_window, no_existing_ids, no_existing_urls, no_existing_pins, {}, {}, new_ids, urls, StackId { 800 });
    }));
    EXPECT_EQ(ids.size(), 2uz);
    auto serialized = MUST(private_store->load_tab_model_snapshot(private_window));
    ASSERT(serialized.has_value());
    auto model = MUST(MUST(TabModelSnapshot::decode(serialized->bytes_as_string_view())).restore());
    EXPECT_EQ(model.tab_count(), 2uz);
    EXPECT_EQ(model.descendant_count({ 800 }), 2uz);
    EXPECT(!model.active_tab(private_window).has_value());
}

TEST_CASE(tab_model_snapshot_rejects_window_and_tab_membership_mismatches)
{
    auto database = create_session_database();
    auto store = MUST(SessionStore::create(*database));
    auto window_id = MUST(store->window_opened());
    auto tab_id = open_tab(*store, window_id, "https://current.example/"sv);
    auto other_tab_id = tab_id + 1000;

    auto wrong_tab_set = make_tab_model_json(window_id, { other_tab_id });
    EXPECT(store->save_tab_model_snapshot(window_id, wrong_tab_set).is_error());
    auto wrong_window = make_tab_model_json(window_id + 1000, { tab_id });
    EXPECT(store->save_tab_model_snapshot(window_id, wrong_window).is_error());
    auto absent_window = make_tab_model_json(window_id + 2000, { other_tab_id });
    EXPECT(store->save_tab_model_snapshot(window_id + 2000, absent_window).is_error());
    EXPECT(!MUST(store->load_tab_model_snapshot(window_id)).has_value());
}

TEST_CASE(typed_tab_model_snapshot_save_validates_and_round_trips)
{
    auto database = create_session_database();
    auto store = MUST(SessionStore::create(*database));
    auto window_id = MUST(store->window_opened());
    auto tab_id = open_tab(*store, window_id, "https://typed.example/"sv);
    auto serialized = make_tab_model_json(window_id, { tab_id }, "typed"sv);
    auto snapshot = MUST(TabModelSnapshot::decode(serialized));

    MUST(store->save_tab_model_snapshot(window_id, snapshot));
    EXPECT_EQ(MUST(store->load_tab_model_snapshot(window_id)).value(), MUST(snapshot.encode()));

    auto wrong_window = snapshot;
    wrong_window.window_id = window_id + 1000;
    EXPECT(store->save_tab_model_snapshot(window_id, wrong_window).is_error());

    auto invalid_version = snapshot;
    invalid_version.version++;
    EXPECT(store->save_tab_model_snapshot(window_id, invalid_version).is_error());
    EXPECT_EQ(MUST(store->load_tab_model_snapshot(window_id)).value(), MUST(snapshot.encode()));
}

TEST_CASE(snapshot_write_failures_do_not_publish_and_malformed_rows_are_retained)
{
    auto database = create_session_database();
    auto store = MUST(SessionStore::create(*database));
    auto window_id = MUST(store->window_opened());
    auto tab_id = open_tab(*store, window_id, "https://current.example/"sv);
    Vector<SessionTabId> ids { tab_id };
    auto original = make_tab_model_json(window_id, ids, "before"sv);
    auto changed = make_tab_model_json(window_id, ids, "after"sv);
    MUST(store->save_tab_model_snapshot(window_id, original));

    MUST(database->execute_raw("CREATE TRIGGER SnapshotWriteFailure BEFORE UPDATE OF tab_model_snapshot ON Sessions BEGIN SELECT RAISE(ABORT, 'snapshot injected failure'); END;"sv));
    EXPECT(store->save_tab_model_snapshot(window_id, changed).is_error());
    EXPECT_EQ(MUST(store->load_tab_model_snapshot(window_id)).value(), original);

    auto typed_changed = MUST(TabModelSnapshot::decode(changed));
    EXPECT(store->save_tab_model_snapshot(window_id, typed_changed).is_error());
    EXPECT_EQ(MUST(store->load_tab_model_snapshot(window_id)).value(), original);
    MUST(database->execute_raw("DROP TRIGGER SnapshotWriteFailure;"sv));

    store->active_tab_changed(tab_id);
    MUST(database->execute_raw("CREATE TRIGGER MetadataDrainFailure BEFORE UPDATE OF active_tab_index ON Sessions BEGIN SELECT RAISE(ABORT, 'metadata injected failure'); END;"sv));
    EXPECT(store->save_tab_model_snapshot(window_id, changed).is_error());
    EXPECT_EQ(MUST(store->load_tab_model_snapshot(window_id)).value(), original);
    MUST(database->execute_raw("DROP TRIGGER MetadataDrainFailure;"sv));

    MUST(database->execute_raw("UPDATE Sessions SET tab_model_snapshot = '{' WHERE id = 1;"sv));
    EXPECT(store->load_tab_model_snapshot(window_id).is_error());
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM Sessions WHERE id = 1;"_string), 1);
    auto statement = MUST(database->prepare_statement("SELECT tab_model_snapshot FROM Sessions WHERE id = 1;"sv));
    String stored_value;
    database->execute_statement(statement, [&](auto statement_id) -> ErrorOr<void> {
        stored_value = database->result_column<String>(statement_id, 0);
        return {};
    });
    EXPECT_EQ(stored_value, "{"_string);
}

TEST_CASE(window_transfer_topology_is_atomic_across_placements_and_snapshots)
{
    auto database = create_session_database();
    auto store = MUST(SessionStore::create(*database));
    auto source_window = MUST(store->window_opened());
    auto target_window = MUST(store->window_opened());
    auto moved = open_tab(*store, source_window, "https://moved.example/"sv);
    auto remaining = open_tab(*store, source_window, "https://remaining.example/"sv);
    auto target = open_tab(*store, target_window, "https://target.example/"sv);
    auto old_source_snapshot = make_tab_model_json(source_window, { moved, remaining }, "before-source"sv);
    auto old_target_snapshot = make_tab_model_json(target_window, { target }, "before-target"sv);
    MUST(store->save_tab_model_snapshot(source_window, old_source_snapshot));
    MUST(store->save_tab_model_snapshot(target_window, old_target_snapshot));
    store->flush_dirty_state();

    SessionStore::WindowTopologyCommit source_commit {
        .id = source_window,
        .ordered_tabs = { remaining },
        .active_tab = {},
        .snapshot = make_tab_model_snapshot(source_window, { remaining }, "after-source"sv),
    };
    SessionStore::WindowTopologyCommit target_commit {
        .id = target_window,
        .ordered_tabs = { target, moved },
        .active_tab = {},
        .snapshot = make_tab_model_snapshot(target_window, { target, moved }, "after-target"sv),
    };

    auto create_failure_trigger = MUST(String::formatted("CREATE TRIGGER TransferSnapshotFailure BEFORE UPDATE OF tab_model_snapshot ON Sessions WHEN NEW.id = {} BEGIN SELECT RAISE(ABORT, 'transfer snapshot failure'); END;", target_window));
    MUST(database->execute_raw(create_failure_trigger.bytes_as_string_view()));
    EXPECT(store->transfer_tabs_and_commit_topology({ moved }, source_commit, target_commit).is_error());
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT session_id FROM SessionTabs WHERE id = {};", moved))), source_window);
    EXPECT_EQ(MUST(store->load_tab_model_snapshot(source_window)).value(), old_source_snapshot);
    EXPECT_EQ(MUST(store->load_tab_model_snapshot(target_window)).value(), old_target_snapshot);

    MUST(database->execute_raw("DROP TRIGGER TransferSnapshotFailure;"sv));
    // This succeeding call also proves the failed transaction left transient membership untouched.
    MUST(store->transfer_tabs_and_commit_topology({ moved }, source_commit, target_commit));
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT session_id FROM SessionTabs WHERE id = {};", moved))), target_window);
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT tab_ordinal FROM SessionTabs WHERE id = {};", moved))), 1);
    EXPECT_EQ(MUST(store->load_tab_model_snapshot(source_window)).value(), MUST(source_commit.snapshot.encode()));
    EXPECT_EQ(MUST(store->load_tab_model_snapshot(target_window)).value(), MUST(target_commit.snapshot.encode()));
}

TEST_CASE(window_transfer_rejects_invalid_typed_snapshots_before_mutating_state)
{
    auto database = create_session_database();
    auto store = MUST(SessionStore::create(*database));
    auto source_window = MUST(store->window_opened());
    auto target_window = MUST(store->window_opened());
    auto moved = open_tab(*store, source_window, "https://moved.example/"sv);
    auto remaining = open_tab(*store, source_window, "https://remaining.example/"sv);
    auto target = open_tab(*store, target_window, "https://target.example/"sv);
    store->flush_dirty_state();

    SessionStore::WindowTopologyCommit valid_source {
        .id = source_window,
        .ordered_tabs = { remaining },
        .active_tab = {},
        .snapshot = make_tab_model_snapshot(source_window, { remaining }),
    };
    SessionStore::WindowTopologyCommit valid_target {
        .id = target_window,
        .ordered_tabs = { target, moved },
        .active_tab = {},
        .snapshot = make_tab_model_snapshot(target_window, { target, moved }),
    };

    auto mismatched_source = valid_source;
    mismatched_source.ordered_tabs = { moved, remaining };
    EXPECT(store->transfer_tabs_and_commit_topology({ moved }, mismatched_source, valid_target).is_error());

    auto malformed_source = valid_source;
    malformed_source.snapshot.root_children.append(ModelItemId::stack({ 999999 }));
    EXPECT(store->transfer_tabs_and_commit_topology({ moved }, malformed_source, valid_target).is_error());

    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT session_id FROM SessionTabs WHERE id = {};", moved))), source_window);
    EXPECT(!MUST(store->load_tab_model_snapshot(source_window)).has_value());
    EXPECT(!MUST(store->load_tab_model_snapshot(target_window)).has_value());
}

TEST_CASE(window_transfer_typed_flatten_matches_restored_nested_snapshot_with_active_and_selected_tabs)
{
    auto database = create_session_database();
    auto store = MUST(SessionStore::create(*database));
    auto source_window = MUST(store->window_opened());
    auto target_window = MUST(store->window_opened());
    auto moved = open_tab(*store, source_window, "https://moved.example/"sv);
    auto remaining = open_tab(*store, source_window, "https://remaining.example/"sv);
    auto target = open_tab(*store, target_window, "https://target.example/"sv);
    auto nested_leaf = open_tab(*store, target_window, "https://nested.example/"sv);
    auto trailing = open_tab(*store, target_window, "https://trailing.example/"sv);
    MUST(store->tab_pinned_changed(nested_leaf, true));

    TabModel target_model;
    MUST(target_model.insert_tab({ .id = target, .window_id = target_window, .url = parse_url("https://target.example/"sv) }));
    auto root_stack = StackId { 7001 };
    auto nested_stack = StackId { 7002 };
    MUST(target_model.create_stack({ .id = root_stack, .window_id = target_window, .name = "Root"_string }));
    MUST(target_model.create_stack({ .id = nested_stack, .window_id = target_window, .parent_stack = root_stack, .name = "Nested"_string }));
    MUST(target_model.insert_tabs({
        { .id = moved, .window_id = target_window, .parent_stack = nested_stack, .url = parse_url("https://moved.example/"sv) },
        { .id = nested_leaf, .window_id = target_window, .parent_stack = nested_stack, .url = parse_url("https://nested.example/"sv), .pinned = true },
        { .id = trailing, .window_id = target_window, .parent_stack = root_stack, .url = parse_url("https://trailing.example/"sv) },
    }));
    MUST(target_model.restore_window_state(target_window, nested_leaf, moved));
    auto target_snapshot = MUST(TabModelSnapshot::capture(target_model, target_window));

    // Independently derive the established restore-and-walk order used by the old
    // validation path. The typed validation must accept precisely that same order.
    auto restored = MUST(target_snapshot.restore());
    Vector<SessionTabId> legacy_order;
    Vector<ModelItemId> pending;
    auto root_items = restored.children(target_window);
    for (size_t index = root_items.size(); index > 0; --index)
        pending.append(root_items[index - 1]);
    while (!pending.is_empty()) {
        auto item = pending.take_last();
        if (item.kind == ModelItemId::Kind::Tab) {
            legacy_order.append(item.value);
            continue;
        }
        auto children = restored.children(target_window, StackId { item.value });
        for (size_t index = children.size(); index > 0; --index)
            pending.append(children[index - 1]);
    }
    EXPECT_EQ(legacy_order, (Vector<SessionTabId> { target, moved, nested_leaf, trailing }));
    EXPECT_EQ(target_snapshot.selected_tab, Optional<SessionTabId> { nested_leaf });
    EXPECT_EQ(target_snapshot.active_tab, Optional<SessionTabId> { moved });

    SessionStore::WindowTopologyCommit source_commit {
        .id = source_window,
        .ordered_tabs = { remaining },
        .active_tab = {},
        .snapshot = make_tab_model_snapshot(source_window, { remaining }),
    };
    SessionStore::WindowTopologyCommit target_commit {
        .id = target_window,
        .ordered_tabs = legacy_order,
        .active_tab = moved,
        .snapshot = target_snapshot,
    };
    MUST(store->transfer_tabs_and_commit_topology({ moved }, source_commit, target_commit));

    auto persisted = MUST(store->load_tab_model_snapshot(target_window));
    VERIFY(persisted.has_value());
    EXPECT_EQ(persisted.value(), MUST(target_snapshot.encode()));
    auto persisted_snapshot = MUST(TabModelSnapshot::decode(persisted->bytes_as_string_view()));
    EXPECT_EQ(persisted_snapshot.selected_tab, Optional<SessionTabId> { nested_leaf });
    EXPECT_EQ(persisted_snapshot.active_tab, Optional<SessionTabId> { moved });
    auto pinned_row = persisted_snapshot.tabs.find_if([&](auto const& row) { return row.record.id == nested_leaf; });
    VERIFY(pinned_row != persisted_snapshot.tabs.end());
    EXPECT(pinned_row->record.pinned);
}

TEST_CASE(large_window_transfer_preserves_exact_placement_and_rolls_back_mid_update_failure)
{
    constexpr size_t moved_tab_count = 260;
    auto database = create_session_database();
    auto store = MUST(SessionStore::create(*database));
    auto source_window = MUST(store->window_opened());
    auto target_window = MUST(store->window_opened());

    Vector<SessionTabId> moved_tabs;
    for (size_t index = 0; index < moved_tab_count; ++index) {
        auto url = MUST(String::formatted("https://source-{}.example/"sv, index));
        moved_tabs.append(open_tab(*store, source_window, url.bytes_as_string_view()));
    }
    Vector<SessionTabId> existing_target_tabs;
    for (size_t index = 0; index < 3; ++index) {
        auto url = MUST(String::formatted("https://target-{}.example/"sv, index));
        existing_target_tabs.append(open_tab(*store, target_window, url.bytes_as_string_view()));
    }

    HashTable<SessionTabId> pinned_tabs;
    pinned_tabs.set(existing_target_tabs[0]);
    MUST(store->tab_pinned_changed(existing_target_tabs[0], true));

    auto make_snapshot = [&](SessionWindowId window_id, Vector<SessionTabId> const& ids) {
        TabModel model;
        for (auto id : ids) {
            MUST(model.insert_tab({
                .id = id,
                .window_id = window_id,
                .url = parse_url("https://snapshot.example/"sv),
                .pinned = pinned_tabs.contains(id),
            }));
        }
        return MUST(TabModelSnapshot::capture(model, window_id));
    };

    Vector<SessionTabId> target_order = existing_target_tabs;
    target_order.extend(moved_tabs);
    SessionStore::WindowTopologyCommit source_commit {
        .id = source_window,
        .ordered_tabs = {},
        .active_tab = {},
        .snapshot = make_snapshot(source_window, {}),
    };
    SessionStore::WindowTopologyCommit target_commit {
        .id = target_window,
        .ordered_tabs = target_order,
        .active_tab = {},
        .snapshot = make_snapshot(target_window, target_order),
    };

    struct Placement {
        SessionTabId id;
        SessionWindowId window_id;
        i64 ordinal;
        i64 pinned;
        bool operator==(Placement const&) const = default;
    };
    auto read_placements = [&]() {
        auto statement = MUST(database->prepare_statement("SELECT id, session_id, tab_ordinal, pinned FROM SessionTabs WHERE session_id IN (:source, :target) ORDER BY session_id, tab_ordinal;"sv));
        Vector<Placement> placements;
        MUST(database->try_execute_bound_statement(statement, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind("source"sv, source_window));
            return bind("target"sv, target_window); }, [&](Database::ResultRow& row) -> ErrorOr<void> {
            placements.append(Placement {
                .id = TRY(row.read_integer<i64>("id"sv)),
                .window_id = TRY(row.read_integer<i64>("session_id"sv)),
                .ordinal = TRY(row.read_integer<i64>("tab_ordinal"sv)),
                .pinned = TRY(row.read_integer<i64>("pinned"sv)),
            });
            return {}; }));
        return placements;
    };

    auto original_placements = read_placements();
    EXPECT_EQ(original_placements.size(), moved_tab_count + existing_target_tabs.size());
    // Fail after many earlier placement updates have executed; the enclosing transfer
    // transaction must leave every source/target row unchanged before the retry.
    auto create_failure_trigger = MUST(String::formatted("CREATE TRIGGER TransferPlacementFailure BEFORE UPDATE OF tab_ordinal ON SessionTabs WHEN NEW.id = {} BEGIN SELECT RAISE(ABORT, 'transfer placement failure'); END;", moved_tabs[129]));
    MUST(database->execute_raw(create_failure_trigger.bytes_as_string_view()));
    EXPECT(store->transfer_tabs_and_commit_topology(moved_tabs, source_commit, target_commit).is_error());
    EXPECT_EQ(read_placements(), original_placements);
    EXPECT(!MUST(store->load_tab_model_snapshot(target_window)).has_value());

    MUST(database->execute_raw("DROP TRIGGER TransferPlacementFailure;"sv));
    MUST(store->transfer_tabs_and_commit_topology(moved_tabs, source_commit, target_commit));
    auto committed_placements = read_placements();
    EXPECT_EQ(committed_placements.size(), target_order.size());
    for (size_t index = 0; index < target_order.size(); ++index) {
        auto const& placement = committed_placements[index];
        EXPECT_EQ(placement.id, target_order[index]);
        EXPECT_EQ(placement.window_id, target_window);
        EXPECT_EQ(placement.ordinal, static_cast<i64>(index));
        EXPECT_EQ(placement.pinned, pinned_tabs.contains(target_order[index]) ? 1 : 0);
    }
    EXPECT(MUST(store->load_tab_model_snapshot(source_window)).has_value());
    EXPECT_EQ(MUST(store->load_tab_model_snapshot(target_window)).value(), MUST(target_commit.snapshot.encode()));
}

TEST_CASE(window_transfer_topology_reopens_with_the_committed_order)
{
    auto database = create_session_database();
    SessionWindowId source_window = 0;
    SessionWindowId target_window = 0;
    SessionTabId moved = 0;
    TabModelSnapshot source_snapshot;
    TabModelSnapshot target_snapshot;
    {
        auto store = MUST(SessionStore::create(*database));
        source_window = MUST(store->window_opened());
        target_window = MUST(store->window_opened());
        moved = open_tab(*store, source_window, "https://moved.example/"sv);
        auto remaining = open_tab(*store, source_window, "https://remaining.example/"sv);
        auto target = open_tab(*store, target_window, "https://target.example/"sv);
        source_snapshot = make_tab_model_snapshot(source_window, { remaining }, "reopened-source"sv);
        target_snapshot = make_tab_model_snapshot(target_window, { target, moved }, "reopened-target"sv);
        MUST(store->transfer_tabs_and_commit_topology({ moved },
            { .id = source_window, .ordered_tabs = { remaining }, .active_tab = {}, .snapshot = source_snapshot },
            { .id = target_window, .ordered_tabs = { target, moved }, .active_tab = {}, .snapshot = target_snapshot }));
    }

    auto reopened = MUST(SessionStore::create(*database));
    EXPECT_EQ(MUST(reopened->load_tab_model_snapshot(source_window)).value(), MUST(source_snapshot.encode()));
    EXPECT_EQ(MUST(reopened->load_tab_model_snapshot(target_window)).value(), MUST(target_snapshot.encode()));
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT session_id FROM SessionTabs WHERE id = {};", moved))), target_window);
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT tab_ordinal FROM SessionTabs WHERE id = {};", moved))), 1);
}

TEST_CASE(private_snapshot_lifetime_and_session_row_cascade)
{
    auto private_store = SessionStore::create();
    EXPECT(!private_store->is_persistent());
    auto private_window = MUST(private_store->window_opened());
    auto private_tab = open_tab(*private_store, private_window, "https://private.example/"sv);
    auto private_json = make_tab_model_json(private_window, { private_tab });
    MUST(private_store->save_tab_model_snapshot(private_window, private_json));
    EXPECT_EQ(MUST(private_store->load_tab_model_snapshot(private_window)).value(), private_json);
    MUST(private_store->window_closing({ .window_id = private_window, .active_tab_index = 0, .closed_at = UnixDateTime::now() }));
    EXPECT(MUST(private_store->load_tab_model_snapshot(private_window)).has_value());
    EXPECT(MUST(private_store->take_closed_unit(private_window)).has_value());
    EXPECT(!MUST(private_store->load_tab_model_snapshot(private_window)).has_value());

    auto database = create_session_database();
    auto store = MUST(SessionStore::create(*database));
    auto window = MUST(store->window_opened());
    auto empty_model = MUST(TabModelSnapshot::capture(TabModel {}, window));
    MUST(store->save_tab_model_snapshot(window, MUST(empty_model.encode())));
    EXPECT(MUST(store->load_tab_model_snapshot(window)).has_value());
    store->window_detached(window);
    EXPECT(!MUST(store->load_tab_model_snapshot(window)).has_value());
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT COUNT(*) FROM Sessions WHERE id = {};", window))), 0);
}

TEST_CASE(pushed_tab_state_flushes_to_rows)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));

    auto window = TRY_OR_FAIL(store->window_opened());
    auto tab = TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("about:blank"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));

    store->update_tab_state({ .tab_id = tab, .history = make_snapshot({ "https://a.example/"sv, "https://b.example/"sv }), .url = parse_url("https://b.example/"sv) });
    store->flush_dirty_state();

    EXPECT_EQ(count_entry_rows(*database, tab), 2);
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT current_used_step_index FROM SessionTabs WHERE id = {};", tab))), 1);

    store->update_tab_state({ .tab_id = tab, .history = make_snapshot({ "https://c.example/"sv }), .url = parse_url("https://c.example/"sv) });
    store->flush_dirty_state();

    EXPECT_EQ(count_entry_rows(*database, tab), 1);
}

TEST_CASE(commit_tab_state_acknowledges_only_after_persist_and_retries_latest_state)
{
    auto database = create_session_database();
    auto store = MUST(SessionStore::create(*database));
    auto window = MUST(store->window_opened());
    auto tab = open_tab(*store, window, "https://a.example/"sv);
    auto first = make_snapshot({ "https://a.example/"sv });
    MUST(store->commit_tab_state({ .tab_id = tab, .history = first, .url = parse_url("https://a.example/"sv) }));

    store->active_tab_changed(tab);
    MUST(database->execute_raw("CREATE TRIGGER MetadataCommitFailure BEFORE UPDATE OF active_tab_index ON Sessions BEGIN SELECT RAISE(ABORT, 'metadata injected failure'); END;"sv));
    auto topology_failure_state = make_snapshot({ "https://a.example/"sv, "https://topology-failed.example/"sv });
    EXPECT(store->commit_tab_state({ .tab_id = tab, .history = topology_failure_state, .url = parse_url("https://topology-failed.example/"sv) }).is_error());
    EXPECT_EQ(count_entry_rows(*database, tab), 1);
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT COUNT(*) FROM SessionTabs WHERE id = {} AND active_url = 'https://a.example/';", tab))), 1);
    auto topology_cached = store->cached_tab_state_for_testing(tab);
    EXPECT(topology_cached.has_value());
    EXPECT_EQ(topology_cached->url.serialize(), "https://topology-failed.example/"sv);
    EXPECT(topology_cached->history.has_value());
    EXPECT_EQ(topology_cached->history->entries.size(), 2uz);
    MUST(database->execute_raw("DROP TRIGGER MetadataCommitFailure;"sv));
    MUST(store->commit_tab_state({ .tab_id = tab, .history = topology_failure_state, .url = parse_url("https://topology-failed.example/"sv) }));

    MUST(database->execute_raw("CREATE TRIGGER CommitFailure BEFORE INSERT ON SessionEntries BEGIN SELECT RAISE(ABORT, 'injected'); END;"sv));
    auto latest = make_snapshot({ "https://a.example/"sv, "https://topology-failed.example/"sv, "https://b.example/"sv });
    EXPECT(store->commit_tab_state({ .tab_id = tab, .history = latest, .url = parse_url("https://b.example/"sv) }).is_error());
    EXPECT_EQ(count_entry_rows(*database, tab), 2);
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT COUNT(*) FROM SessionTabs WHERE id = {} AND active_url = 'https://topology-failed.example/';", tab))), 1);
    auto cached = store->cached_tab_state_for_testing(tab);
    EXPECT(cached.has_value());
    EXPECT_EQ(cached->url.serialize(), "https://b.example/"sv);
    EXPECT(cached->history.has_value());
    EXPECT_EQ(cached->history->entries.size(), 3uz);

    MUST(database->execute_raw("DROP TRIGGER CommitFailure;"sv));
    MUST(store->commit_tab_state({ .tab_id = tab, .history = latest, .url = parse_url("https://b.example/"sv) }));
    EXPECT_EQ(count_entry_rows(*database, tab), 3);
    EXPECT(store->commit_tab_state({ .tab_id = 987654, .history = {}, .url = parse_url("about:blank"sv) }).is_error());
    EXPECT(store->commit_tab_state({ .tab_id = tab, .history = make_snapshot({}), .url = parse_url("about:blank"sv) }).is_error());
    auto closed_tab = open_tab(*store, window, "about:blank"sv);
    MUST(store->tab_closed({ .tab_id = closed_tab, .closed_at = UnixDateTime::now() }));
    EXPECT(store->commit_tab_state({ .tab_id = closed_tab, .history = first, .url = parse_url("https://a.example/"sv) }).is_error());

    auto private_store = SessionStore::create();
    auto private_window = MUST(private_store->window_opened());
    auto private_tab = open_tab(*private_store, private_window, "about:blank"sv);
    MUST(private_store->commit_tab_state({ .tab_id = private_tab, .history = latest, .url = parse_url("https://b.example/"sv) }));
}

static SessionStorageSnapshot make_candidate_storage_snapshot(StringView value = "saved value"sv)
{
    auto jar = StorageJar::create();
    jar->set_item(StorageEndpointType::SessionStorage, "https://candidate.example"_string, "key"_utf16, Utf16String::from_utf8(value));
    return MUST(jar->snapshot_session_storage());
}

static SessionStorageSnapshot make_item_delete_candidate_storage_snapshot()
{
    auto jar = StorageJar::create();
    auto const& storage_key = "https://candidate.example"_string;
    jar->set_item(StorageEndpointType::SessionStorage, storage_key, ""_utf16, "empty-key value"_utf16);
    jar->set_item(StorageEndpointType::SessionStorage, storage_key, "remove"_utf16, "remove me"_utf16);
    jar->set_item(StorageEndpointType::SessionStorage, storage_key, "keep"_utf16, "keep me"_utf16);
    jar->set_item(StorageEndpointType::SessionStorage, storage_key, "other"_utf16, "other value"_utf16);
    return MUST(jar->snapshot_session_storage());
}

static HibernationCandidateTicket make_candidate_ticket(SessionWindowId window, SessionTabId tab, u64 generation = 3, u64 nonce = 55)
{
    return {
        .window_id = window,
        .tab_id = tab,
        .source_generation = generation,
        .target_generation = generation + 1,
        .operation_nonce = nonce,
        .source_process = { .birth = { .boot_id = "01234567-89ab-cdef-0123-456789abcdef"_string, .pid = 4242, .start_time_ticks = 11000, .child_id = 77 }, .pidfs_inode = 0xfedcba9876543210ull },
        .source_page_id = tab + 7000,
    };
}

TEST_CASE(explicit_startup_recovery_normalizes_candidate_phases_and_rebases_live_history)
{
    auto database = create_session_database();
    EXPECT(!MUST(SessionStore::has_persisted_hibernation_candidates(*database)));
    SessionTabId awaiting_tab = 0;
    SessionTabId pending_tab = 0;
    SessionTabId live_tab = 0;
    SessionTabId closed_tab = 0;
    auto current_live_history = make_snapshot({ "https://startup-live.example/new-current"sv });
    {
        auto store = MUST(SessionStore::create(*database));
        auto make_candidate = [&](StringView host, u64 generation, u64 nonce, bool release) {
            auto window = MUST(store->window_opened());
            auto url_text = MUST(String::formatted("https://{}/state"sv, host));
            auto url = parse_url(url_text.bytes_as_string_view());
            auto tab = open_tab(*store, window, url.serialize());
            auto ticket = make_candidate_ticket(window, tab, generation, nonce);
            auto history = make_snapshot({ url.serialize().bytes_as_string_view() });
            MUST(store->save_tab_model_snapshot(window, make_release_snapshot(window, tab, url, TabLifecycle::Live, generation)));
            MUST(store->commit_hibernation_candidate({ .tab_id = tab, .history = history, .url = url }, ticket,
                make_release_snapshot(window, tab, url, TabLifecycle::Hibernating, generation), history, make_candidate_storage_snapshot()));
            if (release)
                MUST(store->finalize_hibernation_release(ticket, make_release_snapshot(window, tab, url, TabLifecycle::Hibernated, ticket.target_generation)));
            return ticket;
        };

        auto awaiting = make_candidate("startup-awaiting.example"sv, 10, 101, false);
        awaiting_tab = awaiting.tab_id;
        auto pending = make_candidate("startup-pending.example"sv, 20, 102, true);
        pending_tab = pending.tab_id;
        auto pending_record = MUST(store->load_hibernation_candidate(pending_tab));
        VERIFY(pending_record.has_value());
        auto pending_url = parse_url("https://startup-pending.example/state"sv);
        auto wake_pending = make_release_snapshot(pending.window_id, pending_tab, pending_url, TabLifecycle::Loading, pending.target_generation + 1);
        MUST(store->begin_hibernation_wake(pending, { pending_record->candidate.storage_revision, pending_record->candidate.session_storage.digest }, 303, wake_pending));

        auto live = make_candidate("startup-live.example"sv, 30, 103, true);
        live_tab = live.tab_id;
        auto live_record = MUST(store->load_hibernation_candidate(live_tab));
        VERIFY(live_record.has_value());
        auto live_url = parse_url("https://startup-live.example/state"sv);
        auto live_wake_pending = make_release_snapshot(live.window_id, live_tab, live_url, TabLifecycle::Loading, live.target_generation + 1);
        auto wake = MUST(store->begin_hibernation_wake(live, { live_record->candidate.storage_revision, live_record->candidate.session_storage.digest }, 404, live_wake_pending));
        HibernationVerifiedProcessIdentity replacement_process { .birth = { .boot_id = "abcdef01-2345-6789-abcd-ef0123456789"_string, .pid = 4343, .start_time_ticks = 11200, .child_id = 78 }, .pidfs_inode = 0x80000000000000a1ull };
        MUST(store->bind_hibernation_wake_process(wake, replacement_process, 9001));
        MUST(store->finalize_hibernation_wake(wake, replacement_process, 9001, make_release_snapshot(live.window_id, live_tab, live_url, TabLifecycle::Live, wake.target_generation)));
        MUST(store->commit_tab_state({ .tab_id = live_tab, .history = current_live_history, .url = live_url }));

        auto closed = make_candidate("startup-closed.example"sv, 40, 104, true);
        closed_tab = closed.tab_id;
        MUST(store->window_closing({ .window_id = closed.window_id, .active_tab_index = 0, .closed_at = UnixDateTime::now() }));
    }

    // Existing callers remain fail-closed unless the exclusive-lock owner opts in.
    EXPECT(MUST(SessionStore::has_persisted_hibernation_candidates(*database)));
    EXPECT(SessionStore::create(*database).is_error());
    auto recovered = MUST(SessionStore::create(*database, SessionLaunchPolicy::None, HibernationStartupRecoveryMode::RecoverCandidates));
    auto candidates = MUST(recovered->hibernation_candidates());
    EXPECT_EQ(candidates.size(), 4uz);
    EXPECT(MUST(SessionStore::has_persisted_hibernation_candidates(*database)));
    for (auto const& candidate : candidates)
        EXPECT_EQ(candidate.phase, HibernationCandidatePhase::Hibernated);

    auto recovered_live = MUST(recovered->load_hibernation_candidate(live_tab));
    ASSERT(recovered_live.has_value());
    EXPECT_EQ(recovered_live->candidate.ticket.source_generation, 32u);
    EXPECT_EQ(recovered_live->candidate.ticket.target_generation, 33u);
    EXPECT_EQ(recovered_live->candidate.ticket.operation_nonce, 404u);
    ASSERT(recovered_live->candidate.history.has_value());
    EXPECT_EQ(recovered_live->candidate.history->entries.size(), current_live_history.entries.size());
    EXPECT_EQ(recovered_live->candidate.history->entries[0].url, current_live_history.entries[0].url);

    auto recovered_closed = MUST(recovered->load_hibernation_candidate(closed_tab));
    ASSERT(recovered_closed.has_value());
    EXPECT_EQ(recovered_closed->candidate.phase, HibernationCandidatePhase::Hibernated);
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT kind FROM Sessions WHERE id = (SELECT window_id FROM TabHibernationCandidates WHERE tab_id = {});", closed_tab))), 2);

    auto recovered_awaiting = MUST(recovered->load_hibernation_candidate(awaiting_tab));
    ASSERT(recovered_awaiting.has_value());
    auto awaiting_tab_state = recovered_awaiting->current_window_topology.tabs.find_if([&](auto const& tab) { return tab.record.id == awaiting_tab; });
    ASSERT(awaiting_tab_state != recovered_awaiting->current_window_topology.tabs.end());
    EXPECT_EQ(awaiting_tab_state->record.lifecycle, TabLifecycle::Hibernated);
}

TEST_CASE(pinned_only_startup_recovery_reparents_stable_candidate_and_topology)
{
    auto database = create_session_database();
    SessionWindowId original_window = 0;
    SessionTabId tab_id = 0;
    {
        auto store = MUST(SessionStore::create(*database));
        original_window = MUST(store->window_opened());
        auto url = parse_url("https://startup-pinned.example/state"sv);
        tab_id = open_tab(*store, original_window, url.serialize());
        auto ticket = make_candidate_ticket(original_window, tab_id, 50, 505);
        auto history = make_snapshot({ url.serialize().bytes_as_string_view() });
        MUST(store->save_tab_model_snapshot(original_window, make_release_snapshot(original_window, tab_id, url, TabLifecycle::Live, ticket.source_generation)));
        MUST(store->commit_hibernation_candidate({ .tab_id = tab_id, .history = history, .url = url }, ticket,
            make_release_snapshot(original_window, tab_id, url, TabLifecycle::Hibernating, ticket.source_generation), history, make_candidate_storage_snapshot()));
        MUST(store->finalize_hibernation_release(ticket, make_release_snapshot(original_window, tab_id, url, TabLifecycle::Hibernated, ticket.target_generation)));
        MUST(store->tab_pinned_changed(tab_id, true));
        MUST(store->window_closing({ .window_id = original_window, .active_tab_index = 0, .closed_at = UnixDateTime::now() }));
    }

    auto recovered = MUST(SessionStore::create(*database, SessionLaunchPolicy::PinnedOnly, HibernationStartupRecoveryMode::RecoverCandidates));
    auto loaded = MUST(recovered->load_hibernation_candidate(tab_id));
    ASSERT(loaded.has_value());
    EXPECT(loaded->candidate.ticket.window_id != original_window);
    EXPECT_EQ(loaded->current_window_topology.window_id, loaded->candidate.ticket.window_id);
    EXPECT_EQ(loaded->current_window_topology.tabs.size(), 1uz);
    ASSERT(!loaded->current_window_topology.tabs.is_empty());
    EXPECT(loaded->current_window_topology.tabs[0].record.pinned);
    EXPECT(!loaded->current_window_topology.tabs[0].record.parent_stack.has_value());
    EXPECT_EQ(loaded->current_window_topology.tabs[0].record.url, parse_url("https://startup-pinned.example/state"sv));
    EXPECT_EQ(loaded->current_window_topology.tabs[0].record.lifecycle, TabLifecycle::Hibernated);
    EXPECT_EQ(loaded->current_window_topology.tabs[0].record.generation, loaded->candidate.ticket.target_generation);
}

TEST_CASE(bound_terminal_wake_abort_preserves_latest_cleared_candidate_storage)
{
    auto database = create_session_database();
    auto store = MUST(SessionStore::create(*database));
    auto window = MUST(store->window_opened());
    auto url = parse_url("https://terminal-wake-abort.example/state"sv);
    auto tab_id = open_tab(*store, window, url.serialize());
    auto ticket = make_candidate_ticket(window, tab_id, 60, 606);
    auto history = make_snapshot({ url.serialize().bytes_as_string_view() });
    MUST(store->save_tab_model_snapshot(window, make_release_snapshot(window, tab_id, url, TabLifecycle::Live, ticket.source_generation)));
    MUST(store->commit_hibernation_candidate({ .tab_id = tab_id, .history = history, .url = url }, ticket,
        make_release_snapshot(window, tab_id, url, TabLifecycle::Hibernating, ticket.source_generation), history, make_candidate_storage_snapshot()));
    MUST(store->finalize_hibernation_release(ticket, make_release_snapshot(window, tab_id, url, TabLifecycle::Hibernated, ticket.target_generation)));
    auto candidate = MUST(store->load_hibernation_candidate(tab_id));
    VERIFY(candidate.has_value());
    auto pending = make_release_snapshot(window, tab_id, url, TabLifecycle::Loading, ticket.target_generation + 1);
    auto wake = MUST(store->begin_hibernation_wake(ticket, { candidate->candidate.storage_revision, candidate->candidate.session_storage.digest }, 707, pending));
    HibernationVerifiedProcessIdentity replacement { .birth = { .boot_id = "abcdef01-2345-6789-abcd-ef0123456789"_string, .pid = 4343, .start_time_ticks = 11200, .child_id = 78 }, .pidfs_inode = 0x80000000000000a1ull };
    MUST(store->bind_hibernation_wake_process(wake, replacement, 9002));
    auto wrong_wake = wake;
    ++wrong_wake.wake_nonce;
    EXPECT(store->abort_hibernation_wake_after_terminal(wrong_wake).is_error());

    // The clear operation intentionally advances retained content after this wake ticket was issued.
    EXPECT_EQ(MUST(store->clear_hibernation_candidate_storage_key(tab_id, "https://candidate.example"_string)), 1uz);
    MUST(store->abort_hibernation_wake_after_terminal(wake));
    auto reset = MUST(store->load_hibernation_candidate(tab_id));
    ASSERT(reset.has_value());
    EXPECT_EQ(reset->candidate.phase, HibernationCandidatePhase::Hibernated);
    EXPECT(reset->candidate.storage_revision > wake.content_identity.revision);
    auto restored_jar = MUST(StorageJar::create_from_session_storage_snapshot(reset->candidate.session_storage));
    EXPECT(!restored_jar->get_item(StorageEndpointType::SessionStorage, "https://candidate.example"_string, "key"_utf16).has_value());
    auto tab = reset->current_window_topology.tabs.find_if([&](auto const& entry) { return entry.record.id == tab_id; });
    ASSERT(tab != reset->current_window_topology.tabs.end());
    EXPECT_EQ(tab->record.lifecycle, TabLifecycle::Hibernated);
    EXPECT_EQ(tab->record.generation, ticket.target_generation);
}

TEST_CASE(hibernation_candidate_commit_release_and_wake_are_atomic_and_exact)
{
    auto database = create_session_database();
    auto store = MUST(SessionStore::create(*database));
    auto window = MUST(store->window_opened());
    auto url = parse_url("https://candidate.example/state"sv);
    auto tab = open_tab(*store, window, url.serialize());
    auto ticket = make_candidate_ticket(window, tab);
    auto live_source = make_release_snapshot(window, tab, url, TabLifecycle::Live, ticket.source_generation);
    MUST(store->save_tab_model_snapshot(window, live_source));
    auto history = make_snapshot({ "https://candidate.example/state"sv, "https://candidate.example/prior"sv });
    auto storage = make_candidate_storage_snapshot();
    auto pending = make_release_snapshot(window, tab, url, TabLifecycle::Hibernating, ticket.source_generation);
    auto pending_text = MUST(pending.encode());

    auto no_cookie_ticket = ticket;
    no_cookie_ticket.source_process.pidfs_inode = 0;
    EXPECT(store->commit_hibernation_candidate({ .tab_id = tab, .history = history, .url = url }, no_cookie_ticket, pending, history, storage).is_error());
    auto noncanonical_boot_ticket = ticket;
    noncanonical_boot_ticket.source_process.birth.boot_id = "ABCDEF01-2345-6789-ABCD-EF0123456789"_string;
    EXPECT(store->commit_hibernation_candidate({ .tab_id = tab, .history = history, .url = url }, noncanonical_boot_ticket, pending, history, storage).is_error());

    MUST(database->execute_raw("CREATE TRIGGER CandidateCommitFailure BEFORE INSERT ON TabHibernationCandidates BEGIN SELECT RAISE(ABORT, 'candidate insert failure'); END;"sv));
    EXPECT(store->commit_hibernation_candidate({ .tab_id = tab, .history = history, .url = url }, ticket, pending, history, storage).is_error());
    EXPECT_EQ(MUST(store->load_tab_model_snapshot(window)), Optional<String> { MUST(live_source.encode()) });
    EXPECT_EQ(count_entry_rows(*database, tab), 0);
    EXPECT(MUST(store->hibernation_candidates()).is_empty());
    MUST(database->execute_raw("DROP TRIGGER CandidateCommitFailure;"sv));

    MUST(store->commit_hibernation_candidate({ .tab_id = tab, .history = history, .url = url }, ticket, pending, history, storage));
    auto candidates = MUST(store->hibernation_candidates());
    EXPECT_EQ(candidates.size(), 1uz);
    EXPECT_EQ(candidates[0].ticket, ticket);
    EXPECT_EQ(candidates[0].phase, HibernationCandidatePhase::AwaitingRelease);
    EXPECT(candidates[0].history.has_value());
    EXPECT_EQ(candidates[0].history->entries.size(), history.entries.size());
    EXPECT_EQ(candidates[0].storage_revision, 1u);
    EXPECT_EQ(candidates[0].ticket.source_process.pidfs_inode, 0xfedcba9876543210ull);
    EXPECT_EQ(candidates[0].history_current_used_step_index, Optional<size_t> { history.current_used_step_index });
    auto restored_jar = MUST(StorageJar::create_from_session_storage_snapshot(candidates[0].session_storage));
    EXPECT_EQ(restored_jar->get_item(StorageEndpointType::SessionStorage, "https://candidate.example"_string, "key"_utf16), Optional<Utf16String> { "saved value"_utf16 });
    EXPECT_EQ(MUST(store->load_tab_model_snapshot(window)), Optional<String> { pending_text });
    EXPECT(store->tab_opened({ .window_id = window, .initial_url = url, .insertion_index = {}, .is_active = SessionStore::IsActive::No }).is_error());

    auto wrong_ticket = ticket;
    ++wrong_ticket.source_process.birth.child_id;
    auto wrong_cookie_ticket = ticket;
    wrong_cookie_ticket.source_process.pidfs_inode ^= 1;
    auto finalized = make_release_snapshot(window, tab, url, TabLifecycle::Hibernated, ticket.target_generation);
    EXPECT(store->finalize_hibernation_release(wrong_ticket, finalized).is_error());
    EXPECT(store->finalize_hibernation_release(wrong_cookie_ticket, finalized).is_error());
    MUST(store->finalize_hibernation_release(ticket, finalized));
    candidates = MUST(store->hibernation_candidates());
    EXPECT_EQ(candidates[0].phase, HibernationCandidatePhase::Hibernated);
    EXPECT(candidates[0].history.has_value());
    EXPECT(!MUST(store->load_tab_model_snapshot(window)).value().contains("Hibernating"sv));

    auto wake_pending = make_release_snapshot(window, tab, url, TabLifecycle::Loading, ticket.target_generation + 1);
    auto candidate_content = HibernationStorageContentIdentity { .revision = candidates[0].storage_revision, .digest = candidates[0].session_storage.digest };
    auto wrong_revision = candidate_content;
    ++wrong_revision.revision;
    EXPECT(store->begin_hibernation_wake(ticket, wrong_revision, 990, wake_pending).is_error());
    auto wrong_digest = candidate_content;
    wrong_digest.digest = "0000000000000000000000000000000000000000000000000000000000000000"_string;
    EXPECT(store->begin_hibernation_wake(ticket, wrong_digest, 990, wake_pending).is_error());
    EXPECT_EQ(MUST(store->hibernation_candidates())[0].phase, HibernationCandidatePhase::Hibernated);
    auto wake = MUST(store->begin_hibernation_wake(ticket, candidate_content, 991, wake_pending));
    candidates = MUST(store->hibernation_candidates());
    EXPECT_EQ(candidates[0].phase, HibernationCandidatePhase::PendingWake);
    EXPECT(candidates[0].history.has_value());
    EXPECT(!candidates[0].wake_process.has_value());
    EXPECT(!candidates[0].wake_page_id.has_value());
    EXPECT(store->bind_hibernation_wake_process(wake, ticket.source_process, 0).is_error());
    auto wake_process = HibernationVerifiedProcessIdentity { .birth = { .boot_id = "abcdef01-2345-6789-abcd-ef0123456789"_string, .pid = 4343, .start_time_ticks = 11200, .child_id = 78 }, .pidfs_inode = 0x80000000000000a1ull };
    auto wrong_wake_cookie = wake_process;
    wrong_wake_cookie.pidfs_inode ^= 1;
    MUST(store->bind_hibernation_wake_process(wake, wake_process, 9001));
    EXPECT(store->bind_hibernation_wake_process(wake, wrong_wake_cookie, 9001).is_error());
    candidates = MUST(store->hibernation_candidates());
    EXPECT(candidates[0].wake_process.has_value());
    EXPECT_EQ(candidates[0].wake_process->birth.boot_id, wake_process.birth.boot_id);
    EXPECT_EQ(candidates[0].wake_process->birth.pid, wake_process.birth.pid);
    EXPECT_EQ(candidates[0].wake_process->birth.start_time_ticks, wake_process.birth.start_time_ticks);
    EXPECT_EQ(candidates[0].wake_process->birth.child_id, wake_process.birth.child_id);
    EXPECT_EQ(candidates[0].wake_process->pidfs_inode, wake_process.pidfs_inode);
    EXPECT_EQ(candidates[0].wake_page_id, Optional<i64> { 9001 });
    EXPECT(store->abort_unbound_hibernation_wake(wake).is_error());
    EXPECT(store->finalize_hibernation_wake(wake, wrong_wake_cookie, 9001, make_release_snapshot(window, tab, url, TabLifecycle::Live, wake.target_generation)).is_error());
    MUST(database->execute_raw(ByteString::formatted("UPDATE TabHibernationCandidates SET storage_revision = 2 WHERE tab_id = {};", tab)));
    EXPECT(store->finalize_hibernation_wake(wake, wake_process, 9001, make_release_snapshot(window, tab, url, TabLifecycle::Live, wake.target_generation)).is_error());
    MUST(database->execute_raw(ByteString::formatted("UPDATE TabHibernationCandidates SET storage_revision = 1 WHERE tab_id = {};", tab)));
    auto live = make_release_snapshot(window, tab, url, TabLifecycle::Live, wake.target_generation);
    MUST(store->finalize_hibernation_wake(wake, wake_process, 9001, live));
    candidates = MUST(store->hibernation_candidates());
    EXPECT_EQ(candidates[0].phase, HibernationCandidatePhase::LiveCheckpoint);
    EXPECT(!candidates[0].history.has_value());
    EXPECT(!candidates[0].history_current_used_step_index.has_value());
    EXPECT_EQ(candidates[0].wake_page_id, Optional<i64> { 9001 });
    EXPECT(candidates[0].wake_process.has_value());
    EXPECT_EQ(candidates[0].wake_process->pidfs_inode, wake_process.pidfs_inode);
    EXPECT_EQ(MUST(StorageJar::create_from_session_storage_snapshot(candidates[0].session_storage))->get_item(StorageEndpointType::SessionStorage, "https://candidate.example"_string, "key"_utf16), Optional<Utf16String> { "saved value"_utf16 });

    auto current_history = make_snapshot({ "https://candidate.example/new-live-history"sv });
    MUST(store->commit_tab_state({ .tab_id = tab, .history = current_history, .url = url }));
    auto replacement_ticket = make_candidate_ticket(window, tab, wake.target_generation, 992);
    replacement_ticket.source_process = wake_process;
    replacement_ticket.source_page_id = 9001;
    auto replacement_pending = make_release_snapshot(window, tab, url, TabLifecycle::Hibernating, replacement_ticket.source_generation);
    auto replacement_storage = make_candidate_storage_snapshot("new checkpoint"sv);
    EXPECT(store->commit_hibernation_candidate({ .tab_id = tab, .history = history, .url = url }, replacement_ticket, replacement_pending, history, replacement_storage, wrong_ticket).is_error());
    auto wrong_source_ticket = replacement_ticket;
    ++wrong_source_ticket.source_process.birth.child_id;
    EXPECT(store->commit_hibernation_candidate({ .tab_id = tab, .history = history, .url = url }, wrong_source_ticket, replacement_pending, history, replacement_storage, ticket).is_error());
    auto wrong_source_cookie_ticket = replacement_ticket;
    wrong_source_cookie_ticket.source_process.pidfs_inode ^= 0x100;
    EXPECT(store->commit_hibernation_candidate({ .tab_id = tab, .history = history, .url = url }, wrong_source_cookie_ticket, replacement_pending, history, replacement_storage, ticket).is_error());
    auto wrong_source_page_ticket = replacement_ticket;
    ++wrong_source_page_ticket.source_page_id;
    EXPECT(store->commit_hibernation_candidate({ .tab_id = tab, .history = history, .url = url }, wrong_source_page_ticket, replacement_pending, history, replacement_storage, ticket).is_error());
    MUST(store->commit_hibernation_candidate({ .tab_id = tab, .history = history, .url = url }, replacement_ticket, replacement_pending, history, replacement_storage, ticket));
    candidates = MUST(store->hibernation_candidates());
    EXPECT_EQ(candidates.size(), 1uz);
    EXPECT_EQ(candidates[0].ticket, replacement_ticket);
    EXPECT_EQ(candidates[0].phase, HibernationCandidatePhase::AwaitingRelease);
    EXPECT_EQ(candidates[0].session_storage.digest, replacement_storage.digest);
}

TEST_CASE(v15_pidfs_cookie_columns_reject_numeric_affinity_and_preserve_decimal_hex_text)
{
    auto database = create_session_database();
    auto store = MUST(SessionStore::create(*database));
    auto window = MUST(store->window_opened());
    auto url = parse_url("https://candidate-cookie-affinity.example/"sv);
    auto tab = open_tab(*store, window, url.serialize());
    auto ticket = make_candidate_ticket(window, tab);
    auto live_source = make_release_snapshot(window, tab, url, TabLifecycle::Live, ticket.source_generation);
    MUST(store->save_tab_model_snapshot(window, live_source));
    auto history = make_snapshot({ "https://candidate-cookie-affinity.example/"sv });
    auto pending = make_release_snapshot(window, tab, url, TabLifecycle::Hibernating, ticket.source_generation);
    MUST(store->commit_hibernation_candidate({ .tab_id = tab, .history = history, .url = url }, ticket, pending, history, make_candidate_storage_snapshot()));
    auto hibernated = make_release_snapshot(window, tab, url, TabLifecycle::Hibernated, ticket.target_generation);
    MUST(store->finalize_hibernation_release(ticket, hibernated));

    EXPECT(database->execute_raw(ByteString::formatted("UPDATE TabHibernationCandidates SET source_pidfs_inode = 1234567890123456 WHERE tab_id = {};", tab)).is_error());
    EXPECT(database->execute_raw(ByteString::formatted("UPDATE TabHibernationCandidates SET source_pidfs_inode = 1234567890123456.0 WHERE tab_id = {};", tab)).is_error());
    constexpr u64 decimal_cookie = 0x1234567890123456ull;
    MUST(database->execute_raw(ByteString::formatted("UPDATE TabHibernationCandidates SET source_pidfs_inode = '1234567890123456' WHERE tab_id = {};", tab)));
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT typeof(source_pidfs_inode) = 'text' FROM TabHibernationCandidates WHERE tab_id = {};", tab))), 1);

    auto candidates = MUST(store->hibernation_candidates());
    EXPECT_EQ(candidates.size(), 1uz);
    EXPECT_EQ(candidates[0].ticket.source_process.pidfs_inode, decimal_cookie);
    auto rebound_ticket = candidates[0].ticket;
    auto content = HibernationStorageContentIdentity { .revision = candidates[0].storage_revision, .digest = candidates[0].session_storage.digest };
    auto wake_pending = make_release_snapshot(window, tab, url, TabLifecycle::Loading, rebound_ticket.target_generation + 1);
    auto wake = MUST(store->begin_hibernation_wake(rebound_ticket, content, 2201, wake_pending));
    auto wake_process = HibernationVerifiedProcessIdentity { .birth = { .boot_id = "abcdef01-2345-6789-abcd-ef0123456789"_string, .pid = 4343, .start_time_ticks = 11200, .child_id = 78 }, .pidfs_inode = 0x80000000000000a1ull };
    MUST(store->bind_hibernation_wake_process(wake, wake_process, 2202));
    EXPECT(database->execute_raw(ByteString::formatted("UPDATE TabHibernationCandidates SET wake_pidfs_inode = 1234567890123456 WHERE tab_id = {};", tab)).is_error());
    EXPECT(database->execute_raw(ByteString::formatted("UPDATE TabHibernationCandidates SET wake_pidfs_inode = 1234567890123456.0 WHERE tab_id = {};", tab)).is_error());
    MUST(database->execute_raw(ByteString::formatted("UPDATE TabHibernationCandidates SET wake_pidfs_inode = '1234567890123456' WHERE tab_id = {};", tab)));
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT typeof(wake_pidfs_inode) = 'text' FROM TabHibernationCandidates WHERE tab_id = {};", tab))), 1);
    candidates = MUST(store->hibernation_candidates());
    EXPECT_EQ(candidates.size(), 1uz);
    EXPECT(candidates[0].wake_process.has_value());
    EXPECT_EQ(candidates[0].wake_process->pidfs_inode, decimal_cookie);
}

TEST_CASE(hibernation_candidate_is_fail_closed_after_database_reopen)
{
    auto database_directory = ByteString::formatted("{}/ladybird-session-store-candidate-test-{}", Core::StandardPaths::tempfile_directory(), generate_random_uuid());
    MUST(Core::Directory::create(database_directory, Core::Directory::CreateDirectories::Yes));
    auto cleanup = ScopeGuard([&] { MUST(FileSystem::remove(database_directory, FileSystem::RecursionMode::Allowed)); });

    SessionWindowId window_id = 0;
    SessionTabId tab_id = 0;
    HibernationCandidateTicket ticket;
    String pending_text;
    {
        auto database = MUST(Database::Database::create(database_directory, "Sessions"sv, { .foreign_keys = Database::Database::ForeignKeys::Yes }));
        MUST(SessionStore::migrate_schema(*database));
        auto store = MUST(SessionStore::create(*database));
        auto window = MUST(store->window_opened());
        auto url = parse_url("https://candidate-reopen.example/state"sv);
        auto tab = open_tab(*store, window, url.serialize());
        window_id = window;
        tab_id = tab;
        ticket = make_candidate_ticket(window, tab, 12, 991);
        auto baseline = make_release_snapshot(window, tab, url, TabLifecycle::Live, ticket.source_generation);
        MUST(store->save_tab_model_snapshot(window, baseline));
        auto pending = make_release_snapshot(window, tab, url, TabLifecycle::Hibernating, ticket.source_generation);
        pending_text = MUST(pending.encode());
        auto history = make_snapshot({ "https://candidate-reopen.example/state"sv });
        MUST(store->commit_hibernation_candidate({ .tab_id = tab, .history = history, .url = url }, ticket, pending, history, make_candidate_storage_snapshot()));
    }
    {
        auto database = MUST(Database::Database::create(database_directory, "Sessions"sv, { .foreign_keys = Database::Database::ForeignKeys::Yes }));
        EXPECT(SessionStore::migrate_schema(*database).is_error());
        EXPECT_EQ(MUST(database->schema_version("Sessions"sv)), Optional<u32> { 15u });
        EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT COUNT(*) FROM TabHibernationCandidates WHERE tab_id = {} AND window_id = {} AND source_generation = 12 AND target_generation = 13 AND operation_nonce = 991 AND phase = 0;", tab_id, window_id))), 1);
        EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT COUNT(*) FROM SessionTabs WHERE id = {} AND session_id = {};", tab_id, window_id))), 1);
        auto snapshot = MUST(database->prepare_statement(MUST(String::formatted("SELECT tab_model_snapshot FROM Sessions WHERE id = {}", window_id))));
        String actual;
        database->execute_statement(snapshot, [&](auto id) -> ErrorOr<void> { actual = database->result_column<String>(id, 0); return {}; });
        EXPECT_EQ(actual, pending_text);
        EXPECT(SessionStore::create(*database).is_error());
        EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT COUNT(*) FROM TabHibernationCandidates WHERE tab_id = {} AND operation_nonce = 991;", tab_id))), 1);
    }
}

TEST_CASE(hibernation_candidate_reader_pages_metadata_and_loads_one_exact_candidate)
{
    auto database = create_session_database();
    auto store = MUST(SessionStore::create(*database));
    constexpr size_t candidate_count = 240;
    Vector<SessionTabId> tab_ids;
    for (size_t index = 0; index < candidate_count; ++index) {
        auto window = MUST(store->window_opened());
        auto url_string = MUST(String::formatted("https://reader-{}.example/state"sv, index));
        auto url = parse_url(url_string.bytes_as_string_view());
        auto tab = open_tab(*store, window, url.serialize());
        tab_ids.append(tab);
        auto ticket = make_candidate_ticket(window, tab, 3, index + 1);
        auto live = make_release_snapshot(window, tab, url, TabLifecycle::Live, ticket.source_generation);
        MUST(store->save_tab_model_snapshot(window, live));
        auto pending = make_release_snapshot(window, tab, url, TabLifecycle::Hibernating, ticket.source_generation);
        auto serialized_url = url.serialize();
        auto history = make_snapshot({ serialized_url.bytes_as_string_view() });
        MUST(store->commit_hibernation_candidate({ .tab_id = tab, .history = history, .url = url }, ticket, pending, history, make_candidate_storage_snapshot()));
        auto hibernated = make_release_snapshot(window, tab, url, TabLifecycle::Hibernated, ticket.target_generation);
        MUST(store->finalize_hibernation_release(ticket, hibernated));
    }

    auto reader = MUST(SessionStore::HibernationCandidateReader::open(database));
    EXPECT_EQ(MUST(database->schema_version("Sessions"sv)), Optional<u32> { 15u });
    EXPECT(reader->read_page({}, 0).is_error());
    EXPECT(reader->read_page({}, 101).is_error());
    EXPECT(reader->read_page(-1, 10).is_error());

    auto first_page = MUST(reader->read_page({}, 23));
    EXPECT_EQ(first_page.candidates.size(), 23uz);
    EXPECT_EQ(first_page.next_cursor, Optional<SessionTabId> { first_page.candidates.last().ticket.tab_id });
    EXPECT_EQ(first_page.candidates[0].ticket.tab_id, 1);
    auto first_loaded = MUST(reader->load(first_page.candidates[0]));
    EXPECT_EQ(first_loaded.candidate.ticket.tab_id, 1);
    auto selected = first_page.candidates[5];
    auto loaded = MUST(reader->load(selected));
    EXPECT_EQ(loaded.candidate.ticket, selected.ticket);
    EXPECT_EQ(loaded.candidate.phase, HibernationCandidatePhase::Hibernated);
    EXPECT(loaded.candidate.history.has_value());
    EXPECT_EQ(loaded.candidate.history->current_used_step_index, selected.history_current_used_step_index.value());
    EXPECT_EQ(loaded.current_window_topology.window_id, selected.ticket.window_id);

    auto update_revision_sql = MUST(String::formatted("UPDATE TabHibernationCandidates SET storage_revision = storage_revision + 1 WHERE tab_id = {};"sv, selected.ticket.tab_id));
    MUST(database->execute_raw(update_revision_sql.bytes_as_string_view()));
    EXPECT(reader->load(selected).is_error());
    auto refreshed_content_page = MUST(reader->read_page(selected.ticket.tab_id - 1, 1));
    EXPECT_EQ(refreshed_content_page.candidates.size(), 1uz);
    selected = refreshed_content_page.candidates[0];
    EXPECT_EQ(selected.content_identity.revision, loaded.candidate.storage_revision + 1);
    auto refreshed_content_load = MUST(reader->load(selected));
    EXPECT_EQ(refreshed_content_load.candidate.storage_revision, selected.content_identity.revision);

    // Deleting a row after the cursor is selected does not shift or duplicate later keyset pages.
    auto deleted_tab = tab_ids[40];
    MUST(store->tab_closed({ .tab_id = deleted_tab, .closed_at = UnixDateTime::now() }));
    Vector<SessionTabId> observed;
    for (auto cursor = first_page.next_cursor; cursor.has_value();) {
        auto next_page = MUST(reader->read_page(cursor, 17));
        for (auto const& candidate : next_page.candidates)
            observed.append(candidate.ticket.tab_id);
        if (!next_page.next_cursor.has_value())
            break;
        cursor = next_page.next_cursor;
    }
    for (auto tab : observed)
        EXPECT(tab != deleted_tab);
    for (size_t index = 1; index < observed.size(); ++index)
        EXPECT(observed[index - 1] < observed[index]);
    EXPECT_EQ(observed.size(), candidate_count - 23 - 1);

    // A real phase/owner transition invalidates the selected summary. A freshly selected summary still loads.
    auto selected_url_text = MUST(String::formatted("https://reader-{}.example/state"sv, selected.ticket.window_id - 1));
    auto selected_url = parse_url(selected_url_text.bytes_as_string_view());
    auto wake_pending = make_release_snapshot(selected.ticket.window_id, selected.ticket.tab_id, selected_url, TabLifecycle::Loading, selected.ticket.target_generation + 1);
    auto wake = MUST(store->begin_hibernation_wake(selected.ticket, selected.content_identity, 9001, wake_pending));
    auto wake_process = selected.ticket.source_process;
    MUST(store->bind_hibernation_wake_process(wake, wake_process, selected.ticket.source_page_id + 1));
    EXPECT(reader->load(selected).is_error());
    auto refreshed_page = MUST(reader->read_page(selected.ticket.tab_id - 1, 1));
    EXPECT_EQ(refreshed_page.candidates.size(), 1uz);
    EXPECT_EQ(refreshed_page.candidates[0].phase, HibernationCandidatePhase::PendingWake);
    auto refreshed_load = MUST(reader->load(refreshed_page.candidates[0]));
    EXPECT(refreshed_load.candidate.wake_process.has_value());
    EXPECT_EQ(refreshed_load.candidate.wake_process->pidfs_inode, wake_process.pidfs_inode);
    EXPECT(SessionStore::create(*database).is_error());

    MUST(database->execute_raw("PRAGMA ignore_check_constraints = ON; UPDATE TabHibernationCandidates SET storage_payload = zeroblob(length(storage_payload)) WHERE tab_id = 10;"sv));
    auto bounded_but_corrupt_page = MUST(reader->read_page({}, 23));
    auto corrupt_summary = bounded_but_corrupt_page.candidates.find_if([](auto const& candidate) { return candidate.ticket.tab_id == 10; });
    EXPECT(corrupt_summary != bounded_but_corrupt_page.candidates.end());
    if (corrupt_summary != bounded_but_corrupt_page.candidates.end())
        EXPECT(reader->load(*corrupt_summary).is_error());
    MUST(database->execute_raw("UPDATE TabHibernationCandidates SET storage_payload = 'not-a-blob' WHERE tab_id = 10;"sv));
    EXPECT(reader->read_page({}, 23).is_error());
}

TEST_CASE(retained_hibernation_storage_key_clear_is_exact_and_invalidates_old_content)
{
    auto database = create_session_database();
    auto store = MUST(SessionStore::create(*database));
    auto window = MUST(store->window_opened());
    auto url = parse_url("https://candidate.example/state"sv);
    auto tab = open_tab(*store, window, url.serialize());
    auto ticket = make_candidate_ticket(window, tab, 8, 901);
    MUST(store->save_tab_model_snapshot(window, make_release_snapshot(window, tab, url, TabLifecycle::Live, ticket.source_generation)));
    auto history = make_snapshot({ "https://candidate.example/state"sv });
    MUST(store->commit_hibernation_candidate({ .tab_id = tab, .history = history, .url = url }, ticket, make_release_snapshot(window, tab, url, TabLifecycle::Hibernating, ticket.source_generation), history, make_candidate_storage_snapshot()));
    MUST(store->finalize_hibernation_release(ticket, make_release_snapshot(window, tab, url, TabLifecycle::Hibernated, ticket.target_generation)));

    auto reader = MUST(SessionStore::HibernationCandidateReader::open(database));
    auto summary = MUST(reader->read_page({}, 1)).candidates[0];
    auto other_window = MUST(store->window_opened());
    auto other_tab = open_tab(*store, other_window, url.serialize());
    auto other_ticket = make_candidate_ticket(other_window, other_tab, 18, 902);
    auto other_history = make_snapshot({ "https://candidate.example/state"sv });
    MUST(store->save_tab_model_snapshot(other_window, make_release_snapshot(other_window, other_tab, url, TabLifecycle::Live, other_ticket.source_generation)));
    MUST(store->commit_hibernation_candidate({ .tab_id = other_tab, .history = other_history, .url = url }, other_ticket, make_release_snapshot(other_window, other_tab, url, TabLifecycle::Hibernating, other_ticket.source_generation), other_history, make_candidate_storage_snapshot()));
    EXPECT_EQ(MUST(store->clear_hibernation_candidate_storage_key(tab, "https://missing.example"_string)), 0uz);
    EXPECT_EQ(MUST(store->clear_hibernation_candidate_storage_key(tab, "https://candidate.example"_string)), 1uz);
    EXPECT(reader->load(summary).is_error());
    auto refreshed = MUST(reader->read_page({}, 1)).candidates[0];
    EXPECT_EQ(refreshed.phase, HibernationCandidatePhase::Hibernated);
    EXPECT_EQ(refreshed.content_identity.revision, summary.content_identity.revision + 1);
    auto loaded = MUST(reader->load(refreshed));
    auto restored = MUST(StorageJar::create_from_session_storage_snapshot(loaded.candidate.session_storage));
    EXPECT(restored->get_all_items(StorageEndpointType::SessionStorage, "https://candidate.example"_string).is_empty());
    EXPECT_EQ(MUST(store->clear_hibernation_candidate_storage_key(tab, "https://candidate.example"_string)), 0uz);
    EXPECT_EQ(MUST(store->clear_hibernation_candidate_storage_key(tab + 1000, "https://candidate.example"_string)), 0uz);
    auto all_candidates = MUST(store->hibernation_candidates());
    auto other_candidate = all_candidates.find_if([&](auto const& candidate) { return candidate.ticket.tab_id == other_tab; });
    VERIFY(other_candidate != all_candidates.end());
    auto other_jar = MUST(StorageJar::create_from_session_storage_snapshot(other_candidate->session_storage));
    EXPECT_EQ(other_jar->get_all_items(StorageEndpointType::SessionStorage, "https://candidate.example"_string).size(), 1uz);
    EXPECT(store->clear_hibernation_candidate_storage_key(0, "https://candidate.example"_string).is_error());
    EXPECT(store->clear_hibernation_candidate_storage_key(tab, ""_string).is_error());
}

TEST_CASE(session_store_loads_only_the_exact_requested_hibernation_candidate)
{
    auto database = create_session_database();
    auto store = MUST(SessionStore::create(*database));

    auto create_candidate = [&](StringView host, u64 generation, u64 nonce) {
        auto window = MUST(store->window_opened());
        auto url_text = MUST(String::formatted("https://{}/state"sv, host));
        auto url = parse_url(url_text.bytes_as_string_view());
        auto tab = open_tab(*store, window, url.serialize());
        auto ticket = make_candidate_ticket(window, tab, generation, nonce);
        auto history = make_snapshot({ url.serialize().bytes_as_string_view() });
        MUST(store->save_tab_model_snapshot(window, make_release_snapshot(window, tab, url, TabLifecycle::Live, ticket.source_generation)));
        MUST(store->commit_hibernation_candidate({ .tab_id = tab, .history = history, .url = url }, ticket, make_release_snapshot(window, tab, url, TabLifecycle::Hibernating, ticket.source_generation), history, make_candidate_storage_snapshot()));
        MUST(store->finalize_hibernation_release(ticket, make_release_snapshot(window, tab, url, TabLifecycle::Hibernated, ticket.target_generation)));
        return tab;
    };

    auto first_tab = create_candidate("one-candidate.example"sv, 4, 1001);
    auto missing_tab = MUST(store->reserve_untracked_tab_id());
    auto later_tab = create_candidate("later-candidate.example"sv, 8, 1002);
    EXPECT_EQ(missing_tab, first_tab + 1);
    EXPECT_EQ(later_tab, missing_tab + 1);

    EXPECT(store->load_hibernation_candidate(0).is_error());
    EXPECT(store->load_hibernation_candidate(-1).is_error());
    auto first = MUST(store->load_hibernation_candidate(first_tab));
    ASSERT(first.has_value());
    EXPECT_EQ(first->candidate.ticket.tab_id, first_tab);
    auto later = MUST(store->load_hibernation_candidate(later_tab));
    ASSERT(later.has_value());
    EXPECT_EQ(later->candidate.ticket.tab_id, later_tab);
    EXPECT_EQ(later->current_window_topology.window_id, later->candidate.ticket.window_id);

    // The bounded one-row page may contain the next candidate, but an untracked ID must not return it.
    auto missing = MUST(store->load_hibernation_candidate(missing_tab));
    EXPECT(!missing.has_value());

    auto transient_store = SessionStore::create();
    EXPECT(transient_store->load_hibernation_candidate(first_tab).is_error());
}

TEST_CASE(retained_hibernation_storage_since_clear_preserves_each_candidate_phase)
{
    auto database = create_session_database();
    auto store = MUST(SessionStore::create(*database));
    Vector<SessionTabId> tab_ids;
    Vector<HibernationCandidatePhase> phases;
    Optional<HibernationWakeTicket> bound_pending_wake;
    for (size_t index = 0; index < 5; ++index) {
        auto window = MUST(store->window_opened());
        auto url_text = MUST(String::formatted("https://phase-{}.example/state"sv, index));
        auto url = parse_url(url_text.bytes_as_string_view());
        auto tab = open_tab(*store, window, url.serialize());
        tab_ids.append(tab);
        auto ticket = make_candidate_ticket(window, tab, 30 + index * 3, 1000 + index);
        auto live = make_release_snapshot(window, tab, url, TabLifecycle::Live, ticket.source_generation);
        MUST(store->save_tab_model_snapshot(window, live));
        auto history = make_snapshot({ url_text.bytes_as_string_view() });
        MUST(store->commit_hibernation_candidate({ .tab_id = tab, .history = history, .url = url }, ticket, make_release_snapshot(window, tab, url, TabLifecycle::Hibernating, ticket.source_generation), history, make_candidate_storage_snapshot()));
        auto phase = HibernationCandidatePhase::AwaitingRelease;
        if (index >= 1) {
            MUST(store->finalize_hibernation_release(ticket, make_release_snapshot(window, tab, url, TabLifecycle::Hibernated, ticket.target_generation)));
            phase = HibernationCandidatePhase::Hibernated;
        }
        if (index >= 2) {
            auto candidate = MUST(store->hibernation_candidates());
            auto selected = candidate.find_if([&](auto const& record) { return record.ticket.tab_id == tab; });
            VERIFY(selected != candidate.end());
            auto wake_pending = make_release_snapshot(window, tab, url, TabLifecycle::Loading, ticket.target_generation + 1);
            auto wake = MUST(store->begin_hibernation_wake(ticket, { .revision = selected->storage_revision, .digest = selected->session_storage.digest }, 7000 + index, wake_pending));
            phase = HibernationCandidatePhase::PendingWake;
            if (index >= 3) {
                MUST(store->bind_hibernation_wake_process(wake, ticket.source_process, ticket.source_page_id + 1));
                if (index == 3)
                    bound_pending_wake = wake;
                else {
                    auto final = make_release_snapshot(window, tab, url, TabLifecycle::Live, ticket.target_generation + 1);
                    MUST(store->finalize_hibernation_wake(wake, ticket.source_process, ticket.source_page_id + 1, final));
                    phase = HibernationCandidatePhase::LiveCheckpoint;
                }
            }
        }
        phases.append(phase);
    }

    EXPECT_EQ(MUST(store->clear_hibernation_candidate_storage_since(UnixDateTime::latest())), 0uz);
    auto pre_clear_candidates = MUST(store->hibernation_candidates());
    auto stale_hibernated = pre_clear_candidates.find_if([&](auto const& record) { return record.phase == HibernationCandidatePhase::Hibernated; });
    VERIFY(stale_hibernated != pre_clear_candidates.end());
    auto stale_ticket = stale_hibernated->ticket;
    auto stale_content = HibernationStorageContentIdentity { stale_hibernated->storage_revision, stale_hibernated->session_storage.digest };
    auto stale_url = parse_url("https://phase-1.example/state"sv);
    EXPECT_EQ(MUST(store->clear_hibernation_candidate_storage_since(UnixDateTime::epoch())), 5uz);
    auto stale_pending = make_release_snapshot(stale_ticket.window_id, stale_ticket.tab_id, stale_url, TabLifecycle::Loading, stale_ticket.target_generation + 1);
    EXPECT(store->begin_hibernation_wake(stale_ticket, stale_content, 8888, stale_pending).is_error());
    VERIFY(bound_pending_wake.has_value());
    auto stale_final = make_release_snapshot(bound_pending_wake->candidate.window_id, bound_pending_wake->candidate.tab_id, parse_url("https://phase-3.example/state"sv), TabLifecycle::Live, bound_pending_wake->target_generation);
    EXPECT(store->finalize_hibernation_wake(*bound_pending_wake, bound_pending_wake->candidate.source_process, bound_pending_wake->candidate.source_page_id + 1, stale_final).is_error());
    auto records = MUST(store->hibernation_candidates());
    EXPECT_EQ(records.size(), 5uz);
    for (auto const& record : records) {
        auto phase_index = tab_ids.find_first_index(record.ticket.tab_id);
        VERIFY(phase_index.has_value());
        EXPECT_EQ(record.phase, phases[*phase_index]);
        auto jar = MUST(StorageJar::create_from_session_storage_snapshot(record.session_storage));
        EXPECT(jar->get_all_items(StorageEndpointType::SessionStorage, "https://candidate.example"_string).is_empty());
    }
    EXPECT_EQ(MUST(store->clear_hibernation_candidate_storage_since(UnixDateTime::latest())), 0uz);
}

TEST_CASE(retained_hibernation_storage_clear_rolls_back_prior_rows_on_later_corrupt_payload)
{
    auto database = create_session_database();
    auto store = MUST(SessionStore::create(*database));
    Vector<SessionTabId> tabs;
    for (size_t index = 0; index < 2; ++index) {
        auto window = MUST(store->window_opened());
        auto url_text = MUST(String::formatted("https://rollback-{}.example/state"sv, index));
        auto url = parse_url(url_text.bytes_as_string_view());
        auto tab = open_tab(*store, window, url.serialize());
        tabs.append(tab);
        auto ticket = make_candidate_ticket(window, tab, 40, 2000 + index);
        auto history = make_snapshot({ url_text.bytes_as_string_view() });
        MUST(store->save_tab_model_snapshot(window, make_release_snapshot(window, tab, url, TabLifecycle::Live, ticket.source_generation)));
        MUST(store->commit_hibernation_candidate({ .tab_id = tab, .history = history, .url = url }, ticket, make_release_snapshot(window, tab, url, TabLifecycle::Hibernating, ticket.source_generation), history, make_candidate_storage_snapshot()));
    }
    auto first_before = MUST(store->hibernation_candidates())[0];
    auto first_payload_hex = [&] {
        auto statement = MUST(database->prepare_statement(ByteString::formatted("SELECT hex(storage_payload) AS payload_hex FROM TabHibernationCandidates WHERE tab_id = {};", tabs[0])));
        String value;
        MUST(database->try_execute_bound_statement(statement, [](auto&) -> ErrorOr<void> { return {}; }, [&](Database::ResultRow& row) -> ErrorOr<void> {
            value = TRY(row.read_text("payload_hex"sv, SessionStorageSnapshot::maximum_serialized_bytes * 2));
            return {};
        }));
        return value;
    }();
    MUST(database->execute_raw(ByteString::formatted("UPDATE TabHibernationCandidates SET storage_payload = zeroblob(length(storage_payload)) WHERE tab_id = {};", tabs[1])));
    EXPECT(store->clear_hibernation_candidate_storage_since(UnixDateTime::epoch()).is_error());
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT storage_revision FROM TabHibernationCandidates WHERE tab_id = {};", tabs[0]))), static_cast<i64>(first_before.storage_revision));
    auto first_payload_after = [&] {
        auto statement = MUST(database->prepare_statement(ByteString::formatted("SELECT hex(storage_payload) AS payload_hex FROM TabHibernationCandidates WHERE tab_id = {};", tabs[0])));
        String value;
        MUST(database->try_execute_bound_statement(statement, [](auto&) -> ErrorOr<void> { return {}; }, [&](Database::ResultRow& row) -> ErrorOr<void> {
            value = TRY(row.read_text("payload_hex"sv, SessionStorageSnapshot::maximum_serialized_bytes * 2));
            return {};
        }));
        return value;
    }();
    EXPECT_EQ(first_payload_after, first_payload_hex);
}

TEST_CASE(retained_hibernation_storage_clear_refuses_revision_overflow_atomically)
{
    auto database = create_session_database();
    auto store = MUST(SessionStore::create(*database));
    auto window = MUST(store->window_opened());
    auto url = parse_url("https://overflow.example/state"sv);
    auto tab = open_tab(*store, window, url.serialize());
    auto ticket = make_candidate_ticket(window, tab, 50, 3001);
    auto history = make_snapshot({ "https://overflow.example/state"sv });
    MUST(store->save_tab_model_snapshot(window, make_release_snapshot(window, tab, url, TabLifecycle::Live, ticket.source_generation)));
    MUST(store->commit_hibernation_candidate({ .tab_id = tab, .history = history, .url = url }, ticket, make_release_snapshot(window, tab, url, TabLifecycle::Hibernating, ticket.source_generation), history, make_candidate_storage_snapshot()));
    MUST(database->execute_raw(ByteString::formatted("UPDATE TabHibernationCandidates SET storage_revision = {} WHERE tab_id = {};", NumericLimits<i64>::max(), tab)));
    EXPECT(store->clear_hibernation_candidate_storage_key(tab, "https://candidate.example"_string).is_error());
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT storage_revision FROM TabHibernationCandidates WHERE tab_id = {};", tab))), NumericLimits<i64>::max());
    EXPECT(MUST(store->hibernation_candidates())[0].session_storage.payload.size() > 12);
}

TEST_CASE(retained_hibernation_storage_clear_does_not_skip_nonpositive_candidate_ids)
{
    auto database = create_session_database();
    auto store = MUST(SessionStore::create(*database));
    auto window = MUST(store->window_opened());
    auto url = parse_url("https://negative-id.example/state"sv);
    auto tab = open_tab(*store, window, url.serialize());
    auto ticket = make_candidate_ticket(window, tab, 60, 4001);
    auto history = make_snapshot({ "https://negative-id.example/state"sv });
    MUST(store->save_tab_model_snapshot(window, make_release_snapshot(window, tab, url, TabLifecycle::Live, ticket.source_generation)));
    MUST(store->commit_hibernation_candidate({ .tab_id = tab, .history = history, .url = url }, ticket, make_release_snapshot(window, tab, url, TabLifecycle::Hibernating, ticket.source_generation), history, make_candidate_storage_snapshot()));
    MUST(database->execute_raw("PRAGMA foreign_keys = OFF;"sv));
    MUST(database->execute_raw(ByteString::formatted("UPDATE TabHibernationCandidates SET tab_id = -{} WHERE tab_id = {};", tab, tab)));
    MUST(database->execute_raw("PRAGMA foreign_keys = ON;"sv));
    EXPECT(store->clear_hibernation_candidate_storage_since(UnixDateTime::epoch()).is_error());
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM TabHibernationCandidates WHERE tab_id < 0;"_string), 1);
}

TEST_CASE(retained_hibernation_storage_item_delete_is_exact_and_preserves_untouched_content)
{
    auto database = create_session_database();
    auto store = MUST(SessionStore::create(*database));
    auto url = parse_url("https://candidate.example/state"sv);
    auto first_window = MUST(store->window_opened());
    auto first_tab = open_tab(*store, first_window, url.serialize());
    auto first_ticket = make_candidate_ticket(first_window, first_tab, 70, 5001);
    auto first_history = make_snapshot({ "https://candidate.example/state"sv });
    MUST(store->save_tab_model_snapshot(first_window, make_release_snapshot(first_window, first_tab, url, TabLifecycle::Live, first_ticket.source_generation)));
    auto first_storage = make_item_delete_candidate_storage_snapshot();
    MUST(store->commit_hibernation_candidate({ .tab_id = first_tab, .history = first_history, .url = url }, first_ticket, make_release_snapshot(first_window, first_tab, url, TabLifecycle::Hibernating, first_ticket.source_generation), first_history, first_storage));

    auto second_window = MUST(store->window_opened());
    auto second_tab = open_tab(*store, second_window, url.serialize());
    auto second_ticket = make_candidate_ticket(second_window, second_tab, 80, 5002);
    auto second_history = make_snapshot({ "https://candidate.example/state"sv });
    MUST(store->save_tab_model_snapshot(second_window, make_release_snapshot(second_window, second_tab, url, TabLifecycle::Live, second_ticket.source_generation)));
    auto second_storage = make_item_delete_candidate_storage_snapshot();
    MUST(store->commit_hibernation_candidate({ .tab_id = second_tab, .history = second_history, .url = url }, second_ticket, make_release_snapshot(second_window, second_tab, url, TabLifecycle::Hibernating, second_ticket.source_generation), second_history, second_storage));

    auto reader = MUST(SessionStore::HibernationCandidateReader::open(database));
    auto original_summary = MUST(reader->read_page({}, 1)).candidates[0];
    auto expected_jar = MUST(StorageJar::create_from_session_storage_snapshot(first_storage));
    expected_jar->remove_item(StorageEndpointType::SessionStorage, "https://candidate.example"_string, "remove"_utf16);
    auto expected_storage = MUST(expected_jar->snapshot_session_storage());

    EXPECT_EQ(MUST(store->remove_hibernation_candidate_storage_item(first_tab, "https://candidate.example"_string, "remove"_utf16)), 1uz);
    EXPECT(reader->load(original_summary).is_error());
    auto updated_page = MUST(reader->read_page({}, 1));
    auto updated_summary = updated_page.candidates[0];
    EXPECT_EQ(updated_summary.content_identity.revision, original_summary.content_identity.revision + 1);
    auto updated = MUST(reader->load(updated_summary));
    EXPECT_EQ(updated.candidate.session_storage.payload.size(), expected_storage.payload.size());
    EXPECT(__builtin_memcmp(updated.candidate.session_storage.payload.bytes().data(), expected_storage.payload.bytes().data(), expected_storage.payload.size()) == 0);
    auto updated_jar = MUST(StorageJar::create_from_session_storage_snapshot(updated.candidate.session_storage));
    EXPECT_EQ(updated_jar->get_item(StorageEndpointType::SessionStorage, "https://candidate.example"_string, ""_utf16), Optional<Utf16String> { "empty-key value"_utf16 });
    EXPECT_EQ(updated_jar->get_item(StorageEndpointType::SessionStorage, "https://candidate.example"_string, "remove"_utf16), Optional<Utf16String> {});
    EXPECT_EQ(updated_jar->get_item(StorageEndpointType::SessionStorage, "https://candidate.example"_string, "keep"_utf16), Optional<Utf16String> { "keep me"_utf16 });
    EXPECT_EQ(updated_jar->get_item(StorageEndpointType::SessionStorage, "https://candidate.example"_string, "other"_utf16), Optional<Utf16String> { "other value"_utf16 });
    EXPECT_EQ(MUST(store->remove_hibernation_candidate_storage_item(first_tab, "https://candidate.example"_string, "remove"_utf16)), 0uz);
    auto unchanged_summary = MUST(reader->read_page({}, 1)).candidates[0];
    EXPECT_EQ(unchanged_summary.content_identity, updated_summary.content_identity);
    EXPECT_EQ(MUST(store->remove_hibernation_candidate_storage_item(first_tab, "https://candidate.example"_string, ""_utf16)), 1uz);
    auto after_empty_key = MUST(reader->load(MUST(reader->read_page({}, 1)).candidates[0]));
    auto empty_key_removed = MUST(StorageJar::create_from_session_storage_snapshot(after_empty_key.candidate.session_storage));
    EXPECT_EQ(empty_key_removed->get_item(StorageEndpointType::SessionStorage, "https://candidate.example"_string, ""_utf16), Optional<Utf16String> {});

    auto all_candidates = MUST(store->hibernation_candidates());
    auto sibling = all_candidates.find_if([&](auto const& candidate) { return candidate.ticket.tab_id == second_tab; });
    VERIFY(sibling != all_candidates.end());
    auto sibling_jar = MUST(StorageJar::create_from_session_storage_snapshot(sibling->session_storage));
    EXPECT_EQ(sibling->storage_revision, 1u);
    EXPECT_EQ(sibling_jar->get_item(StorageEndpointType::SessionStorage, "https://candidate.example"_string, "remove"_utf16), Optional<Utf16String> { "remove me"_utf16 });

    EXPECT(store->remove_hibernation_candidate_storage_item(0, "https://candidate.example"_string, "remove"_utf16).is_error());
    EXPECT(store->remove_hibernation_candidate_storage_item(first_tab, ""_string, "remove"_utf16).is_error());
    EXPECT_EQ(MUST(store->remove_hibernation_candidate_storage_item(first_tab + 1000, "https://candidate.example"_string, "remove"_utf16)), 0uz);
    auto oversized_key = Utf16String::repeated('x', SessionStorageSnapshot::maximum_serialized_bytes / sizeof(u16) + 1);
    auto transient_store = SessionStore::create();
    EXPECT(transient_store->remove_hibernation_candidate_storage_item(1, "https://candidate.example"_string, oversized_key).is_error());
}

TEST_CASE(hibernation_candidates_block_active_mutation_but_stable_candidates_follow_tab_moves)
{
    auto database = create_session_database();
    auto store = MUST(SessionStore::create(*database));
    auto source = MUST(store->window_opened());
    auto target = MUST(store->window_opened());
    auto unrelated = open_tab(*store, target, "https://candidate-unrelated.example/"sv);
    auto url = parse_url("https://candidate-move.example/current"sv);
    auto tab = open_tab(*store, source, url.serialize());
    auto ticket = make_candidate_ticket(source, tab, 5, 88);
    auto live = make_release_snapshot(source, tab, url, TabLifecycle::Live, ticket.source_generation);
    MUST(store->save_tab_model_snapshot(source, live));
    auto history = make_snapshot({ "https://candidate-move.example/prior"sv, "https://candidate-move.example/current"sv });
    auto pending = make_release_snapshot(source, tab, url, TabLifecycle::Hibernating, ticket.source_generation);
    MUST(store->commit_hibernation_candidate({ .tab_id = tab, .history = history, .url = url }, ticket, pending, history, make_candidate_storage_snapshot()));
    EXPECT(database->execute_raw(ByteString::formatted("UPDATE SessionTabs SET session_id = {}, tab_ordinal = 1 WHERE id = {};", source, unrelated)).is_error());
    EXPECT(database->execute_raw(ByteString::formatted("UPDATE Sessions SET tab_model_snapshot = NULL WHERE id = {};", source)).is_error());
    EXPECT_EQ(MUST(store->load_tab_model_snapshot(source)).value(), MUST(pending.encode()));
    EXPECT(database->execute_raw("INSERT INTO SessionTabs (id, session_id, tab_ordinal, active_url, current_used_step_index, pinned) VALUES (9999, 1, 1, 'https://direct-sql.example/', 0, 0);"sv).is_error());
    EXPECT(store->tab_closed({ .tab_id = tab, .closed_at = UnixDateTime::now() }).is_error());

    auto hibernated = make_release_snapshot(source, tab, url, TabLifecycle::Hibernated, ticket.target_generation);
    MUST(store->finalize_hibernation_release(ticket, hibernated));

    // The candidate history/index are independent of the mutable live SessionTabs history rows.
    MUST(database->execute_raw(ByteString::formatted("UPDATE SessionTabs SET current_used_step_index = 0 WHERE id = {}", tab)));
    auto candidates = MUST(store->hibernation_candidates());
    EXPECT_EQ(candidates[0].history_current_used_step_index, Optional<size_t> { 1 });
    EXPECT(candidates[0].history.has_value());
    EXPECT_EQ(candidates[0].history->current_used_step_index, 1uz);

    TabModel target_model;
    MUST(target_model.insert_tab({ .id = unrelated, .window_id = target, .title = "unrelated"_string, .url = parse_url("https://candidate-unrelated.example/"sv) }));
    MUST(target_model.insert_tab({ .id = tab, .window_id = target, .title = "candidate"_string, .url = url, .lifecycle = TabLifecycle::Hibernated, .generation = ticket.target_generation }));
    auto target_snapshot = MUST(TabModelSnapshot::capture(target_model, target));
    SessionStore::WindowTopologyCommit source_commit {
        .id = source,
        .ordered_tabs = {},
        .active_tab = {},
        .snapshot = make_tab_model_snapshot(source, {}),
    };
    SessionStore::WindowTopologyCommit target_commit {
        .id = target,
        .ordered_tabs = { unrelated, tab },
        .active_tab = {},
        .snapshot = target_snapshot,
    };
    MUST(store->transfer_tabs_and_commit_topology({ tab }, source_commit, target_commit));
    candidates = MUST(store->hibernation_candidates());
    EXPECT_EQ(candidates.size(), 1uz);
    EXPECT_EQ(candidates[0].ticket.window_id, target);
    EXPECT_EQ(candidates[0].ticket.tab_id, tab);
    EXPECT_EQ(candidates[0].phase, HibernationCandidatePhase::Hibernated);
    EXPECT_EQ(candidates[0].history_current_used_step_index, Optional<size_t> { 1 });
    EXPECT_EQ(candidates[0].history->current_used_step_index, 1uz);
    MUST(store->tab_closed({ .tab_id = tab, .closed_at = UnixDateTime::now() }));
    EXPECT(MUST(store->hibernation_candidates()).is_empty());
}

TEST_CASE(closing_a_window_retains_stable_hibernation_candidates_for_startup)
{
    auto database = create_session_database();
    auto store = MUST(SessionStore::create(*database));
    auto window = MUST(store->window_opened());
    auto url = parse_url("https://candidate-window-close.example/"sv);
    auto tab = open_tab(*store, window, url.serialize());
    auto ticket = make_candidate_ticket(window, tab, 8, 108);
    auto live = make_release_snapshot(window, tab, url, TabLifecycle::Live, ticket.source_generation);
    MUST(store->save_tab_model_snapshot(window, live));
    auto history = make_snapshot({ "https://candidate-window-close.example/"sv });
    auto pending = make_release_snapshot(window, tab, url, TabLifecycle::Hibernating, ticket.source_generation);
    MUST(store->commit_hibernation_candidate({ .tab_id = tab, .history = history, .url = url }, ticket, pending, history, make_candidate_storage_snapshot()));
    auto hibernated = make_release_snapshot(window, tab, url, TabLifecycle::Hibernated, ticket.target_generation);
    MUST(store->finalize_hibernation_release(ticket, hibernated));

    MUST(store->window_closing({ .window_id = window, .active_tab_index = 0, .closed_at = UnixDateTime::now() }));
    auto candidate = MUST(store->load_hibernation_candidate(tab));
    ASSERT(candidate.has_value());
    EXPECT_EQ(candidate->candidate.phase, HibernationCandidatePhase::Hibernated);
    EXPECT_EQ(candidate->candidate.ticket.window_id, window);
    EXPECT(!candidate->candidate.session_storage.payload.is_empty());
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT kind FROM Sessions WHERE id = {};", window))), 2);
}

TEST_CASE(candidate_enumeration_revalidates_phase_and_owner_constraints)
{
    auto database = create_session_database();
    auto store = MUST(SessionStore::create(*database));
    auto window = MUST(store->window_opened());
    auto url = parse_url("https://candidate-corruption.example/"sv);
    auto tab = open_tab(*store, window, url.serialize());
    auto ticket = make_candidate_ticket(window, tab, 10, 110);
    auto live = make_release_snapshot(window, tab, url, TabLifecycle::Live, ticket.source_generation);
    MUST(store->save_tab_model_snapshot(window, live));
    auto history = make_snapshot({ "https://candidate-corruption.example/"sv });
    auto pending = make_release_snapshot(window, tab, url, TabLifecycle::Hibernating, ticket.source_generation);
    MUST(store->commit_hibernation_candidate({ .tab_id = tab, .history = history, .url = url }, ticket, pending, history, make_candidate_storage_snapshot()));
    auto hibernated = make_release_snapshot(window, tab, url, TabLifecycle::Hibernated, ticket.target_generation);
    MUST(store->finalize_hibernation_release(ticket, hibernated));
    EXPECT_EQ(MUST(store->hibernation_candidates()).size(), 1uz);
    EXPECT(database->execute_raw(ByteString::formatted("UPDATE TabHibernationCandidates SET source_pidfs_inode = 'FFFFFFFFFFFFFFFF' WHERE tab_id = {};", tab)).is_error());

    MUST(database->execute_raw("PRAGMA ignore_check_constraints = ON;"sv));
    MUST(database->execute_raw(ByteString::formatted("UPDATE TabHibernationCandidates SET phase = 3, source_pidfs_inode = 'FFFFFFFFFFFFFFFF' WHERE tab_id = {};", tab)));
    EXPECT(store->hibernation_candidates().is_error());
}

TEST_CASE(handoff_generation_boundary_keeps_the_checked_final_wake_generation_representable)
{
    auto database = create_session_database();
    auto store = MUST(SessionStore::create(*database));
    auto window = MUST(store->window_opened());
    auto url = parse_url("https://candidate-generation-boundary.example/"sv);
    auto tab = open_tab(*store, window, url.serialize());
    constexpr u64 max_i64 = static_cast<u64>(NumericLimits<i64>::max());
    auto ticket = make_candidate_ticket(window, tab, max_i64 - 2, 120);
    auto live = make_release_snapshot(window, tab, url, TabLifecycle::Live, ticket.source_generation);
    MUST(store->save_tab_model_snapshot(window, live));
    auto history = make_snapshot({ "https://candidate-generation-boundary.example/"sv });
    auto pending = make_release_snapshot(window, tab, url, TabLifecycle::Hibernating, ticket.source_generation);
    MUST(store->commit_hibernation_candidate({ .tab_id = tab, .history = history, .url = url }, ticket, pending, history, make_candidate_storage_snapshot()));
    auto hibernated = make_release_snapshot(window, tab, url, TabLifecycle::Hibernated, ticket.target_generation);
    MUST(store->finalize_hibernation_release(ticket, hibernated));
    auto wake_pending = make_release_snapshot(window, tab, url, TabLifecycle::Loading, max_i64);
    auto candidate = MUST(store->hibernation_candidates())[0];
    auto wake = MUST(store->begin_hibernation_wake(ticket, { .revision = candidate.storage_revision, .digest = candidate.session_storage.digest }, 121, wake_pending));
    EXPECT_EQ(wake.target_generation, max_i64);
}

TEST_CASE(pushes_coalesce_and_clean_tabs_redirty_conservatively)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));

    auto tab = TRY_OR_FAIL(store->tab_opened({ .window_id = {}, .initial_url = parse_url("about:blank"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));

    TRY_OR_FAIL(database->execute_raw("CREATE TABLE Probe (x INTEGER);"sv));
    TRY_OR_FAIL(database->execute_raw("CREATE TRIGGER ProbeTabWrites AFTER UPDATE ON SessionTabs BEGIN INSERT INTO Probe VALUES (1); END;"sv));

    store->update_tab_state({ .tab_id = tab, .history = make_snapshot({ "https://a.example/"sv }), .url = parse_url("https://a.example/"sv) });
    store->update_tab_state({ .tab_id = tab, .history = make_snapshot({ "https://a.example/"sv, "https://b.example/"sv }), .url = parse_url("https://b.example/"sv) });
    store->update_tab_state({ .tab_id = tab, .history = make_snapshot({ "https://a.example/"sv, "https://b.example/"sv }), .url = parse_url("https://b.example/"sv) });
    store->flush_dirty_state();
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM Probe;"_string), 1);

    store->update_tab_state({ .tab_id = tab, .history = make_snapshot({ "https://a.example/"sv, "https://b.example/"sv }), .url = parse_url("https://b.example/"sv) });
    store->flush_dirty_state();
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM Probe;"_string), 2);
}

TEST_CASE(a_changed_user_agent_initiated_flag_alone_flushes)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));

    auto tab = TRY_OR_FAIL(store->tab_opened({ .window_id = {}, .initial_url = parse_url("about:blank"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));

    auto snapshot = make_snapshot({ "https://a.example/"sv });
    store->update_tab_state({ .tab_id = tab, .history = snapshot, .url = parse_url("https://a.example/"sv) });
    store->flush_dirty_state();
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM SessionEntries WHERE user_agent_initiated = 1;"_string), 0);

    // The flag is the only difference from the flushed snapshot, and it still has to reach the rows.
    snapshot.entries[0].document_state.user_agent_initiated = Web::HTML::UserAgentInitiated::Yes;
    store->update_tab_state({ .tab_id = tab, .history = snapshot, .url = parse_url("https://a.example/"sv) });
    store->flush_dirty_state();
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM SessionEntries WHERE user_agent_initiated = 1;"_string), 1);
}

TEST_CASE(a_changed_insecure_requests_policy_alone_replaces_a_pending_push)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));

    auto tab = TRY_OR_FAIL(store->tab_opened({ .window_id = {}, .initial_url = parse_url("about:blank"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));

    auto snapshot = make_snapshot({ "https://a.example/"sv });
    snapshot.entries[0].document_state.history_policy_container = Web::HTML::SerializedPolicyContainer {};
    store->update_tab_state({ .tab_id = tab, .history = snapshot, .url = parse_url("https://a.example/"sv) });

    // The inherited policy is the only difference from the pending push, which it still replaces.
    auto& policy_container = snapshot.entries[0].document_state.history_policy_container.get<Web::HTML::SerializedPolicyContainer>();
    policy_container.insecure_requests_policy = Web::UpgradeInsecureRequests::InsecureRequestsPolicy::Upgrade;
    store->update_tab_state({ .tab_id = tab, .history = snapshot, .url = parse_url("https://a.example/"sv) });
    store->flush_dirty_state();
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM SessionPolicyContainers WHERE insecure_requests_policy = 1;"_string), 1);
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM SessionUpgradeInsecureNavigations;"_string), 0);

    // So does a set that grows while the policy stays Upgrade.
    store->update_tab_state({ .tab_id = tab, .history = snapshot, .url = parse_url("https://a.example/"sv) });
    policy_container.upgrade_insecure_navigations_set.insert({ URL::Host { "a.example"_string }, {} });
    store->update_tab_state({ .tab_id = tab, .history = snapshot, .url = parse_url("https://a.example/"sv) });
    store->flush_dirty_state();
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM SessionUpgradeInsecureNavigations;"_string), 1);
}

TEST_CASE(unstorable_snapshot_flushes_url_only)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));

    auto tab = TRY_OR_FAIL(store->tab_opened({ .window_id = {}, .initial_url = parse_url("about:blank"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
    auto snapshot = make_snapshot({ "https://a.example/"sv });
    snapshot.entries[0].classic_history_api_state = Web::HTML::StorageSerializationRecord { MUST(ByteBuffer::create_zeroed((8uz * 1024 * 1024) + 1)) };

    store->update_tab_state({ .tab_id = tab, .history = move(snapshot), .url = parse_url("https://a.example/"sv) });
    store->flush_dirty_state();

    EXPECT_EQ(count_entry_rows(*database, tab), 0);
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT COUNT(*) FROM SessionTabs WHERE id = {} AND active_url = 'https://a.example/';", tab))), 1);
}

TEST_CASE(oversized_active_url_reopens_as_about_blank)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));

    auto oversized_url = parse_url(MUST(String::formatted("data:,{}", MUST(String::repeated('a', (8uz * 1024 * 1024) + 1)))));
    auto tab = TRY_OR_FAIL(store->tab_opened({ .window_id = {}, .initial_url = parse_url("about:blank"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
    store->update_tab_state({ .tab_id = tab, .history = {}, .url = oversized_url });

    TRY_OR_FAIL(store->tab_closed({ .tab_id = tab, .closed_at = UnixDateTime::now() }));

    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM SessionTabs WHERE active_url = 'about:blank';"_string), 1);

    auto unit = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(unit.has_value());
    EXPECT_EQ(unit->tabs.size(), 1uz);
    EXPECT_EQ(unit->tabs[0].active_url.serialize(), "about:blank"sv);
}

TEST_CASE(oversized_active_url_survives_restart_as_about_blank)
{
    auto database = create_session_database();

    {
        auto store = TRY_OR_FAIL(SessionStore::create(*database));
        auto oversized_url = parse_url(MUST(String::formatted("data:,{}", MUST(String::repeated('a', (8uz * 1024 * 1024) + 1)))));
        auto tab = TRY_OR_FAIL(store->tab_opened({ .window_id = {}, .initial_url = parse_url("about:blank"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
        store->update_tab_state({ .tab_id = tab, .history = {}, .url = oversized_url });
        TRY_OR_FAIL(store->tab_closed({ .tab_id = tab, .closed_at = UnixDateTime::now() }));
    }

    auto store = TRY_OR_FAIL(SessionStore::create(*database));
    EXPECT(store->has_closed_units());

    auto unit = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(unit.has_value());
    EXPECT_EQ(unit->tabs.size(), 1uz);
    EXPECT_EQ(unit->tabs[0].active_url.serialize(), "about:blank"sv);
}

TEST_CASE(database_failure_keeps_previous_rows_and_retries)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));

    auto tab = TRY_OR_FAIL(store->tab_opened({ .window_id = {}, .initial_url = parse_url("about:blank"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
    store->update_tab_state({ .tab_id = tab, .history = make_snapshot({ "https://a.example/"sv }), .url = parse_url("https://a.example/"sv) });
    store->flush_dirty_state();

    TRY_OR_FAIL(database->execute_raw("CREATE TRIGGER InjectedFailure BEFORE INSERT ON SessionEntries BEGIN SELECT RAISE(ABORT, 'injected'); END;"sv));
    store->update_tab_state({ .tab_id = tab, .history = make_snapshot({ "https://a.example/"sv, "https://b.example/"sv }), .url = parse_url("https://b.example/"sv) });
    store->flush_dirty_state();

    EXPECT_EQ(count_entry_rows(*database, tab), 1);
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT COUNT(*) FROM SessionTabs WHERE id = {} AND active_url = 'https://a.example/';", tab))), 1);

    TRY_OR_FAIL(database->execute_raw("DROP TRIGGER InjectedFailure;"sv));
    store->flush_dirty_state();

    EXPECT_EQ(count_entry_rows(*database, tab), 2);
}

TEST_CASE(closing_a_tab_demotes_it)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));

    auto window = TRY_OR_FAIL(store->window_opened());
    auto first = TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("about:blank"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
    auto second = TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("about:blank"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
    store->update_tab_state({ .tab_id = first, .history = make_snapshot({ "https://a.example/"sv, "https://b.example/"sv }), .url = parse_url("https://b.example/"sv) });
    store->update_tab_state({ .tab_id = second, .history = make_snapshot({ "https://c.example/"sv }), .url = parse_url("https://c.example/"sv) });

    TRY_OR_FAIL(store->tab_closed({ .tab_id = first, .closed_at = UnixDateTime::now() }));

    EXPECT(store->has_closed_units());
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM Sessions WHERE kind = 1;"_string), 1);
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT tab_ordinal FROM SessionTabs WHERE id = {};", second))), 0);

    auto unit = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(unit.has_value());
    EXPECT(!unit->was_window);
    EXPECT_EQ(unit->tabs.size(), 1uz);
    EXPECT_EQ(unit->tabs[0].active_url.serialize(), "https://b.example/"sv);
    EXPECT(unit->tabs[0].history.has_value());
    EXPECT_EQ(unit->tabs[0].history->entries.size(), 2uz);
    EXPECT_EQ(unit->tabs[0].history->current_used_step_index, 1uz);

    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM Sessions WHERE kind = 1;"_string), 0);
    EXPECT_EQ(count_entry_rows(*database, first), 0);
}

TEST_CASE(a_pin_writes_through_and_survives_restart)
{
    auto database = create_session_database();
    {
        auto store = TRY_OR_FAIL(SessionStore::create(*database));
        auto window = TRY_OR_FAIL(store->window_opened());
        auto pinned = open_tab(*store, window, "https://a.example/"sv);
        (void)open_tab(*store, window, "https://b.example/"sv);

        TRY_OR_FAIL(store->tab_pinned_changed(pinned, true));

        // No flush: The pin itself must already be in the row.
        EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT pinned FROM SessionTabs WHERE id = {};", pinned))), 1);
    }

    auto reopened_store = TRY_OR_FAIL(SessionStore::create(*database));
    auto unit = TRY_OR_FAIL(reopened_store->take_most_recently_closed());
    EXPECT(unit.has_value());
    EXPECT_EQ(unit->tabs.size(), 2uz);
    EXPECT(unit->tabs[0].pinned);
    EXPECT(!unit->tabs[1].pinned);
}

TEST_CASE(a_flush_keeps_the_pin)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));
    auto window = TRY_OR_FAIL(store->window_opened());
    auto tab = open_tab(*store, window, "about:blank"sv);

    TRY_OR_FAIL(store->tab_pinned_changed(tab, true));
    store->update_tab_state({ .tab_id = tab, .history = make_snapshot({ "https://a.example/"sv }), .url = parse_url("https://a.example/"sv) });
    store->flush_dirty_state();

    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT pinned FROM SessionTabs WHERE id = {};", tab))), 1);
}

static i64 select_tab_column(Database::Database& database, StringView column, SessionTabId tab)
{
    return select_i64(database, MUST(String::formatted("SELECT {} FROM SessionTabs WHERE id = {};", column, tab)));
}

TEST_CASE(a_pin_is_saved_with_the_tab_order_it_needs)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));
    auto window = TRY_OR_FAIL(store->window_opened());
    auto first = open_tab(*store, window, "https://a.example/"sv);
    auto second = open_tab(*store, window, "https://b.example/"sv);
    store->flush_dirty_state();

    // Pinning the second tab moves it to the front, and the frontend reports that order first.
    store->tab_order_changed({ .window_id = window, .ordered_tabs = { second, first } });
    TRY_OR_FAIL(store->tab_pinned_changed(second, true));

    // No flush: The order the pin needs must already be in the rows, along with the pin itself.
    EXPECT_EQ(select_tab_column(*database, "tab_ordinal"sv, second), 0);
    EXPECT_EQ(select_tab_column(*database, "tab_ordinal"sv, first), 1);
    EXPECT_EQ(select_tab_column(*database, "pinned"sv, second), 1);
    EXPECT_EQ(select_tab_column(*database, "pinned"sv, first), 0);
}

TEST_CASE(an_unpin_is_saved_with_the_tab_order_it_needs)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));
    auto window = TRY_OR_FAIL(store->window_opened());
    auto first = open_tab(*store, window, "https://a.example/"sv);
    auto second = open_tab(*store, window, "https://b.example/"sv);
    auto third = open_tab(*store, window, "https://c.example/"sv);
    TRY_OR_FAIL(store->tab_pinned_changed(first, true));
    TRY_OR_FAIL(store->tab_pinned_changed(second, true));
    store->flush_dirty_state();

    // Unpinning the first tab moves it to the end of the pinned tabs.
    store->tab_order_changed({ .window_id = window, .ordered_tabs = { second, first, third } });
    TRY_OR_FAIL(store->tab_pinned_changed(first, false));

    EXPECT_EQ(select_tab_column(*database, "tab_ordinal"sv, second), 0);
    EXPECT_EQ(select_tab_column(*database, "tab_ordinal"sv, first), 1);
    EXPECT_EQ(select_tab_column(*database, "tab_ordinal"sv, third), 2);
    EXPECT_EQ(select_tab_column(*database, "pinned"sv, second), 1);
    EXPECT_EQ(select_tab_column(*database, "pinned"sv, first), 0);
}

TEST_CASE(a_failed_pin_write_is_retried_by_the_next_flush)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));
    auto window = TRY_OR_FAIL(store->window_opened());
    auto tab = open_tab(*store, window, "about:blank"sv);
    store->update_tab_state({ .tab_id = tab, .history = make_snapshot({ "https://a.example/"sv, "https://b.example/"sv }), .url = parse_url("https://b.example/"sv) });
    store->flush_dirty_state();

    TRY_OR_FAIL(database->execute_raw("CREATE TRIGGER InjectedFailure BEFORE UPDATE OF pinned ON SessionTabs BEGIN SELECT RAISE(ABORT, 'injected'); END;"sv));
    EXPECT(store->tab_pinned_changed(tab, true).is_error());
    EXPECT_EQ(select_tab_column(*database, "pinned"sv, tab), 0);

    // The tab stays idle, so nothing but the retry writes its row again.
    TRY_OR_FAIL(database->execute_raw("DROP TRIGGER InjectedFailure;"sv));
    store->flush_dirty_state();
    EXPECT_EQ(select_tab_column(*database, "pinned"sv, tab), 1);
    EXPECT_EQ(count_entry_rows(*database, tab), 2);
}

TEST_CASE(a_failed_unpin_write_is_retried_when_quitting)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));
    auto window = TRY_OR_FAIL(store->window_opened());
    auto tab = open_tab(*store, window, "about:blank"sv);
    store->update_tab_state({ .tab_id = tab, .history = make_snapshot({ "https://a.example/"sv, "https://b.example/"sv }), .url = parse_url("https://b.example/"sv) });
    TRY_OR_FAIL(store->tab_pinned_changed(tab, true));
    store->flush_dirty_state();

    TRY_OR_FAIL(database->execute_raw("CREATE TRIGGER InjectedFailure BEFORE UPDATE OF pinned ON SessionTabs BEGIN SELECT RAISE(ABORT, 'injected'); END;"sv));
    EXPECT(store->tab_pinned_changed(tab, false).is_error());
    EXPECT_EQ(select_tab_column(*database, "pinned"sv, tab), 1);

    TRY_OR_FAIL(database->execute_raw("DROP TRIGGER InjectedFailure;"sv));
    store->application_quitting();
    EXPECT_EQ(select_tab_column(*database, "pinned"sv, tab), 0);
    EXPECT_EQ(count_entry_rows(*database, tab), 2);
}

TEST_CASE(a_moved_tab_keeps_its_pin)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));
    auto first_window = TRY_OR_FAIL(store->window_opened());
    auto second_window = TRY_OR_FAIL(store->window_opened());
    auto tab = open_tab(*store, first_window, "https://a.example/"sv);

    TRY_OR_FAIL(store->tab_pinned_changed(tab, true));
    store->tab_moved({ .tab_id = tab, .new_window_id = second_window, .ordinal = 0 });

    // A pushed state makes the flush rewrite the moved tab's row.
    store->update_tab_state({ .tab_id = tab, .history = make_snapshot({ "https://b.example/"sv }), .url = parse_url("https://b.example/"sv) });
    store->flush_dirty_state();

    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT pinned FROM SessionTabs WHERE id = {};", tab))), 1);
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT session_id FROM SessionTabs WHERE id = {};", tab))), second_window);
}

TEST_CASE(closed_tabs_and_windows_keep_their_pins)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));
    auto window = TRY_OR_FAIL(store->window_opened());
    auto first = open_tab(*store, window, "https://a.example/"sv);
    auto second = open_tab(*store, window, "https://b.example/"sv);
    (void)open_tab(*store, window, "https://c.example/"sv);
    TRY_OR_FAIL(store->tab_pinned_changed(first, true));
    TRY_OR_FAIL(store->tab_pinned_changed(second, true));

    TRY_OR_FAIL(store->tab_closed({ .tab_id = second, .closed_at = UnixDateTime::now() }));
    auto tab_unit = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(tab_unit.has_value());
    EXPECT(tab_unit->tabs[0].pinned);

    TRY_OR_FAIL(store->window_closing({ .window_id = window, .active_tab_index = 0, .closed_at = UnixDateTime::now() }));
    auto window_unit = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(window_unit.has_value());
    EXPECT_EQ(window_unit->tabs.size(), 2uz);
    EXPECT(window_unit->tabs[0].pinned);
    EXPECT(!window_unit->tabs[1].pinned);
}

TEST_CASE(transient_closed_tabs_keep_their_pins)
{
    auto store = SessionStore::create();
    auto window = TRY_OR_FAIL(store->window_opened());
    auto tab = open_tab(*store, window, "https://a.example/"sv);
    TRY_OR_FAIL(store->tab_pinned_changed(tab, true));

    TRY_OR_FAIL(store->tab_closed({ .tab_id = tab, .closed_at = UnixDateTime::now() }));
    auto unit = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(unit.has_value());
    EXPECT(unit->tabs[0].pinned);
}

TEST_CASE(closed_tab_placement_survives_restart)
{
    auto database = create_session_database();
    SessionWindowId source_window = 0;

    {
        auto store = TRY_OR_FAIL(SessionStore::create(*database));
        source_window = TRY_OR_FAIL(store->window_opened());
        (void)TRY_OR_FAIL(store->tab_opened({ .window_id = source_window, .initial_url = parse_url("https://a.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
        auto middle = TRY_OR_FAIL(store->tab_opened({ .window_id = source_window, .initial_url = parse_url("https://b.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
        (void)TRY_OR_FAIL(store->tab_opened({ .window_id = source_window, .initial_url = parse_url("https://c.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));

        TRY_OR_FAIL(store->tab_closed({ .tab_id = middle, .closed_at = UnixDateTime::from_seconds_since_epoch(100) }));
    }

    auto store = TRY_OR_FAIL(SessionStore::create(*database));
    auto recovered_window = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(recovered_window.has_value());
    EXPECT(recovered_window->was_window);
    EXPECT_EQ(recovered_window->origin, ClosedSessionUnit::Origin::StartupRecovery);
    EXPECT(!recovered_window->source_window_id.has_value());

    auto closed_tab = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(closed_tab.has_value());
    EXPECT(!closed_tab->was_window);
    EXPECT_EQ(closed_tab->origin, ClosedSessionUnit::Origin::CloseAction);
    EXPECT_EQ(closed_tab->source_window_id, Optional<SessionWindowId> { source_window });
    EXPECT_EQ(closed_tab->source_tab_index, Optional<i64> { 1 });
    EXPECT_EQ(closed_tab->tabs[0].active_url.serialize(), "https://b.example/"sv);
}

TEST_CASE(close_sequence_orders_actions_with_the_same_timestamp)
{
    auto database = create_session_database();
    auto closed_at = UnixDateTime::from_milliseconds_since_epoch(1000);

    {
        auto store = TRY_OR_FAIL(SessionStore::create(*database));
        auto first_window = TRY_OR_FAIL(store->window_opened());
        auto second_window = TRY_OR_FAIL(store->window_opened());
        (void)TRY_OR_FAIL(store->tab_opened({ .window_id = first_window, .initial_url = parse_url("https://window.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
        auto closed_tab = TRY_OR_FAIL(store->tab_opened({ .window_id = second_window, .initial_url = parse_url("https://tab.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
        (void)TRY_OR_FAIL(store->tab_opened({ .window_id = second_window, .initial_url = parse_url("about:blank"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));

        TRY_OR_FAIL(store->tab_closed({ .tab_id = closed_tab, .closed_at = closed_at }));
        TRY_OR_FAIL(store->window_closing({ .window_id = first_window, .active_tab_index = 0, .closed_at = closed_at }));
        TRY_OR_FAIL(store->window_closing({ .window_id = second_window, .active_tab_index = 0, .closed_at = closed_at }));
    }

    auto store = TRY_OR_FAIL(SessionStore::create(*database));
    auto window_action = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(window_action.has_value());
    EXPECT(window_action->was_window);
    EXPECT_EQ(window_action->tabs[0].active_url.serialize(), "https://window.example/"sv);

    auto tab_action = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(tab_action.has_value());
    EXPECT(!tab_action->was_window);
    EXPECT_EQ(tab_action->tabs[0].active_url.serialize(), "https://tab.example/"sv);
}

TEST_CASE(closing_a_clean_tab_keeps_its_flushed_rows)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));

    auto tab = TRY_OR_FAIL(store->tab_opened({ .window_id = {}, .initial_url = parse_url("about:blank"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
    store->update_tab_state({ .tab_id = tab, .history = make_snapshot({ "https://a.example/"sv, "https://b.example/"sv }), .url = parse_url("https://b.example/"sv) });
    store->flush_dirty_state();

    TRY_OR_FAIL(store->tab_closed({ .tab_id = tab, .closed_at = UnixDateTime::now() }));

    auto unit = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(unit.has_value());
    EXPECT(unit->tabs[0].history.has_value());
    EXPECT_EQ(unit->tabs[0].history->entries.size(), 2uz);
    EXPECT_EQ(unit->tabs[0].history->current_used_step_index, 1uz);
}

TEST_CASE(closing_a_blank_tab_leaves_no_closed_unit)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));

    auto tab = TRY_OR_FAIL(store->tab_opened({ .window_id = {}, .initial_url = parse_url("about:blank"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
    TRY_OR_FAIL(store->tab_closed({ .tab_id = tab, .closed_at = UnixDateTime::now() }));

    EXPECT(!store->has_closed_units());
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM SessionTabs;"_string), 0);
}

TEST_CASE(closing_a_window_demotes_all_member_tabs)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));

    auto window = TRY_OR_FAIL(store->window_opened());
    auto first = TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("about:blank"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
    auto blank = TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("about:blank"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
    auto third = TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("about:blank"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
    store->update_tab_state({ .tab_id = first, .history = make_snapshot({ "https://a.example/"sv }), .url = parse_url("https://a.example/"sv) });
    store->update_tab_state({ .tab_id = third, .history = make_snapshot({ "https://c.example/"sv }), .url = parse_url("https://c.example/"sv) });
    (void)blank;

    TRY_OR_FAIL(store->window_closing({ .window_id = window, .active_tab_index = 2, .closed_at = UnixDateTime::now() }));

    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM Sessions WHERE kind = 2;"_string), 1);

    auto unit = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(unit.has_value());
    EXPECT(unit->was_window);
    EXPECT_EQ(unit->tabs.size(), 3uz);
    EXPECT_EQ(unit->active_tab_index, 2);
    EXPECT_EQ(unit->tabs[0].active_url.serialize(), "https://a.example/"sv);
    EXPECT_EQ(unit->tabs[1].active_url.serialize(), "about:blank"sv);
    EXPECT(!unit->tabs[1].history.has_value());
    EXPECT(unit->tabs[2].history.has_value());
}

TEST_CASE(failed_demotion_retires_the_tab_and_retries_from_the_flush)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));

    auto window = TRY_OR_FAIL(store->window_opened());
    auto tab = TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("about:blank"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
    store->update_tab_state({ .tab_id = tab, .history = make_snapshot({ "https://a.example/"sv }), .url = parse_url("https://a.example/"sv) });

    TRY_OR_FAIL(database->execute_raw("CREATE TRIGGER InjectedFailure BEFORE INSERT ON Sessions BEGIN SELECT RAISE(ABORT, 'injected'); END;"sv));
    EXPECT(store->tab_closed({ .tab_id = tab, .closed_at = UnixDateTime::now() }).is_error());

    EXPECT(!store->has_closed_units());
    store->update_tab_state({ .tab_id = tab, .history = make_snapshot({ "https://b.example/"sv }), .url = parse_url("https://b.example/"sv) });

    TRY_OR_FAIL(database->execute_raw("DROP TRIGGER InjectedFailure;"sv));
    store->flush_dirty_state();
    EXPECT(store->has_closed_units());

    auto unit = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(unit.has_value());
    EXPECT_EQ(unit->tabs.size(), 1uz);
    EXPECT_EQ(unit->tabs[0].active_url.serialize(), "https://a.example/"sv);
}

TEST_CASE(recovery_keeps_a_window_with_a_never_navigated_tab)
{
    auto database = create_session_database();
    {
        auto store = TRY_OR_FAIL(SessionStore::create(*database));
        auto window = TRY_OR_FAIL(store->window_opened());
        auto navigated = TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("https://a.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
        store->update_tab_state({ .tab_id = navigated, .history = make_snapshot({ "https://a.example/"sv }), .url = parse_url("https://a.example/"sv) });
        (void)TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = {}, .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
        store->flush_dirty_state();
    }

    auto store = TRY_OR_FAIL(SessionStore::create(*database));
    EXPECT(store->has_closed_units());

    auto unit = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(unit.has_value());
    EXPECT_EQ(unit->tabs.size(), 2uz);
    EXPECT_EQ(unit->tabs[0].active_url.serialize(), "https://a.example/"sv);
    EXPECT_EQ(unit->tabs[1].active_url.serialize(), "about:blank"sv);
}

TEST_CASE(closing_an_internal_page_keeps_it_reopenable)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));

    auto window = TRY_OR_FAIL(store->window_opened());
    auto settings = TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("about:settings"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
    auto new_tab = TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("about:newtab"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));

    TRY_OR_FAIL(store->tab_closed({ .tab_id = settings, .closed_at = UnixDateTime::now() }));
    TRY_OR_FAIL(store->tab_closed({ .tab_id = new_tab, .closed_at = UnixDateTime::now() }));

    auto unit = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(unit.has_value());
    EXPECT_EQ(unit->tabs.size(), 1uz);
    EXPECT_EQ(unit->tabs[0].active_url.serialize(), "about:settings"sv);
    EXPECT(!TRY_OR_FAIL(store->take_most_recently_closed()).has_value());
}

TEST_CASE(failed_window_demotion_retires_the_window_and_retries_from_the_flush)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));

    auto window = TRY_OR_FAIL(store->window_opened());
    auto tab = TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("about:blank"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
    store->update_tab_state({ .tab_id = tab, .history = make_snapshot({ "https://a.example/"sv }), .url = parse_url("https://a.example/"sv) });

    TRY_OR_FAIL(database->execute_raw("CREATE TRIGGER InjectedFailure BEFORE UPDATE ON Sessions BEGIN SELECT RAISE(ABORT, 'injected'); END;"sv));
    EXPECT(store->window_closing({ .window_id = window, .active_tab_index = 0, .closed_at = UnixDateTime::now() }).is_error());

    EXPECT(!store->has_closed_units());
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM Sessions WHERE kind = 0;"_string), 1);

    size_t notified = 0;
    store->on_closed_units_changed = [&] { ++notified; };

    TRY_OR_FAIL(database->execute_raw("DROP TRIGGER InjectedFailure;"sv));
    store->flush_dirty_state();
    EXPECT_EQ(notified, 1uz);

    auto unit = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(unit.has_value());
    EXPECT(unit->was_window);
    EXPECT_EQ(unit->tabs.size(), 1uz);
    EXPECT_EQ(unit->tabs[0].active_url.serialize(), "https://a.example/"sv);
}

TEST_CASE(destruction_suppresses_close_retry_notification)
{
    auto database = create_session_database();
    bool notified = false;

    {
        auto store = TRY_OR_FAIL(SessionStore::create(*database));
        auto window = TRY_OR_FAIL(store->window_opened());
        auto tab = TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("about:blank"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
        store->update_tab_state({ .tab_id = tab, .history = make_snapshot({ "https://a.example/"sv }), .url = parse_url("https://a.example/"sv) });

        TRY_OR_FAIL(database->execute_raw("CREATE TRIGGER InjectedFailure BEFORE UPDATE ON Sessions BEGIN SELECT RAISE(ABORT, 'injected'); END;"sv));
        EXPECT(store->window_closing({ .window_id = window, .active_tab_index = 0, .closed_at = UnixDateTime::now() }).is_error());
        store->on_closed_units_changed = [&] { notified = true; };
        TRY_OR_FAIL(database->execute_raw("DROP TRIGGER InjectedFailure;"sv));
    }

    EXPECT(!notified);
    auto store = TRY_OR_FAIL(SessionStore::create(*database));
    EXPECT(TRY_OR_FAIL(store->take_most_recently_closed()).has_value());
}

TEST_CASE(pending_tab_close_defers_its_windows_close)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));

    auto window = TRY_OR_FAIL(store->window_opened());
    auto tab = TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("about:blank"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
    store->update_tab_state({ .tab_id = tab, .history = make_snapshot({ "https://a.example/"sv }), .url = parse_url("https://a.example/"sv) });

    TRY_OR_FAIL(database->execute_raw("CREATE TRIGGER InjectedFailure BEFORE INSERT ON Sessions BEGIN SELECT RAISE(ABORT, 'injected'); END;"sv));
    EXPECT(store->tab_closed({ .tab_id = tab, .closed_at = UnixDateTime::now() }).is_error());

    TRY_OR_FAIL(store->window_closing({ .window_id = window, .active_tab_index = 0, .closed_at = UnixDateTime::now() }));
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM Sessions WHERE kind = 0;"_string), 1);
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM SessionTabs;"_string), 1);

    store->flush_dirty_state();
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM Sessions WHERE kind = 0;"_string), 1);
    EXPECT(!store->has_closed_units());

    TRY_OR_FAIL(database->execute_raw("DROP TRIGGER InjectedFailure;"sv));
    store->flush_dirty_state();

    auto unit = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(unit.has_value());
    EXPECT(!unit->was_window);
    EXPECT_EQ(unit->tabs.size(), 1uz);
    EXPECT_EQ(unit->tabs[0].active_url.serialize(), "https://a.example/"sv);
    EXPECT(unit->tabs[0].history.has_value());

    EXPECT(!TRY_OR_FAIL(store->take_most_recently_closed()).has_value());
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM Sessions WHERE kind = 0;"_string), 0);
}

TEST_CASE(failed_clean_tab_close_retries_with_its_history)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));

    auto window = TRY_OR_FAIL(store->window_opened());
    auto tab = TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("about:blank"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
    store->update_tab_state({ .tab_id = tab, .history = make_snapshot({ "https://a.example/"sv }), .url = parse_url("https://a.example/"sv) });
    store->flush_dirty_state();

    TRY_OR_FAIL(database->execute_raw("CREATE TRIGGER InjectedFailure BEFORE INSERT ON Sessions BEGIN SELECT RAISE(ABORT, 'injected'); END;"sv));
    EXPECT(store->tab_closed({ .tab_id = tab, .closed_at = UnixDateTime::now() }).is_error());
    TRY_OR_FAIL(database->execute_raw("DROP TRIGGER InjectedFailure;"sv));
    store->flush_dirty_state();

    auto unit = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(unit.has_value());
    EXPECT_EQ(unit->tabs.size(), 1uz);
    EXPECT(unit->tabs[0].history.has_value());
    EXPECT_EQ(unit->tabs[0].history->entries.size(), 1uz);
}

TEST_CASE(retried_closes_keep_reopen_order)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));

    auto window = TRY_OR_FAIL(store->window_opened());
    auto first = TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("about:blank"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
    auto second = TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("about:blank"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
    store->update_tab_state({ .tab_id = first, .history = make_snapshot({ "https://a.example/"sv }), .url = parse_url("https://a.example/"sv) });
    store->update_tab_state({ .tab_id = second, .history = make_snapshot({ "https://b.example/"sv }), .url = parse_url("https://b.example/"sv) });

    TRY_OR_FAIL(database->execute_raw("CREATE TRIGGER InjectedFailure BEFORE INSERT ON Sessions BEGIN SELECT RAISE(ABORT, 'injected'); END;"sv));
    EXPECT(store->tab_closed({ .tab_id = first, .closed_at = UnixDateTime::from_seconds_since_epoch(100) }).is_error());
    TRY_OR_FAIL(database->execute_raw("DROP TRIGGER InjectedFailure;"sv));

    TRY_OR_FAIL(store->tab_closed({ .tab_id = second, .closed_at = UnixDateTime::from_seconds_since_epoch(200) }));
    store->flush_dirty_state();

    auto newest = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(newest.has_value());
    EXPECT_EQ(newest->tabs[0].active_url.serialize(), "https://b.example/"sv);
    auto older = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(older.has_value());
    EXPECT_EQ(older->tabs[0].active_url.serialize(), "https://a.example/"sv);
}

TEST_CASE(any_recently_closed_unit_can_be_reopened)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));

    auto window = TRY_OR_FAIL(store->window_opened());
    Vector<StringView> urls { "https://a.example/"sv, "https://b.example/"sv, "https://c.example/"sv };
    for (size_t i = 0; i < urls.size(); ++i) {
        auto tab = TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("about:blank"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
        store->update_tab_state({ .tab_id = tab, .history = make_snapshot({ urls[i] }), .url = parse_url(urls[i]) });
        TRY_OR_FAIL(store->tab_closed({ .tab_id = tab, .closed_at = UnixDateTime::from_seconds_since_epoch(100 + static_cast<i64>(i)) }));
    }
    store->flush_dirty_state();

    auto closed = store->recently_closed_units(10);
    EXPECT_EQ(closed.size(), 3u);
    EXPECT_EQ(closed[0].active_url.serialize(), "https://c.example/"sv);
    EXPECT_EQ(closed[1].active_url.serialize(), "https://b.example/"sv);
    EXPECT_EQ(closed[2].active_url.serialize(), "https://a.example/"sv);
    EXPECT_EQ(closed[0].closed_at, UnixDateTime::from_seconds_since_epoch(102));
    EXPECT_EQ(store->recently_closed_units(2).size(), 2u);

    auto middle = TRY_OR_FAIL(store->take_closed_unit(closed[1].id));
    EXPECT(middle.has_value());
    EXPECT_EQ(middle->tabs[0].active_url.serialize(), "https://b.example/"sv);
    EXPECT(!TRY_OR_FAIL(store->take_closed_unit(closed[1].id)).has_value());

    auto newest = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT_EQ(newest->tabs[0].active_url.serialize(), "https://c.example/"sv);
    auto oldest = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT_EQ(oldest->tabs[0].active_url.serialize(), "https://a.example/"sv);
    EXPECT(!store->has_closed_units());
}

TEST_CASE(crashed_pending_close_recovers_a_contiguous_window)
{
    auto database = create_session_database();
    {
        auto store = TRY_OR_FAIL(SessionStore::create(*database));
        auto window = TRY_OR_FAIL(store->window_opened());
        auto first = TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("https://a.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
        auto middle = TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("https://b.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
        auto last = TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("https://c.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
        (void)first;
        (void)last;

        TRY_OR_FAIL(database->execute_raw("CREATE TRIGGER InjectedFailure BEFORE INSERT ON Sessions BEGIN SELECT RAISE(ABORT, 'injected'); END;"sv));
        EXPECT(store->tab_closed({ .tab_id = middle, .closed_at = UnixDateTime::now() }).is_error());
        store->flush_dirty_state();
    }
    TRY_OR_FAIL(database->execute_raw("DROP TRIGGER InjectedFailure;"sv));

    // The pending row kept a trailing ordinal, so recovery accepts the window with the closed tab
    // resurrected inside it.
    auto store = TRY_OR_FAIL(SessionStore::create(*database));
    auto unit = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(unit.has_value());
    EXPECT(unit->was_window);
    EXPECT_EQ(unit->tabs.size(), 3uz);
    EXPECT_EQ(unit->tabs[0].active_url.serialize(), "https://a.example/"sv);
    EXPECT_EQ(unit->tabs[1].active_url.serialize(), "https://c.example/"sv);
    EXPECT_EQ(unit->tabs[2].active_url.serialize(), "https://b.example/"sv);
}

TEST_CASE(topology_barrier_gates_opens_after_a_failed_move)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));

    auto first_window = TRY_OR_FAIL(store->window_opened());
    auto second_window = TRY_OR_FAIL(store->window_opened());
    auto first = TRY_OR_FAIL(store->tab_opened({ .window_id = first_window, .initial_url = parse_url("https://a.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
    auto second = TRY_OR_FAIL(store->tab_opened({ .window_id = first_window, .initial_url = parse_url("https://b.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
    (void)TRY_OR_FAIL(store->tab_opened({ .window_id = second_window, .initial_url = parse_url("https://c.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
    (void)first;

    TRY_OR_FAIL(database->execute_raw("CREATE TRIGGER InjectedFailure BEFORE UPDATE OF session_id ON SessionTabs BEGIN SELECT RAISE(ABORT, 'injected'); END;"sv));
    store->tab_moved({ .tab_id = second, .new_window_id = second_window, .ordinal = 1 });

    // The persisted topology is stale until the drain succeeds, so dependent opens must not
    // commit a single window's metadata.
    EXPECT(store->tab_opened({ .window_id = first_window, .initial_url = parse_url("https://d.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }).is_error());

    TRY_OR_FAIL(database->execute_raw("DROP TRIGGER InjectedFailure;"sv));
    (void)TRY_OR_FAIL(store->tab_opened({ .window_id = first_window, .initial_url = parse_url("https://d.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));

    TRY_OR_FAIL(store->window_closing({ .window_id = second_window, .active_tab_index = 0, .closed_at = UnixDateTime::from_seconds_since_epoch(100) }));
    TRY_OR_FAIL(store->window_closing({ .window_id = first_window, .active_tab_index = 0, .closed_at = UnixDateTime::from_seconds_since_epoch(200) }));

    auto first_unit = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(first_unit.has_value());
    EXPECT_EQ(first_unit->tabs.size(), 2uz);
    EXPECT_EQ(first_unit->tabs[0].active_url.serialize(), "https://a.example/"sv);
    EXPECT_EQ(first_unit->tabs[1].active_url.serialize(), "https://d.example/"sv);

    auto second_unit = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(second_unit.has_value());
    EXPECT_EQ(second_unit->tabs.size(), 2uz);
    EXPECT_EQ(second_unit->tabs[0].active_url.serialize(), "https://c.example/"sv);
    EXPECT_EQ(second_unit->tabs[1].active_url.serialize(), "https://b.example/"sv);
}

TEST_CASE(topology_barrier_gates_close_retries_after_a_failed_move)
{
    auto database = create_session_database();
    {
        auto store = TRY_OR_FAIL(SessionStore::create(*database));
        auto first_window = TRY_OR_FAIL(store->window_opened());
        auto second_window = TRY_OR_FAIL(store->window_opened());
        auto first = TRY_OR_FAIL(store->tab_opened({ .window_id = first_window, .initial_url = parse_url("https://a.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
        (void)TRY_OR_FAIL(store->tab_opened({ .window_id = first_window, .initial_url = parse_url("https://b.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
        auto last = TRY_OR_FAIL(store->tab_opened({ .window_id = first_window, .initial_url = parse_url("https://c.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
        (void)TRY_OR_FAIL(store->tab_opened({ .window_id = second_window, .initial_url = parse_url("https://d.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));

        TRY_OR_FAIL(database->execute_raw("CREATE TRIGGER InjectedFailure BEFORE INSERT ON Sessions BEGIN SELECT RAISE(ABORT, 'injected'); END;"sv));
        EXPECT(store->tab_closed({ .tab_id = last, .closed_at = UnixDateTime::from_seconds_since_epoch(100) }).is_error());
        TRY_OR_FAIL(database->execute_raw("DROP TRIGGER InjectedFailure;"sv));

        // Reparenting into the second window (session id 2) keeps failing, so the drain stays stale
        // while the pending close's own writes would succeed.
        TRY_OR_FAIL(database->execute_raw("CREATE TRIGGER InjectedMoveFailure BEFORE UPDATE OF session_id ON SessionTabs WHEN NEW.session_id = 2 BEGIN SELECT RAISE(ABORT, 'injected'); END;"sv));
        store->tab_moved({ .tab_id = first, .new_window_id = second_window, .ordinal = 1 });
        store->flush_dirty_state();
        EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM Sessions WHERE kind = 1;"_string), 0);
    }
    TRY_OR_FAIL(database->execute_raw("DROP TRIGGER InjectedMoveFailure;"sv));

    auto store = TRY_OR_FAIL(SessionStore::create(*database));
    auto second_unit = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(second_unit.has_value());
    EXPECT_EQ(second_unit->tabs.size(), 1uz);
    EXPECT_EQ(second_unit->tabs[0].active_url.serialize(), "https://d.example/"sv);

    auto first_unit = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(first_unit.has_value());
    EXPECT_EQ(first_unit->tabs.size(), 3uz);
    EXPECT_EQ(first_unit->tabs[0].active_url.serialize(), "https://a.example/"sv);
    EXPECT_EQ(first_unit->tabs[1].active_url.serialize(), "https://b.example/"sv);
    EXPECT_EQ(first_unit->tabs[2].active_url.serialize(), "https://c.example/"sv);
}

TEST_CASE(retired_window_topology_drains_after_a_failed_move)
{
    auto database = create_session_database();
    {
        auto store = TRY_OR_FAIL(SessionStore::create(*database));
        auto first_window = TRY_OR_FAIL(store->window_opened());
        auto second_window = TRY_OR_FAIL(store->window_opened());
        (void)TRY_OR_FAIL(store->tab_opened({ .window_id = first_window, .initial_url = parse_url("https://a.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
        auto middle = TRY_OR_FAIL(store->tab_opened({ .window_id = first_window, .initial_url = parse_url("https://b.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
        (void)TRY_OR_FAIL(store->tab_opened({ .window_id = first_window, .initial_url = parse_url("https://c.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
        (void)TRY_OR_FAIL(store->tab_opened({ .window_id = second_window, .initial_url = parse_url("https://d.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));

        TRY_OR_FAIL(database->execute_raw("CREATE TRIGGER InjectedFailure BEFORE UPDATE OF session_id ON SessionTabs BEGIN SELECT RAISE(ABORT, 'injected'); END;"sv));
        store->tab_moved({ .tab_id = middle, .new_window_id = second_window, .ordinal = 1 });
        TRY_OR_FAIL(store->window_closing({ .window_id = first_window, .active_tab_index = 0, .closed_at = UnixDateTime::from_seconds_since_epoch(100) }));
        TRY_OR_FAIL(database->execute_raw("DROP TRIGGER InjectedFailure;"sv));

        // The drain must still cover the retired source window even though the window close itself
        // keeps failing.
        TRY_OR_FAIL(database->execute_raw("CREATE TRIGGER InjectedKindFailure BEFORE UPDATE OF kind ON Sessions BEGIN SELECT RAISE(ABORT, 'injected'); END;"sv));
        store->flush_dirty_state();
        EXPECT(!store->has_closed_units());
    }
    TRY_OR_FAIL(database->execute_raw("DROP TRIGGER InjectedKindFailure;"sv));

    auto store = TRY_OR_FAIL(SessionStore::create(*database));
    auto second_unit = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(second_unit.has_value());
    EXPECT_EQ(second_unit->tabs.size(), 2uz);
    EXPECT_EQ(second_unit->tabs[0].active_url.serialize(), "https://d.example/"sv);
    EXPECT_EQ(second_unit->tabs[1].active_url.serialize(), "https://b.example/"sv);

    auto first_unit = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(first_unit.has_value());
    EXPECT_EQ(first_unit->tabs.size(), 2uz);
    EXPECT_EQ(first_unit->tabs[0].active_url.serialize(), "https://a.example/"sv);
    EXPECT_EQ(first_unit->tabs[1].active_url.serialize(), "https://c.example/"sv);
}

TEST_CASE(aborted_quit_still_drains_a_retired_windows_topology)
{
    auto database = create_session_database();
    {
        auto store = TRY_OR_FAIL(SessionStore::create(*database));
        auto first_window = TRY_OR_FAIL(store->window_opened());
        auto second_window = TRY_OR_FAIL(store->window_opened());
        (void)TRY_OR_FAIL(store->tab_opened({ .window_id = first_window, .initial_url = parse_url("https://a.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
        auto middle = TRY_OR_FAIL(store->tab_opened({ .window_id = first_window, .initial_url = parse_url("https://b.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
        (void)TRY_OR_FAIL(store->tab_opened({ .window_id = first_window, .initial_url = parse_url("https://c.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
        (void)TRY_OR_FAIL(store->tab_opened({ .window_id = second_window, .initial_url = parse_url("https://d.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));

        TRY_OR_FAIL(database->execute_raw("CREATE TRIGGER InjectedFailure BEFORE UPDATE OF session_id ON SessionTabs BEGIN SELECT RAISE(ABORT, 'injected'); END;"sv));
        store->tab_moved({ .tab_id = middle, .new_window_id = second_window, .ordinal = 1 });
        store->application_quitting();
        TRY_OR_FAIL(store->window_closing({ .window_id = first_window, .active_tab_index = 0, .closed_at = UnixDateTime::from_seconds_since_epoch(100) }));
        store->application_quit_aborted();

        TRY_OR_FAIL(database->execute_raw("DROP TRIGGER InjectedFailure;"sv));
        store->flush_dirty_state();
    }

    auto store = TRY_OR_FAIL(SessionStore::create(*database));
    auto second_unit = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(second_unit.has_value());
    EXPECT_EQ(second_unit->tabs.size(), 2uz);
    EXPECT_EQ(second_unit->tabs[0].active_url.serialize(), "https://d.example/"sv);
    EXPECT_EQ(second_unit->tabs[1].active_url.serialize(), "https://b.example/"sv);

    auto first_unit = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(first_unit.has_value());
    EXPECT_EQ(first_unit->tabs.size(), 2uz);
    EXPECT_EQ(first_unit->tabs[0].active_url.serialize(), "https://a.example/"sv);
    EXPECT_EQ(first_unit->tabs[1].active_url.serialize(), "https://c.example/"sv);
}

TEST_CASE(detaching_a_tab_discards_its_rows)
{
    auto database = create_session_database();
    {
        auto store = TRY_OR_FAIL(SessionStore::create(*database));
        auto window = TRY_OR_FAIL(store->window_opened());
        (void)TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("https://a.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
        auto middle = TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("https://b.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
        (void)TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("https://c.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));

        store->update_tab_state({ .tab_id = middle, .history = make_snapshot({ "https://b.example/"sv }), .url = parse_url("https://b.example/"sv) });
        store->flush_dirty_state();

        store->tab_detached(middle);
        EXPECT(!store->has_closed_units());
        EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM SessionTabs;"_string), 2);
        EXPECT_EQ(count_entry_rows(*database, middle), 0);
    }

    auto store = TRY_OR_FAIL(SessionStore::create(*database));
    auto unit = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(unit.has_value());
    EXPECT(unit->was_window);
    EXPECT_EQ(unit->tabs.size(), 2uz);
    EXPECT_EQ(unit->tabs[0].active_url.serialize(), "https://a.example/"sv);
    EXPECT_EQ(unit->tabs[1].active_url.serialize(), "https://c.example/"sv);
}

TEST_CASE(detaching_an_empty_window_discards_it_without_a_closed_unit)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));

    auto window = TRY_OR_FAIL(store->window_opened());
    store->window_detached(window);

    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM Sessions;"_string), 0);
    EXPECT(!store->has_closed_units());
}

TEST_CASE(failed_empty_window_detach_retries_from_the_flush)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));

    auto window = TRY_OR_FAIL(store->window_opened());
    TRY_OR_FAIL(database->execute_raw("CREATE TRIGGER InjectedFailure BEFORE DELETE ON Sessions BEGIN SELECT RAISE(ABORT, 'injected'); END;"sv));
    store->window_detached(window);

    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM Sessions;"_string), 1);
    EXPECT(!store->has_closed_units());

    TRY_OR_FAIL(database->execute_raw("DROP TRIGGER InjectedFailure;"sv));
    store->flush_dirty_state();

    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM Sessions;"_string), 0);
    EXPECT(!store->has_closed_units());
}

TEST_CASE(empty_window_detach_waits_for_a_pending_tab_close)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));

    auto window = TRY_OR_FAIL(store->window_opened());
    auto tab = TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("about:blank"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
    store->update_tab_state({ .tab_id = tab, .history = make_snapshot({ "https://a.example/"sv }), .url = parse_url("https://a.example/"sv) });

    TRY_OR_FAIL(database->execute_raw("CREATE TRIGGER InjectedFailure BEFORE INSERT ON Sessions BEGIN SELECT RAISE(ABORT, 'injected'); END;"sv));
    EXPECT(store->tab_closed({ .tab_id = tab, .closed_at = UnixDateTime::now() }).is_error());
    store->window_detached(window);

    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM Sessions WHERE kind = 0;"_string), 1);
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM SessionTabs;"_string), 1);

    TRY_OR_FAIL(database->execute_raw("DROP TRIGGER InjectedFailure;"sv));
    store->flush_dirty_state();

    auto unit = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(unit.has_value());
    EXPECT(!unit->was_window);
    EXPECT_EQ(unit->tabs[0].active_url.serialize(), "https://a.example/"sv);
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM Sessions WHERE kind = 0;"_string), 0);
}

TEST_CASE(failed_detach_retries_from_the_flush)
{
    auto database = create_session_database();
    {
        auto store = TRY_OR_FAIL(SessionStore::create(*database));
        auto window = TRY_OR_FAIL(store->window_opened());
        (void)TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("https://a.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
        auto middle = TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("https://b.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
        (void)TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("https://c.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));

        TRY_OR_FAIL(database->execute_raw("CREATE TRIGGER InjectedFailure BEFORE DELETE ON SessionTabs BEGIN SELECT RAISE(ABORT, 'injected'); END;"sv));
        store->tab_detached(middle);
        EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM SessionTabs;"_string), 3);

        TRY_OR_FAIL(database->execute_raw("DROP TRIGGER InjectedFailure;"sv));
        store->flush_dirty_state();
        EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM SessionTabs;"_string), 2);
    }

    auto store = TRY_OR_FAIL(SessionStore::create(*database));
    auto unit = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(unit.has_value());
    EXPECT_EQ(unit->tabs.size(), 2uz);
    EXPECT_EQ(unit->tabs[0].active_url.serialize(), "https://a.example/"sv);
    EXPECT_EQ(unit->tabs[1].active_url.serialize(), "https://c.example/"sv);
}

TEST_CASE(tab_placement_and_activation_persist_with_registration)
{
    auto database = create_session_database();
    {
        auto store = TRY_OR_FAIL(SessionStore::create(*database));
        auto window = TRY_OR_FAIL(store->window_opened());
        auto first = TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("https://a.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
        (void)first;
        (void)TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("https://b.example/"sv), .insertion_index = 0, .is_active = SessionStore::IsActive::Yes }));
    }

    auto store = TRY_OR_FAIL(SessionStore::create(*database));
    auto unit = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(unit.has_value());
    EXPECT_EQ(unit->tabs.size(), 2uz);
    EXPECT_EQ(unit->tabs[0].active_url.serialize(), "https://b.example/"sv);
    EXPECT_EQ(unit->tabs[1].active_url.serialize(), "https://a.example/"sv);
    EXPECT_EQ(unit->active_tab_index, 0);
}

TEST_CASE(closing_a_tab_commits_the_remaining_active_index)
{
    auto database = create_session_database();
    {
        auto store = TRY_OR_FAIL(SessionStore::create(*database));
        auto window = TRY_OR_FAIL(store->window_opened());
        auto first = TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("https://a.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
        auto second = TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("https://b.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
        (void)TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("https://c.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
        store->active_tab_changed(second);
        TRY_OR_FAIL(store->tab_closed({ .tab_id = first, .closed_at = UnixDateTime::from_seconds_since_epoch(100) }));
    }

    auto store = TRY_OR_FAIL(SessionStore::create(*database));
    auto window_unit = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(window_unit.has_value());
    EXPECT(window_unit->was_window);
    EXPECT_EQ(window_unit->tabs.size(), 2uz);
    EXPECT_EQ(window_unit->tabs[0].active_url.serialize(), "https://b.example/"sv);
    EXPECT_EQ(window_unit->active_tab_index, 0);
}

TEST_CASE(child_close_retries_against_its_retired_windows_unit)
{
    auto database = create_session_database();
    {
        auto store = TRY_OR_FAIL(SessionStore::create(*database));
        auto window = TRY_OR_FAIL(store->window_opened());
        (void)TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("https://a.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
        auto middle = TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("https://b.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
        (void)TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("https://c.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));

        TRY_OR_FAIL(database->execute_raw("CREATE TRIGGER InjectedFailure BEFORE INSERT ON Sessions BEGIN SELECT RAISE(ABORT, 'injected'); END;"sv));
        EXPECT(store->tab_closed({ .tab_id = middle, .closed_at = UnixDateTime::from_seconds_since_epoch(100) }).is_error());
        TRY_OR_FAIL(store->window_closing({ .window_id = window, .active_tab_index = 0, .closed_at = UnixDateTime::from_seconds_since_epoch(200) }));

        // The child retry succeeds against the retired window's still-open unit; the parent close
        // is then forced to keep failing.
        TRY_OR_FAIL(database->execute_raw("DROP TRIGGER InjectedFailure;"sv));
        TRY_OR_FAIL(database->execute_raw("CREATE TRIGGER InjectedKindFailure BEFORE UPDATE OF kind ON Sessions BEGIN SELECT RAISE(ABORT, 'injected'); END;"sv));
        store->flush_dirty_state();
        EXPECT(store->has_closed_units());
    }
    TRY_OR_FAIL(database->execute_raw("DROP TRIGGER InjectedKindFailure;"sv));

    auto store = TRY_OR_FAIL(SessionStore::create(*database));
    auto window_unit = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(window_unit.has_value());
    EXPECT(window_unit->was_window);
    EXPECT_EQ(window_unit->tabs.size(), 2uz);
    EXPECT_EQ(window_unit->tabs[0].active_url.serialize(), "https://a.example/"sv);
    EXPECT_EQ(window_unit->tabs[1].active_url.serialize(), "https://c.example/"sv);

    auto tab_unit = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(tab_unit.has_value());
    EXPECT(!tab_unit->was_window);
    EXPECT_EQ(tab_unit->tabs[0].active_url.serialize(), "https://b.example/"sv);
}

TEST_CASE(clearing_history_keeps_a_tombstone_when_deletion_fails)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));

    auto window = TRY_OR_FAIL(store->window_opened());
    auto tab = TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("about:blank"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
    store->update_tab_state({ .tab_id = tab, .history = make_snapshot({ "https://a.example/"sv }), .url = parse_url("https://a.example/"sv) });

    TRY_OR_FAIL(database->execute_raw("CREATE TRIGGER InjectedFailure BEFORE INSERT ON Sessions BEGIN SELECT RAISE(ABORT, 'injected'); END;"sv));
    EXPECT(store->tab_closed({ .tab_id = tab, .closed_at = UnixDateTime::now() }).is_error());
    TRY_OR_FAIL(database->execute_raw("DROP TRIGGER InjectedFailure;"sv));
    TRY_OR_FAIL(database->execute_raw("CREATE TRIGGER InjectedDeleteFailure BEFORE DELETE ON SessionTabs BEGIN SELECT RAISE(ABORT, 'injected'); END;"sv));

    EXPECT(store->remove_entries_accessed_since(UnixDateTime {}).is_error());
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM SessionTabs;"_string), 1);

    TRY_OR_FAIL(database->execute_raw("DROP TRIGGER InjectedDeleteFailure;"sv));
    store->flush_dirty_state();

    EXPECT(!store->has_closed_units());
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM SessionTabs;"_string), 0);
}

TEST_CASE(clearing_persisted_history_retries_when_deletion_fails)
{
    auto database = create_session_database();
    {
        auto store = TRY_OR_FAIL(SessionStore::create(*database));

        auto tab = TRY_OR_FAIL(store->tab_opened({ .window_id = {}, .initial_url = parse_url("https://a.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
        TRY_OR_FAIL(store->tab_closed({ .tab_id = tab, .closed_at = UnixDateTime::from_seconds_since_epoch(100) }));

        TRY_OR_FAIL(database->execute_raw("CREATE TRIGGER InjectedFailure BEFORE DELETE ON Sessions BEGIN SELECT RAISE(ABORT, 'injected'); END;"sv));
        EXPECT(store->remove_entries_accessed_since(UnixDateTime {}).is_error());
        EXPECT(!store->has_closed_units());
        EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM Sessions WHERE kind = 1;"_string), 1);

        auto newer_tab = TRY_OR_FAIL(store->tab_opened({ .window_id = {}, .initial_url = parse_url("https://b.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
        TRY_OR_FAIL(store->tab_closed({ .tab_id = newer_tab, .closed_at = UnixDateTime::from_seconds_since_epoch(200) }));

        TRY_OR_FAIL(database->execute_raw("DROP TRIGGER InjectedFailure;"sv));
        store->flush_dirty_state();

        EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM Sessions WHERE kind = 1;"_string), 1);
    }

    auto reopened_store = TRY_OR_FAIL(SessionStore::create(*database));
    auto unit = TRY_OR_FAIL(reopened_store->take_most_recently_closed());
    EXPECT(unit.has_value());
    EXPECT_EQ(unit->tabs[0].active_url.serialize(), "https://b.example/"sv);
    EXPECT(!reopened_store->has_closed_units());
}

TEST_CASE(clearing_history_drops_pending_closes)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));

    auto window = TRY_OR_FAIL(store->window_opened());
    auto tab = TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("about:blank"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
    store->update_tab_state({ .tab_id = tab, .history = make_snapshot({ "https://a.example/"sv }), .url = parse_url("https://a.example/"sv) });

    TRY_OR_FAIL(database->execute_raw("CREATE TRIGGER InjectedFailure BEFORE INSERT ON Sessions BEGIN SELECT RAISE(ABORT, 'injected'); END;"sv));
    EXPECT(store->tab_closed({ .tab_id = tab, .closed_at = UnixDateTime::now() }).is_error());
    TRY_OR_FAIL(database->execute_raw("DROP TRIGGER InjectedFailure;"sv));

    TRY_OR_FAIL(store->remove_entries_accessed_since(UnixDateTime {}));
    store->flush_dirty_state();

    EXPECT(!store->has_closed_units());
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM SessionTabs;"_string), 0);
}

TEST_CASE(quitting_flushes_without_demoting_and_recovery_restores)
{
    auto database = create_session_database();

    {
        auto store = TRY_OR_FAIL(SessionStore::create(*database));
        auto window = TRY_OR_FAIL(store->window_opened());
        auto tab = TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("about:blank"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
        store->update_tab_state({ .tab_id = tab, .history = make_snapshot({ "https://a.example/"sv, "https://b.example/"sv }), .url = parse_url("https://b.example/"sv) });

        store->application_quitting();
        TRY_OR_FAIL(store->tab_closed({ .tab_id = tab, .closed_at = UnixDateTime::now() }));
        TRY_OR_FAIL(store->window_closing({ .window_id = window, .active_tab_index = 0, .closed_at = UnixDateTime::now() }));

        EXPECT(!store->has_closed_units());
        EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM Sessions WHERE kind = 0;"_string), 1);
    }

    auto reopened_store = TRY_OR_FAIL(SessionStore::create(*database));
    EXPECT(reopened_store->has_closed_units());
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM Sessions WHERE kind = 2;"_string), 1);

    auto unit = TRY_OR_FAIL(reopened_store->take_most_recently_closed());
    EXPECT(unit.has_value());
    EXPECT(unit->was_window);
    EXPECT_EQ(unit->tabs.size(), 1uz);
    EXPECT_EQ(unit->tabs[0].active_url.serialize(), "https://b.example/"sv);
    EXPECT(unit->tabs[0].history.has_value());
    EXPECT_EQ(unit->tabs[0].history->entries.size(), 2uz);
}

TEST_CASE(aborted_quit_resumes_demotion)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));

    auto tab = TRY_OR_FAIL(store->tab_opened({ .window_id = {}, .initial_url = parse_url("about:blank"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
    store->update_tab_state({ .tab_id = tab, .history = make_snapshot({ "https://a.example/"sv }), .url = parse_url("https://a.example/"sv) });

    store->application_quitting();
    store->application_quit_aborted();
    TRY_OR_FAIL(store->tab_closed({ .tab_id = tab, .closed_at = UnixDateTime::now() }));

    EXPECT(store->has_closed_units());
}

TEST_CASE(a_first_run_counts_as_following_a_clean_exit)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));
    EXPECT_EQ(store->consecutive_unclean_exits(), 0u);
}

TEST_CASE(a_corrupt_lifecycle_row_counts_as_following_a_clean_exit)
{
    auto database = create_session_database();
    TRY_OR_FAIL(database->execute_raw("INSERT INTO SessionLifecycle (id, clean_exit, consecutive_unclean_exits) VALUES (1, 0, -1);"sv));

    EXPECT_EQ(TRY_OR_FAIL(SessionStore::create(*database))->consecutive_unclean_exits(), 0u);

    // The run start rewrote the row, so the next run counts the one before it as unclean.
    EXPECT_EQ(TRY_OR_FAIL(SessionStore::create(*database))->consecutive_unclean_exits(), 1u);
}

TEST_CASE(unclean_exits_count_up_until_a_clean_exit)
{
    auto database = create_session_database();

    // A store destroyed without mark_clean_exit() is what a crash leaves behind.
    (void)TRY_OR_FAIL(SessionStore::create(*database));
    EXPECT_EQ(TRY_OR_FAIL(SessionStore::create(*database))->consecutive_unclean_exits(), 1u);
    {
        auto store = TRY_OR_FAIL(SessionStore::create(*database));
        EXPECT_EQ(store->consecutive_unclean_exits(), 2u);
        store->mark_clean_exit();
    }
    EXPECT_EQ(TRY_OR_FAIL(SessionStore::create(*database))->consecutive_unclean_exits(), 0u);
}

TEST_CASE(the_default_policy_keeps_leftover_windows_for_reopening)
{
    auto database = create_session_database();
    {
        auto store = TRY_OR_FAIL(SessionStore::create(*database));
        auto window = TRY_OR_FAIL(store->window_opened());
        (void)open_tab(*store, window, "https://a.example/"sv);
        quit_cleanly(*store, { window });
    }

    auto store = TRY_OR_FAIL(SessionStore::create(*database));
    EXPECT(store->take_launch_plan().is_empty());
    EXPECT(store->has_closed_units());
}

TEST_CASE(everything_re_adopts_leftover_windows_in_place)
{
    auto database = create_session_database();
    SessionWindowId first_window = 0;
    SessionWindowId second_window = 0;
    SessionTabId a = 0;
    SessionTabId b = 0;
    SessionTabId c = 0;
    {
        auto store = TRY_OR_FAIL(SessionStore::create(*database));
        first_window = TRY_OR_FAIL(store->window_opened());
        second_window = TRY_OR_FAIL(store->window_opened());
        a = open_tab(*store, first_window, "https://a.example/"sv);
        b = open_tab(*store, first_window, "https://b.example/"sv);
        c = open_tab(*store, second_window, "https://c.example/"sv);
        store->active_tab_changed(b);
        // The first window ends up frontmost.
        store->window_activated(second_window);
        store->window_activated(first_window);
        quit_cleanly(*store, { first_window, second_window });
    }

    auto store = TRY_OR_FAIL(SessionStore::create(*database, SessionLaunchPolicy::Everything));
    auto plan = store->take_launch_plan();
    EXPECT_EQ(plan.size(), 2uz);
    EXPECT_EQ(plan[0].window_id, second_window);
    EXPECT_EQ(plan[0].tabs.size(), 1uz);
    EXPECT_EQ(plan[0].tabs[0].tab_id, c);
    EXPECT_EQ(plan[1].window_id, first_window);
    EXPECT_EQ(plan[1].tabs.size(), 2uz);
    EXPECT_EQ(plan[1].tabs[0].tab_id, a);
    EXPECT_EQ(plan[1].tabs[1].tab_id, b);
    EXPECT_EQ(plan[1].tabs[1].url.serialize(), "https://b.example/"sv);
    EXPECT_EQ(plan[1].active_tab_index, 1);
    EXPECT(!store->has_closed_units());

    // The plan is handed over once.
    EXPECT(store->take_launch_plan().is_empty());
}

TEST_CASE(a_never_selected_tab_keeps_its_history_across_relaunches)
{
    auto database = create_session_database();
    SessionWindowId window = 0;
    SessionTabId tab = 0;
    {
        auto store = TRY_OR_FAIL(SessionStore::create(*database));
        window = TRY_OR_FAIL(store->window_opened());
        tab = open_tab(*store, window, "about:blank"sv);
        store->update_tab_state({ .tab_id = tab, .history = make_snapshot({ "https://a.example/"sv, "https://b.example/"sv }), .url = parse_url("https://b.example/"sv) });
        quit_cleanly(*store, { window });
    }

    // Relaunches that never select the tab never read or rewrite its rows.
    for (int relaunch = 0; relaunch < 2; ++relaunch) {
        auto store = TRY_OR_FAIL(SessionStore::create(*database, SessionLaunchPolicy::Everything));
        EXPECT_EQ(store->take_launch_plan().size(), 1uz);
        quit_cleanly(*store, { window });
    }

    auto store = TRY_OR_FAIL(SessionStore::create(*database, SessionLaunchPolicy::Everything));
    EXPECT_EQ(store->take_launch_plan().size(), 1uz);
    auto history = store->load_tab_history(tab);
    EXPECT(history.has_value());
    EXPECT_EQ(history->entries.size(), 2uz);
    EXPECT_EQ(history->current_used_step_index, 1uz);
}

TEST_CASE(pinned_only_splits_pinned_tabs_from_the_rest)
{
    auto database = create_session_database();
    SessionWindowId window = 0;
    SessionTabId first_pinned = 0;
    SessionTabId second_pinned = 0;
    {
        auto store = TRY_OR_FAIL(SessionStore::create(*database));
        window = TRY_OR_FAIL(store->window_opened());
        first_pinned = open_tab(*store, window, "https://a.example/"sv);
        second_pinned = open_tab(*store, window, "https://b.example/"sv);
        auto unpinned = open_tab(*store, window, "https://c.example/"sv);
        TRY_OR_FAIL(store->tab_pinned_changed(first_pinned, true));
        TRY_OR_FAIL(store->tab_pinned_changed(second_pinned, true));
        store->active_tab_changed(unpinned);
        quit_cleanly(*store, { window });
    }

    auto store = TRY_OR_FAIL(SessionStore::create(*database, SessionLaunchPolicy::PinnedOnly));
    auto plan = store->take_launch_plan();
    EXPECT_EQ(plan.size(), 1uz);
    EXPECT(plan[0].window_id != window);
    EXPECT_EQ(plan[0].tabs.size(), 2uz);
    EXPECT_EQ(plan[0].tabs[0].tab_id, first_pinned);
    EXPECT_EQ(plan[0].tabs[1].tab_id, second_pinned);
    EXPECT(plan[0].tabs[0].pinned);
    EXPECT(plan[0].tabs[1].pinned);

    // The unpinned remainder stays on the Reopen Closed Window stack, as the same unit.
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT kind FROM Sessions WHERE id = {};", window))), 2);
    auto unit = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(unit.has_value());
    EXPECT(unit->was_window);
    EXPECT_EQ(unit->origin, ClosedSessionUnit::Origin::StartupRecovery);
    EXPECT_EQ(unit->tabs.size(), 1uz);
    EXPECT_EQ(unit->tabs[0].active_url.serialize(), "https://c.example/"sv);
}

TEST_CASE(pinned_only_leaves_no_unit_for_a_window_with_only_pinned_tabs)
{
    auto database = create_session_database();
    SessionWindowId window = 0;
    {
        auto store = TRY_OR_FAIL(SessionStore::create(*database));
        window = TRY_OR_FAIL(store->window_opened());
        auto first = open_tab(*store, window, "https://a.example/"sv);
        auto second = open_tab(*store, window, "https://b.example/"sv);
        TRY_OR_FAIL(store->tab_pinned_changed(first, true));
        TRY_OR_FAIL(store->tab_pinned_changed(second, true));
        quit_cleanly(*store, { window });
    }

    auto store = TRY_OR_FAIL(SessionStore::create(*database, SessionLaunchPolicy::PinnedOnly));
    EXPECT_EQ(store->take_launch_plan().size(), 1uz);
    EXPECT(!store->has_closed_units());
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT COUNT(*) FROM Sessions WHERE id = {};", window))), 0);
}

TEST_CASE(pinned_only_keeps_a_window_without_pins_for_reopening)
{
    auto database = create_session_database();
    {
        auto store = TRY_OR_FAIL(SessionStore::create(*database));
        auto window = TRY_OR_FAIL(store->window_opened());
        (void)open_tab(*store, window, "https://a.example/"sv);
        quit_cleanly(*store, { window });
    }

    auto store = TRY_OR_FAIL(SessionStore::create(*database, SessionLaunchPolicy::PinnedOnly));
    EXPECT(store->take_launch_plan().is_empty());
    EXPECT(store->has_closed_units());
}

TEST_CASE(closing_the_last_window_restores_it_at_launch)
{
    auto database = create_session_database();
    SessionWindowId window = 0;
    {
        auto store = TRY_OR_FAIL(SessionStore::create(*database));
        window = TRY_OR_FAIL(store->window_opened());
        (void)open_tab(*store, window, "https://a.example/"sv);
        (void)open_tab(*store, window, "https://b.example/"sv);
        TRY_OR_FAIL(store->window_closing({ .window_id = window, .active_tab_index = 1, .closed_at = UnixDateTime::now() }));
        store->mark_clean_exit();
    }

    auto store = TRY_OR_FAIL(SessionStore::create(*database, SessionLaunchPolicy::Everything));
    auto plan = store->take_launch_plan();
    EXPECT_EQ(plan.size(), 1uz);
    EXPECT_EQ(plan[0].window_id, window);
    EXPECT_EQ(plan[0].tabs.size(), 2uz);
    EXPECT_EQ(plan[0].active_tab_index, 1);
    EXPECT(!store->has_closed_units());
}

TEST_CASE(pinned_only_restores_the_last_windows_pins)
{
    auto database = create_session_database();
    SessionWindowId window = 0;
    {
        auto store = TRY_OR_FAIL(SessionStore::create(*database));
        window = TRY_OR_FAIL(store->window_opened());
        auto pinned = open_tab(*store, window, "https://a.example/"sv);
        (void)open_tab(*store, window, "https://b.example/"sv);
        TRY_OR_FAIL(store->tab_pinned_changed(pinned, true));
        TRY_OR_FAIL(store->window_closing({ .window_id = window, .active_tab_index = 0, .closed_at = UnixDateTime::now() }));
        store->mark_clean_exit();
    }

    auto store = TRY_OR_FAIL(SessionStore::create(*database, SessionLaunchPolicy::PinnedOnly));
    auto plan = store->take_launch_plan();
    EXPECT_EQ(plan.size(), 1uz);
    EXPECT_EQ(plan[0].tabs.size(), 1uz);
    auto unit = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(unit.has_value());
    EXPECT_EQ(unit->tabs.size(), 1uz);
    EXPECT_EQ(unit->tabs[0].active_url.serialize(), "https://b.example/"sv);
}

TEST_CASE(closing_one_of_two_windows_doesnt_restore_it_at_launch)
{
    auto database = create_session_database();
    SessionWindowId second_window = 0;
    {
        auto store = TRY_OR_FAIL(SessionStore::create(*database));
        auto first_window = TRY_OR_FAIL(store->window_opened());
        second_window = TRY_OR_FAIL(store->window_opened());
        (void)open_tab(*store, first_window, "https://a.example/"sv);
        (void)open_tab(*store, second_window, "https://b.example/"sv);
        TRY_OR_FAIL(store->window_closing({ .window_id = first_window, .active_tab_index = 0, .closed_at = UnixDateTime::now() }));
        quit_cleanly(*store, { second_window });
    }

    auto store = TRY_OR_FAIL(SessionStore::create(*database, SessionLaunchPolicy::Everything));
    auto plan = store->take_launch_plan();
    EXPECT_EQ(plan.size(), 1uz);
    EXPECT_EQ(plan[0].window_id, second_window);
    EXPECT(store->has_closed_units());
}

TEST_CASE(opening_a_window_cancels_the_last_windows_restore)
{
    auto database = create_session_database();
    {
        auto store = TRY_OR_FAIL(SessionStore::create(*database));
        auto window = TRY_OR_FAIL(store->window_opened());
        (void)open_tab(*store, window, "https://a.example/"sv);
        TRY_OR_FAIL(store->window_closing({ .window_id = window, .active_tab_index = 0, .closed_at = UnixDateTime::now() }));
        // A window that's still empty at the quit is discarded at the next launch, so only the flag's fate matters.
        (void)TRY_OR_FAIL(store->window_opened());
        store->mark_clean_exit();
    }

    auto store = TRY_OR_FAIL(SessionStore::create(*database, SessionLaunchPolicy::Everything));
    EXPECT(store->take_launch_plan().is_empty());
    EXPECT(store->has_closed_units());
}

TEST_CASE(reopening_the_last_window_cancels_its_restore)
{
    auto database = create_session_database();
    {
        auto store = TRY_OR_FAIL(SessionStore::create(*database));
        auto window = TRY_OR_FAIL(store->window_opened());
        (void)open_tab(*store, window, "https://a.example/"sv);
        TRY_OR_FAIL(store->window_closing({ .window_id = window, .active_tab_index = 0, .closed_at = UnixDateTime::now() }));
        EXPECT(TRY_OR_FAIL(store->take_most_recently_closed()).has_value());
        store->mark_clean_exit();
    }

    auto store = TRY_OR_FAIL(SessionStore::create(*database, SessionLaunchPolicy::Everything));
    EXPECT(store->take_launch_plan().is_empty());
}

TEST_CASE(clearing_history_cancels_the_last_windows_restore)
{
    auto database = create_session_database();
    {
        auto store = TRY_OR_FAIL(SessionStore::create(*database));
        auto window = TRY_OR_FAIL(store->window_opened());
        (void)open_tab(*store, window, "https://a.example/"sv);
        TRY_OR_FAIL(store->window_closing({ .window_id = window, .active_tab_index = 0, .closed_at = UnixDateTime::now() }));
        TRY_OR_FAIL(store->remove_entries_accessed_since(UnixDateTime::epoch()));
        store->mark_clean_exit();
    }

    auto store = TRY_OR_FAIL(SessionStore::create(*database, SessionLaunchPolicy::Everything));
    EXPECT(store->take_launch_plan().is_empty());
    EXPECT(!store->has_closed_units());
}

TEST_CASE(a_second_unclean_exit_in_a_row_stops_launch_restore)
{
    auto database = create_session_database();
    {
        auto store = TRY_OR_FAIL(SessionStore::create(*database));
        auto window = TRY_OR_FAIL(store->window_opened());
        (void)open_tab(*store, window, "https://a.example/"sv);
        // Destroyed without mark_clean_exit(): a crash.
    }
    {
        auto store = TRY_OR_FAIL(SessionStore::create(*database, SessionLaunchPolicy::Everything));
        EXPECT_EQ(store->take_launch_plan().size(), 1uz);
        // And a second crash.
    }

    auto store = TRY_OR_FAIL(SessionStore::create(*database, SessionLaunchPolicy::Everything));
    EXPECT(store->take_launch_plan().is_empty());
    auto unit = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(unit.has_value());
    EXPECT_EQ(unit->origin, ClosedSessionUnit::Origin::StartupRecovery);
}

TEST_CASE(a_clean_exit_resumes_launch_restore)
{
    auto database = create_session_database();
    // Two crashes in a row.
    for (int run = 0; run < 2; ++run) {
        auto store = TRY_OR_FAIL(SessionStore::create(*database, SessionLaunchPolicy::Everything));
        auto window = TRY_OR_FAIL(store->window_opened());
        (void)open_tab(*store, window, "https://a.example/"sv);
    }
    SessionWindowId window = 0;
    {
        auto store = TRY_OR_FAIL(SessionStore::create(*database, SessionLaunchPolicy::Everything));
        EXPECT(store->take_launch_plan().is_empty());
        window = TRY_OR_FAIL(store->window_opened());
        (void)open_tab(*store, window, "https://b.example/"sv);
        quit_cleanly(*store, { window });
    }

    auto store = TRY_OR_FAIL(SessionStore::create(*database, SessionLaunchPolicy::Everything));
    auto plan = store->take_launch_plan();
    EXPECT_EQ(plan.size(), 1uz);
    EXPECT_EQ(plan[0].window_id, window);
}

TEST_CASE(everything_moves_pinned_tabs_ahead_of_unpinned_ones)
{
    auto database = create_session_database();
    SessionWindowId window = 0;
    SessionTabId a = 0;
    SessionTabId b = 0;
    SessionTabId c = 0;
    {
        auto store = TRY_OR_FAIL(SessionStore::create(*database));
        window = TRY_OR_FAIL(store->window_opened());
        a = open_tab(*store, window, "https://a.example/"sv);
        b = open_tab(*store, window, "https://b.example/"sv);
        c = open_tab(*store, window, "https://c.example/"sv);
        store->active_tab_changed(b);
        quit_cleanly(*store, { window });
    }

    // A saved session whose last tab is pinned, with the unpinned tabs still ahead of it.
    TRY_OR_FAIL(database->execute_raw(ByteString::formatted("UPDATE SessionTabs SET pinned = 1 WHERE id = {};", c)));

    auto store = TRY_OR_FAIL(SessionStore::create(*database, SessionLaunchPolicy::Everything));
    auto plan = store->take_launch_plan();
    EXPECT_EQ(plan.size(), 1uz);
    EXPECT_EQ(plan[0].tabs.size(), 3uz);
    EXPECT_EQ(plan[0].tabs[0].tab_id, c);
    EXPECT(plan[0].tabs[0].pinned);
    EXPECT_EQ(plan[0].tabs[1].tab_id, a);
    EXPECT_EQ(plan[0].tabs[2].tab_id, b);
    EXPECT_EQ(plan[0].active_tab_index, 2);

    // The corrected order is saved too.
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT tab_ordinal FROM SessionTabs WHERE id = {};", c))), 0);
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT tab_ordinal FROM SessionTabs WHERE id = {};", b))), 2);
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT active_tab_index FROM Sessions WHERE id = {};", window))), 2);
}

TEST_CASE(a_corrupt_tab_row_drops_only_that_tab_from_the_launch_plan)
{
    auto database = create_session_database();
    SessionTabId a = 0;
    SessionTabId b = 0;
    SessionTabId c = 0;
    {
        auto store = TRY_OR_FAIL(SessionStore::create(*database));
        auto window = TRY_OR_FAIL(store->window_opened());
        a = open_tab(*store, window, "https://a.example/"sv);
        b = open_tab(*store, window, "https://b.example/"sv);
        c = open_tab(*store, window, "https://c.example/"sv);
        quit_cleanly(*store, { window });
    }
    TRY_OR_FAIL(database->execute_raw(MUST(String::formatted("UPDATE SessionTabs SET active_url = 'not a url' WHERE id = {};", b)).to_byte_string()));

    auto store = TRY_OR_FAIL(SessionStore::create(*database, SessionLaunchPolicy::Everything));
    auto plan = store->take_launch_plan();
    EXPECT_EQ(plan.size(), 1uz);
    EXPECT_EQ(plan[0].tabs.size(), 2uz);
    EXPECT_EQ(plan[0].tabs[0].tab_id, a);
    EXPECT_EQ(plan[0].tabs[1].tab_id, c);
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT COUNT(*) FROM SessionTabs WHERE id = {};", b))), 0);
}

TEST_CASE(a_window_whose_every_tab_row_is_corrupt_leaves_no_launch_plan_entry)
{
    auto database = create_session_database();
    SessionWindowId emptied = 0;
    SessionTabId kept = 0;
    {
        auto store = TRY_OR_FAIL(SessionStore::create(*database));
        emptied = TRY_OR_FAIL(store->window_opened());
        auto lost = open_tab(*store, emptied, "https://lost.example/"sv);
        auto other = TRY_OR_FAIL(store->window_opened());
        kept = open_tab(*store, other, "https://kept.example/"sv);
        quit_cleanly(*store, { emptied, other });
        TRY_OR_FAIL(database->execute_raw(MUST(String::formatted("UPDATE SessionTabs SET active_url = 'not a url' WHERE id = {};", lost)).to_byte_string()));
    }

    auto store = TRY_OR_FAIL(SessionStore::create(*database, SessionLaunchPolicy::Everything));
    auto plan = store->take_launch_plan();
    EXPECT_EQ(plan.size(), 1uz);
    EXPECT_EQ(plan[0].tabs.size(), 1uz);
    EXPECT_EQ(plan[0].tabs[0].tab_id, kept);
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT COUNT(*) FROM Sessions WHERE id = {};", emptied))), 0);
}

TEST_CASE(pinned_only_with_a_corrupt_row_in_a_window_without_pins_drops_only_that_tab)
{
    auto database = create_session_database();
    SessionTabId a = 0;
    SessionTabId b = 0;
    SessionTabId c = 0;
    {
        auto store = TRY_OR_FAIL(SessionStore::create(*database));
        auto window = TRY_OR_FAIL(store->window_opened());
        a = open_tab(*store, window, "https://a.example/"sv);
        b = open_tab(*store, window, "https://b.example/"sv);
        c = open_tab(*store, window, "https://c.example/"sv);
        quit_cleanly(*store, { window });
    }
    TRY_OR_FAIL(database->execute_raw(MUST(String::formatted("UPDATE SessionTabs SET active_url = 'not a url' WHERE id = {};", b)).to_byte_string()));

    auto store = TRY_OR_FAIL(SessionStore::create(*database, SessionLaunchPolicy::PinnedOnly));
    EXPECT(store->take_launch_plan().is_empty());
    EXPECT(store->has_closed_units());
    auto unit = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(unit.has_value());
    EXPECT_EQ(unit->tabs.size(), 2uz);
    EXPECT_EQ(unit->tabs[0].active_url.serialize(), "https://a.example/"sv);
    EXPECT_EQ(unit->tabs[1].active_url.serialize(), "https://c.example/"sv);
    (void)a;
    (void)c;
}

TEST_CASE(pinned_only_maps_the_active_tab_into_the_pinned_window_and_the_remainder)
{
    auto database = create_session_database();
    SessionTabId p1 = 0;
    SessionTabId p2 = 0;
    {
        auto store = TRY_OR_FAIL(SessionStore::create(*database));
        auto window = TRY_OR_FAIL(store->window_opened());
        p1 = open_tab(*store, window, "https://p1.example/"sv);
        (void)open_tab(*store, window, "https://u1.example/"sv);
        p2 = open_tab(*store, window, "https://p2.example/"sv);
        (void)open_tab(*store, window, "https://u2.example/"sv);
        TRY_OR_FAIL(store->tab_pinned_changed(p1, true));
        TRY_OR_FAIL(store->tab_pinned_changed(p2, true));
        store->active_tab_changed(p2);
        quit_cleanly(*store, { window });
    }

    auto store = TRY_OR_FAIL(SessionStore::create(*database, SessionLaunchPolicy::PinnedOnly));
    auto plan = store->take_launch_plan();
    EXPECT_EQ(plan.size(), 1uz);
    EXPECT_EQ(plan[0].tabs.size(), 2uz);
    EXPECT_EQ(plan[0].tabs[0].tab_id, p1);
    EXPECT_EQ(plan[0].tabs[1].tab_id, p2);
    EXPECT_EQ(plan[0].active_tab_index, 1);

    auto unit = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(unit.has_value());
    EXPECT_EQ(unit->tabs.size(), 2uz);
    EXPECT_EQ(unit->tabs[0].active_url.serialize(), "https://u1.example/"sv);
    EXPECT_EQ(unit->tabs[1].active_url.serialize(), "https://u2.example/"sv);
}

TEST_CASE(a_transient_store_has_no_launch_plan)
{
    auto store = SessionStore::create();
    EXPECT(store->take_launch_plan().is_empty());
    EXPECT(!store->load_tab_history(1).has_value());
}

static constexpr SessionWindowGeometry test_geometry { .x = 10, .y = 20, .width = 800, .height = 600, .maximized = true };

TEST_CASE(window_geometry_waits_for_a_flush)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));
    auto window = TRY_OR_FAIL(store->window_opened());
    (void)open_tab(*store, window, "https://a.example/"sv);

    store->window_geometry_changed(window, { .x = 10, .y = 20, .width = 800, .height = 600, .maximized = false });
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT COUNT(*) FROM Sessions WHERE id = {} AND width IS NULL;", window))), 1);

    store->flush_dirty_state();
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT width FROM Sessions WHERE id = {};", window))), 800);
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT maximized FROM Sessions WHERE id = {};", window))), 0);
}

TEST_CASE(a_closed_window_keeps_its_geometry)
{
    auto database = create_session_database();
    SessionWindowId first_window = 0;
    {
        auto store = TRY_OR_FAIL(SessionStore::create(*database));
        first_window = TRY_OR_FAIL(store->window_opened());
        auto second_window = TRY_OR_FAIL(store->window_opened());
        (void)open_tab(*store, first_window, "https://a.example/"sv);
        (void)open_tab(*store, second_window, "https://b.example/"sv);
        store->window_geometry_changed(first_window, test_geometry);
        TRY_OR_FAIL(store->window_closing({ .window_id = first_window, .active_tab_index = 0, .closed_at = UnixDateTime::now() }));
        quit_cleanly(*store, { second_window });
    }

    // After a relaunch, the unit's geometry comes from its row.
    auto store = TRY_OR_FAIL(SessionStore::create(*database));
    Optional<ClosedSessionUnit> first_window_unit;
    for (;;) {
        auto unit = TRY_OR_FAIL(store->take_most_recently_closed());
        if (!unit.has_value())
            break;
        if (unit->tabs[0].active_url.serialize() == "https://a.example/"sv)
            first_window_unit = unit.release_value();
    }
    EXPECT(first_window_unit.has_value());
    EXPECT(first_window_unit->geometry.has_value());
    EXPECT(*first_window_unit->geometry == test_geometry);
}

TEST_CASE(transient_closed_windows_keep_their_geometry)
{
    auto store = SessionStore::create();
    auto window = TRY_OR_FAIL(store->window_opened());
    (void)open_tab(*store, window, "https://a.example/"sv);
    store->window_geometry_changed(window, test_geometry);
    TRY_OR_FAIL(store->window_closing({ .window_id = window, .active_tab_index = 0, .closed_at = UnixDateTime::now() }));

    auto unit = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(unit.has_value());
    EXPECT(unit->geometry.has_value());
    EXPECT(*unit->geometry == test_geometry);
}

TEST_CASE(launch_plans_keep_window_geometry)
{
    for (auto policy : { SessionLaunchPolicy::Everything, SessionLaunchPolicy::PinnedOnly }) {
        auto database = create_session_database();
        {
            auto store = TRY_OR_FAIL(SessionStore::create(*database));
            auto window = TRY_OR_FAIL(store->window_opened());
            auto tab = open_tab(*store, window, "https://a.example/"sv);
            TRY_OR_FAIL(store->tab_pinned_changed(tab, true));
            store->window_geometry_changed(window, test_geometry);
            quit_cleanly(*store, { window });
        }

        auto store = TRY_OR_FAIL(SessionStore::create(*database, policy));
        auto plan = store->take_launch_plan();
        EXPECT_EQ(plan.size(), 1uz);
        EXPECT(plan[0].geometry.has_value());
        EXPECT(*plan[0].geometry == test_geometry);

        // The window the plan keeps has its row hold the geometry too.
        EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT COUNT(*) FROM Sessions WHERE id = {} AND x = 10 AND y = 20 AND width = 800 AND height = 600 AND maximized = 1;", plan[0].window_id))), 1);
    }
}

TEST_CASE(a_corrupt_saved_geometry_is_dropped_instead_of_failing_recovery)
{
    auto database = create_session_database();
    {
        auto store = TRY_OR_FAIL(SessionStore::create(*database));
        auto window = TRY_OR_FAIL(store->window_opened());
        (void)open_tab(*store, window, "https://a.example/"sv);
        store->window_geometry_changed(window, test_geometry);
        store->flush_dirty_state();
        TRY_OR_FAIL(database->execute_raw("UPDATE Sessions SET width = 'wide' WHERE kind = 0;"sv));
    }

    auto store = TRY_OR_FAIL(SessionStore::create(*database, SessionLaunchPolicy::Everything));
    auto plan = store->take_launch_plan();
    EXPECT_EQ(plan.size(), 1uz);
    EXPECT(!plan[0].geometry.has_value());
}

TEST_CASE(a_pending_tab_close_in_a_closing_window_leaves_the_saved_geometry)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));
    auto window = TRY_OR_FAIL(store->window_opened());
    (void)open_tab(*store, window, "https://a.example/"sv);
    auto second = open_tab(*store, window, "https://b.example/"sv);
    store->window_geometry_changed(window, test_geometry);
    store->flush_dirty_state();

    // The tab close fails and the window close stays pending, so the tab's close is retried against a window that's
    // already closing.
    TRY_OR_FAIL(database->execute_raw("CREATE TRIGGER InjectedTabFailure BEFORE INSERT ON Sessions BEGIN SELECT RAISE(ABORT, 'injected'); END;"sv));
    TRY_OR_FAIL(database->execute_raw("CREATE TRIGGER InjectedKindFailure BEFORE UPDATE OF kind ON Sessions BEGIN SELECT RAISE(ABORT, 'injected'); END;"sv));
    EXPECT(store->tab_closed({ .tab_id = second, .closed_at = UnixDateTime::from_seconds_since_epoch(100) }).is_error());
    (void)store->window_closing({ .window_id = window, .active_tab_index = 0, .closed_at = UnixDateTime::from_seconds_since_epoch(101) });

    // The row's width is changed behind the store's back, so a retry that rewrote the window's geometry would show.
    TRY_OR_FAIL(database->execute_raw("UPDATE Sessions SET width = 999;"sv));
    TRY_OR_FAIL(database->execute_raw("DROP TRIGGER InjectedTabFailure;"sv));
    store->flush_dirty_state();

    EXPECT_EQ(select_i64(*database, "SELECT width FROM Sessions WHERE kind = 0;"_string), 999);
}

TEST_CASE(retention_keeps_the_newest_closed_units)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));

    for (size_t i = 0; i < 27; ++i) {
        auto tab = TRY_OR_FAIL(store->tab_opened({ .window_id = {}, .initial_url = parse_url("about:blank"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
        store->update_tab_state({ .tab_id = tab, .history = make_snapshot({ "https://a.example/"sv }), .url = parse_url(MUST(String::formatted("https://tab{}.example/", i))) });
        TRY_OR_FAIL(store->tab_closed({ .tab_id = tab, .closed_at = UnixDateTime::from_seconds_since_epoch(static_cast<i64>(i + 1)) }));
    }
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM Sessions WHERE kind = 1;"_string), 25);

    for (size_t i = 0; i < 6; ++i) {
        auto window = TRY_OR_FAIL(store->window_opened());
        auto tab = TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("about:blank"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
        store->update_tab_state({ .tab_id = tab, .history = make_snapshot({ "https://a.example/"sv }), .url = parse_url("https://a.example/"sv) });
        TRY_OR_FAIL(store->window_closing({ .window_id = window, .active_tab_index = 0, .closed_at = UnixDateTime::from_seconds_since_epoch(static_cast<i64>(100 + i)) }));
    }
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM Sessions WHERE kind = 2;"_string), 5);

    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM SessionTabs;"_string), 30);
}

TEST_CASE(closed_window_retention_retires_older_stable_candidates_but_keeps_last_restore_checkpoint)
{
    auto database = create_session_database();
    Vector<SessionTabId> candidate_tabs;
    {
        auto store = MUST(SessionStore::create(*database));
        for (size_t index = 0; index < 7; ++index) {
            auto window = MUST(store->window_opened());
            auto url = parse_url(MUST(String::formatted("https://checkpoint-{}.example/state", index)));
            auto tab = open_tab(*store, window, url.serialize());
            candidate_tabs.append(tab);
            auto ticket = make_candidate_ticket(window, tab, 10 + index * 2, 700 + index);
            auto history = make_snapshot({ url.serialize().bytes_as_string_view() });
            MUST(store->save_tab_model_snapshot(window, make_release_snapshot(window, tab, url, TabLifecycle::Live, ticket.source_generation)));
            MUST(store->commit_hibernation_candidate({ .tab_id = tab, .history = history, .url = url }, ticket,
                make_release_snapshot(window, tab, url, TabLifecycle::Hibernating, ticket.source_generation), history, make_candidate_storage_snapshot()));
            MUST(store->finalize_hibernation_release(ticket, make_release_snapshot(window, tab, url, TabLifecycle::Hibernated, ticket.target_generation)));
            MUST(store->window_closing({ .window_id = window, .active_tab_index = 0, .closed_at = UnixDateTime::from_seconds_since_epoch(static_cast<i64>(100 + index)) }));
        }
    }

    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM Sessions WHERE kind = 2;"_string), 5);
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM TabHibernationCandidates;"_string), 5);
    auto recovered = MUST(SessionStore::create(*database, SessionLaunchPolicy::Everything, HibernationStartupRecoveryMode::RecoverCandidates));
    EXPECT(!MUST(recovered->load_hibernation_candidate(candidate_tabs[0])).has_value());
    auto last_checkpoint = MUST(recovered->load_hibernation_candidate(candidate_tabs.last()));
    ASSERT(last_checkpoint.has_value());
    EXPECT_EQ(last_checkpoint->candidate.phase, HibernationCandidatePhase::Hibernated);
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM Sessions WHERE kind = 0;"_string), 1);
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT id FROM Sessions WHERE kind = 0;"))), last_checkpoint->candidate.ticket.window_id);
}

TEST_CASE(remove_entries_accessed_since_deletes_closed_units)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));

    for (i64 time : { 100, 200 }) {
        auto tab = TRY_OR_FAIL(store->tab_opened({ .window_id = {}, .initial_url = parse_url("about:blank"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
        store->update_tab_state({ .tab_id = tab, .history = make_snapshot({ "https://a.example/"sv }), .url = parse_url("https://a.example/"sv) });
        TRY_OR_FAIL(store->tab_closed({ .tab_id = tab, .closed_at = UnixDateTime::from_seconds_since_epoch(time) }));
    }

    TRY_OR_FAIL(store->remove_entries_accessed_since(UnixDateTime::from_seconds_since_epoch(150)));

    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM Sessions WHERE kind = 1;"_string), 1);
    auto unit = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(unit.has_value());
    EXPECT(!store->has_closed_units());
}

TEST_CASE(create_requires_foreign_keys_enabled)
{
    auto database = TRY_OR_FAIL(Database::Database::create_memory_backed());
    TRY_OR_FAIL(SessionStore::migrate_schema(*database));

    auto result = SessionStore::create(*database);
    EXPECT(result.is_error());
    EXPECT_EQ(result.error().string_literal(), "Session storage relies on cascading deletes; open the connection with foreign keys enabled"sv);
}

TEST_CASE(transient_store_round_trips_in_memory)
{
    auto store = SessionStore::create();

    auto window = TRY_OR_FAIL(store->window_opened());
    auto tab = TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("about:blank"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
    store->update_tab_state({ .tab_id = tab, .history = make_snapshot({ "https://a.example/"sv, "https://b.example/"sv }), .url = parse_url("https://b.example/"sv) });
    TRY_OR_FAIL(store->tab_closed({ .tab_id = tab, .closed_at = UnixDateTime::now() }));

    auto unit = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(unit.has_value());
    EXPECT_EQ(unit->tabs.size(), 1uz);
    EXPECT(unit->tabs[0].history.has_value());
    EXPECT_EQ(unit->tabs[0].history->entries.size(), 2uz);
    EXPECT(!store->has_closed_units());
}

TEST_CASE(corrupt_closed_rows_are_dropped_at_startup)
{
    auto database = create_session_database();

    // Non-contiguous tab ordinals (0, 2) mark the first unit corrupt; the second is valid; the
    // third has a step index of the wrong storage class.
    TRY_OR_FAIL(database->execute_raw("INSERT INTO Sessions (id, kind, closed_time, active_tab_index) VALUES (500, 1, 5000, 0);"sv));
    TRY_OR_FAIL(database->execute_raw("INSERT INTO SessionTabs (id, session_id, tab_ordinal, active_url, current_used_step_index) VALUES (501, 500, 0, 'https://a.example/', 0);"sv));
    TRY_OR_FAIL(database->execute_raw("INSERT INTO SessionTabs (id, session_id, tab_ordinal, active_url, current_used_step_index) VALUES (502, 500, 2, 'https://b.example/', 0);"sv));
    TRY_OR_FAIL(database->execute_raw("INSERT INTO Sessions (id, kind, closed_time, active_tab_index) VALUES (600, 1, 6000, 99);"sv));
    TRY_OR_FAIL(database->execute_raw("INSERT INTO SessionTabs (id, session_id, tab_ordinal, active_url, current_used_step_index) VALUES (601, 600, 0, 'https://c.example/', 0);"sv));
    TRY_OR_FAIL(database->execute_raw("INSERT INTO Sessions (id, kind, closed_time, active_tab_index) VALUES (700, 7, 7000, 0);"sv));
    TRY_OR_FAIL(database->execute_raw("INSERT INTO Sessions (id, kind, closed_time, active_tab_index) VALUES (800, 1, 8000, 0);"sv));
    TRY_OR_FAIL(database->execute_raw("INSERT INTO SessionTabs (id, session_id, tab_ordinal, active_url, current_used_step_index) VALUES (801, 800, 0, 'https://d.example/', 'corrupt');"sv));

    auto store = TRY_OR_FAIL(SessionStore::create(*database));

    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM Sessions WHERE id = 500;"_string), 0);
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM Sessions WHERE id = 800;"_string), 0);

    auto unit = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(unit.has_value());
    EXPECT_EQ(unit->tabs.size(), 1uz);
    EXPECT_EQ(unit->tabs[0].active_url.serialize(), "https://c.example/"sv);
    // The out-of-range persisted index was clamped instead of dropping the unit.
    EXPECT_EQ(unit->active_tab_index, 0);

    EXPECT(!store->has_closed_units());
}

TEST_CASE(negative_active_tab_index_retires_only_its_own_unit)
{
    auto database = create_session_database();

    // The invalid middle unit must not abort loading the surrounding valid units.
    TRY_OR_FAIL(database->execute_raw("INSERT INTO Sessions (id, kind, closed_time, active_tab_index) VALUES (500, 1, 5000, 0);"sv));
    TRY_OR_FAIL(database->execute_raw("INSERT INTO SessionTabs (id, session_id, tab_ordinal, active_url, current_used_step_index) VALUES (501, 500, 0, 'https://older.example/', 0);"sv));
    TRY_OR_FAIL(database->execute_raw("INSERT INTO Sessions (id, kind, closed_time, active_tab_index) VALUES (600, 1, 6000, -1);"sv));
    TRY_OR_FAIL(database->execute_raw("INSERT INTO SessionTabs (id, session_id, tab_ordinal, active_url, current_used_step_index) VALUES (601, 600, 0, 'https://corrupt.example/', 0);"sv));
    TRY_OR_FAIL(database->execute_raw("INSERT INTO Sessions (id, kind, closed_time, active_tab_index) VALUES (700, 1, 7000, 0);"sv));
    TRY_OR_FAIL(database->execute_raw("INSERT INTO SessionTabs (id, session_id, tab_ordinal, active_url, current_used_step_index) VALUES (701, 700, 0, 'https://newer.example/', 0);"sv));

    auto store = TRY_OR_FAIL(SessionStore::create(*database));

    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM Sessions WHERE id = 600;"_string), 0);

    auto newer = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(newer.has_value());
    EXPECT_EQ(newer->tabs.size(), 1uz);
    EXPECT_EQ(newer->tabs[0].active_url.serialize(), "https://newer.example/"sv);

    auto older = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(older.has_value());
    EXPECT_EQ(older->tabs.size(), 1uz);
    EXPECT_EQ(older->tabs[0].active_url.serialize(), "https://older.example/"sv);

    EXPECT(!store->has_closed_units());
}

TEST_CASE(non_integer_closed_time_retires_only_its_own_unit)
{
    auto database = create_session_database();

    TRY_OR_FAIL(database->execute_raw("INSERT INTO Sessions (id, kind, closed_time, active_tab_index) VALUES (500, 1, 5000, 0);"sv));
    TRY_OR_FAIL(database->execute_raw("INSERT INTO SessionTabs (id, session_id, tab_ordinal, active_url, current_used_step_index) VALUES (501, 500, 0, 'https://older.example/', 0);"sv));
    TRY_OR_FAIL(database->execute_raw("INSERT INTO Sessions (id, kind, closed_time, active_tab_index) VALUES (600, 1, 'corrupt', 0);"sv));
    TRY_OR_FAIL(database->execute_raw("INSERT INTO SessionTabs (id, session_id, tab_ordinal, active_url, current_used_step_index) VALUES (601, 600, 0, 'https://corrupt.example/', 0);"sv));
    TRY_OR_FAIL(database->execute_raw("INSERT INTO Sessions (id, kind, closed_time, active_tab_index) VALUES (700, 1, 7000, 0);"sv));
    TRY_OR_FAIL(database->execute_raw("INSERT INTO SessionTabs (id, session_id, tab_ordinal, active_url, current_used_step_index) VALUES (701, 700, 0, 'https://newer.example/', 0);"sv));

    auto store = TRY_OR_FAIL(SessionStore::create(*database));

    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM Sessions WHERE id = 600;"_string), 0);
    auto newer = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(newer.has_value());
    EXPECT_EQ(newer->tabs[0].active_url.serialize(), "https://newer.example/"sv);
    auto older = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(older.has_value());
    EXPECT_EQ(older->tabs[0].active_url.serialize(), "https://older.example/"sv);
    EXPECT(!store->has_closed_units());
}

TEST_CASE(tampered_oversized_active_url_skips_only_its_tab)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));

    auto earlier = TRY_OR_FAIL(store->tab_opened({ .window_id = {}, .initial_url = parse_url("about:blank"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
    store->update_tab_state({ .tab_id = earlier, .history = make_snapshot({ "https://a.example/"sv }), .url = parse_url("https://a.example/"sv) });
    TRY_OR_FAIL(store->tab_closed({ .tab_id = earlier, .closed_at = UnixDateTime::from_seconds_since_epoch(100) }));

    auto window = TRY_OR_FAIL(store->window_opened());
    auto tampered = TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("about:blank"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
    auto sibling = TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("about:blank"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
    store->update_tab_state({ .tab_id = tampered, .history = make_snapshot({ "https://b.example/"sv }), .url = parse_url("https://b.example/"sv) });
    store->update_tab_state({ .tab_id = sibling, .history = make_snapshot({ "https://c.example/"sv }), .url = parse_url("https://c.example/"sv) });
    TRY_OR_FAIL(store->window_closing({ .window_id = window, .active_tab_index = 1, .closed_at = UnixDateTime::from_seconds_since_epoch(200) }));

    // Bypass the writer to insert an over-cap cell.
    TRY_OR_FAIL(database->execute_raw(ByteString::formatted("UPDATE SessionTabs SET active_url = '{}' WHERE id = {};", ByteString::repeated('a', (8uz * 1024 * 1024) + 1), tampered)));

    auto unit = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(unit.has_value());
    EXPECT(unit->was_window);
    EXPECT_EQ(unit->tabs.size(), 1uz);
    EXPECT_EQ(unit->active_tab_index, 0);
    EXPECT_EQ(unit->tabs[0].active_url.serialize(), "https://c.example/"sv);
    EXPECT(unit->tabs[0].history.has_value());
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM Sessions WHERE kind = 2;"_string), 0);

    auto next = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(next.has_value());
    EXPECT_EQ(next->tabs.size(), 1uz);
    EXPECT_EQ(next->tabs[0].active_url.serialize(), "https://a.example/"sv);
}

TEST_CASE(tampered_only_tab_retires_an_empty_closed_unit)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));

    auto tab = TRY_OR_FAIL(store->tab_opened({ .window_id = {}, .initial_url = parse_url("about:blank"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
    store->update_tab_state({ .tab_id = tab, .history = make_snapshot({ "https://a.example/"sv }), .url = parse_url("https://a.example/"sv) });
    TRY_OR_FAIL(store->tab_closed({ .tab_id = tab, .closed_at = UnixDateTime::now() }));
    TRY_OR_FAIL(database->execute_raw(ByteString::formatted("UPDATE SessionTabs SET active_url = 'http://[invalid' WHERE id = {};", tab)));

    EXPECT(!TRY_OR_FAIL(store->take_most_recently_closed()).has_value());
    EXPECT(!store->has_closed_units());
}

TEST_CASE(moving_a_tab_writes_both_windows_ordinals_at_once)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));

    auto first_window = TRY_OR_FAIL(store->window_opened());
    auto second_window = TRY_OR_FAIL(store->window_opened());
    auto first = TRY_OR_FAIL(store->tab_opened({ .window_id = first_window, .initial_url = parse_url("https://a.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
    auto second = TRY_OR_FAIL(store->tab_opened({ .window_id = first_window, .initial_url = parse_url("https://b.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
    auto third = TRY_OR_FAIL(store->tab_opened({ .window_id = second_window, .initial_url = parse_url("https://c.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));

    store->tab_moved({ .tab_id = first, .new_window_id = second_window, .ordinal = 0 });

    // No flush: the move itself must leave every ordinal contiguous in both windows.
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT session_id FROM SessionTabs WHERE id = {};", first))), second_window);
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT tab_ordinal FROM SessionTabs WHERE id = {};", first))), 0);
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT tab_ordinal FROM SessionTabs WHERE id = {};", third))), 1);
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT tab_ordinal FROM SessionTabs WHERE id = {};", second))), 0);
}

TEST_CASE(moving_the_active_tab_within_its_window_keeps_it_active)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));

    auto window = TRY_OR_FAIL(store->window_opened());
    auto first = TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("https://a.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
    auto second = TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("https://b.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
    (void)second;

    store->active_tab_changed(first);
    store->tab_moved({ .tab_id = first, .new_window_id = window, .ordinal = 1 });
    store->flush_dirty_state();

    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT active_tab_index FROM Sessions WHERE id = {};", window))), 1);
}

TEST_CASE(window_metadata_flushes_order_and_active_tab)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));

    auto window = TRY_OR_FAIL(store->window_opened());
    auto first = TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("https://a.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
    auto second = TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("https://b.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));

    store->tab_order_changed({ .window_id = window, .ordered_tabs = { second, first } });
    store->active_tab_changed(first);
    store->flush_dirty_state();

    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT tab_ordinal FROM SessionTabs WHERE id = {};", second))), 0);
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT tab_ordinal FROM SessionTabs WHERE id = {};", first))), 1);
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT active_tab_index FROM Sessions WHERE id = {};", window))), 1);
}

TEST_CASE(unchanged_window_metadata_does_not_flush)
{
    auto database = create_session_database();
    auto store = TRY_OR_FAIL(SessionStore::create(*database));

    auto window = TRY_OR_FAIL(store->window_opened());
    auto first = TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("https://a.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
    auto second = TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("https://b.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));
    store->active_tab_changed(first);
    store->flush_dirty_state();

    TRY_OR_FAIL(database->execute_raw("CREATE TABLE ProbeWindowWrites (x INTEGER);"sv));
    TRY_OR_FAIL(database->execute_raw("CREATE TRIGGER ProbeWindowWrites AFTER UPDATE ON Sessions BEGIN INSERT INTO ProbeWindowWrites VALUES (1); END;"sv));

    store->tab_order_changed({ .window_id = window, .ordered_tabs = { first, second } });
    store->active_tab_changed(first);
    store->flush_dirty_state();

    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM ProbeWindowWrites;"_string), 0);
}

TEST_CASE(take_on_empty_store_returns_nothing)
{
    auto store = SessionStore::create();
    EXPECT(!TRY_OR_FAIL(store->take_most_recently_closed()).has_value());
    EXPECT(!store->has_closed_units());
}

TEST_CASE(window_opened_errors_when_the_id_space_is_exhausted)
{
    auto database = create_session_database();

    TRY_OR_FAIL(database->execute_raw("INSERT INTO Sessions (id, kind, closed_time, active_tab_index) VALUES (9223372036854775807, 1, 5000, 0);"sv));
    TRY_OR_FAIL(database->execute_raw("INSERT INTO SessionTabs (id, session_id, tab_ordinal, active_url, current_used_step_index) VALUES (1, 9223372036854775807, 0, 'https://a.example/', 0);"sv));

    auto store = TRY_OR_FAIL(SessionStore::create(*database));
    EXPECT(store->window_opened().is_error());
}

TEST_CASE(exhausted_id_close_discards_the_tab_instead_of_resurrecting_it)
{
    auto database = create_session_database();

    // The seeded maximum leaves exactly one session id for the window; the close's unit allocation fails.
    TRY_OR_FAIL(database->execute_raw("INSERT INTO Sessions (id, kind, closed_time, active_tab_index) VALUES (9223372036854775806, 1, 5000, 0);"sv));
    TRY_OR_FAIL(database->execute_raw("INSERT INTO SessionTabs (id, session_id, tab_ordinal, active_url, current_used_step_index) VALUES (1, 9223372036854775806, 0, 'https://z.example/', 0);"sv));

    {
        auto store = TRY_OR_FAIL(SessionStore::create(*database));
        auto window = TRY_OR_FAIL(store->window_opened());
        auto tab = TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("https://a.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));

        TRY_OR_FAIL(store->tab_closed({ .tab_id = tab, .closed_at = UnixDateTime::now() }));
        EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT COUNT(*) FROM SessionTabs WHERE id = {};", tab))), 0);
    }

    auto store = TRY_OR_FAIL(SessionStore::create(*database));
    auto unit = TRY_OR_FAIL(store->take_most_recently_closed());
    EXPECT(unit.has_value());
    EXPECT_EQ(unit->tabs.size(), 1uz);
    EXPECT_EQ(unit->tabs[0].active_url.serialize(), "https://z.example/"sv);
    EXPECT(!store->has_closed_units());
}

TEST_CASE(exhausted_id_close_queues_the_discard_when_the_write_fails)
{
    auto database = create_session_database();

    TRY_OR_FAIL(database->execute_raw("INSERT INTO Sessions (id, kind, closed_time, active_tab_index) VALUES (9223372036854775806, 1, 5000, 0);"sv));
    TRY_OR_FAIL(database->execute_raw("INSERT INTO SessionTabs (id, session_id, tab_ordinal, active_url, current_used_step_index) VALUES (1, 9223372036854775806, 0, 'https://z.example/', 0);"sv));

    auto store = TRY_OR_FAIL(SessionStore::create(*database));
    auto window = TRY_OR_FAIL(store->window_opened());
    auto tab = TRY_OR_FAIL(store->tab_opened({ .window_id = window, .initial_url = parse_url("https://a.example/"sv), .insertion_index = {}, .is_active = SessionStore::IsActive::No }));

    TRY_OR_FAIL(database->execute_raw("CREATE TRIGGER InjectedFailure BEFORE DELETE ON SessionTabs BEGIN SELECT RAISE(ABORT, 'injected'); END;"sv));
    EXPECT(store->tab_closed({ .tab_id = tab, .closed_at = UnixDateTime::now() }).is_error());
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT COUNT(*) FROM SessionTabs WHERE id = {};", tab))), 1);

    TRY_OR_FAIL(database->execute_raw("DROP TRIGGER InjectedFailure;"sv));
    store->flush_dirty_state();
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT COUNT(*) FROM SessionTabs WHERE id = {};", tab))), 0);
}

TEST_CASE(untracked_identity_reservations_never_create_session_rows_or_collide)
{
    auto database = create_session_database();
    auto store = MUST(SessionStore::create(*database));
    auto tracked_window = MUST(store->window_opened());
    auto tracked_tab = open_tab(*store, tracked_window, "https://tracked.example/"sv);
    auto untracked_window = MUST(store->reserve_untracked_window_id());
    auto untracked_tab = MUST(store->reserve_untracked_tab_id());
    EXPECT(untracked_window > tracked_window);
    EXPECT(untracked_tab > tracked_tab);
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM Sessions;"_string), 1);
    EXPECT_EQ(select_i64(*database, "SELECT COUNT(*) FROM SessionTabs;"_string), 1);
    EXPECT(!store->load_tab_history(untracked_tab).has_value());

    // A failed persistent creation also consumes its attempted ID. A fallback
    // reservation and later successful creation share the same allocator.
    MUST(database->execute_raw("CREATE TRIGGER fail_new_session_tab BEFORE INSERT ON SessionTabs BEGIN SELECT RAISE(ABORT, 'simulated save failure'); END;"sv));
    EXPECT(store->tab_opened({ .window_id = tracked_window, .initial_url = parse_url("https://failed.example/"sv), .insertion_index = {} }).is_error());
    auto fallback_tab = MUST(store->reserve_untracked_tab_id());
    EXPECT(fallback_tab > untracked_tab + 1);
    MUST(database->execute_raw("DROP TRIGGER fail_new_session_tab;"sv));
    auto later_tab = open_tab(*store, tracked_window, "https://later.example/"sv);
    auto later_window = MUST(store->window_opened());
    EXPECT(later_tab > fallback_tab);
    EXPECT(later_window > untracked_window);
    EXPECT_EQ(select_i64(*database, MUST(String::formatted("SELECT COUNT(*) FROM SessionTabs WHERE id IN ({}, {});", untracked_tab, fallback_tab))), 0);
}
