/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Array.h>
#include <AK/Atomic.h>
#include <AK/Checked.h>
#include <AK/NumericLimits.h>
#include <AK/QuickSort.h>
#include <AK/ScopeGuard.h>
#include <AK/Time.h>
#include <LibCore/Timer.h>
#include <LibDatabase/ResultRow.h>
#include <LibURL/InternalURLs.h>
#include <LibURL/Parser.h>
#include <LibWebCommon/HTML/SessionHistoryEntryDescriptor.h>
#include <LibWebView/HistoryDebug.h>
#include <LibWebView/HibernationProcessHandle.h>
#include <LibWebView/SessionStore.h>
#include <LibWebView/TabModelSnapshot.h>

#include <stdlib.h>

namespace WebView {

static constexpr u32 SESSIONS_SCHEMA_BASELINE_VERSION = 1u;
static constexpr u32 SESSIONS_SCHEMA_USER_AGENT_INITIATED_VERSION = 2u;
static constexpr u32 SESSIONS_SCHEMA_DIRECTIVE_STATE_VERSION = 3u;
static constexpr u32 SESSIONS_SCHEMA_DOCUMENT_POLICY_VERSION = 4u;
static constexpr u32 SESSIONS_SCHEMA_PINNED_TABS_VERSION = 5u;
static constexpr u32 SESSIONS_SCHEMA_SESSION_LIFECYCLE_VERSION = 6u;
static constexpr u32 SESSIONS_SCHEMA_LAUNCH_RESTORE_VERSION = 7u;
static constexpr u32 SESSIONS_SCHEMA_WINDOW_GEOMETRY_VERSION = 8u;
static constexpr u32 SESSIONS_SCHEMA_UPGRADE_INSECURE_REQUESTS_VERSION = 9u;
static constexpr u32 SESSIONS_SCHEMA_TAB_MODEL_SNAPSHOT_VERSION = 10u;
static constexpr u32 SESSIONS_SCHEMA_PENDING_TAB_RELEASE_VERSION = 11u;
static constexpr u32 SESSIONS_SCHEMA_PENDING_TAB_RELEASE_GUARDS_VERSION = 12u;
static constexpr u32 SESSIONS_SCHEMA_PENDING_TAB_INSERT_GUARD_VERSION = 13u;
static constexpr u32 SESSIONS_SCHEMA_HIBERNATION_CANDIDATE_VERSION = 14u;
static constexpr u32 SESSIONS_SCHEMA_VERIFIED_HIBERNATION_CANDIDATE_VERSION = 15u;

// Keep the strict v15 validator and migration on one canonical table definition.
static constexpr StringView VERIFIED_HIBERNATION_CANDIDATE_TABLE_SQL = R"SQL(CREATE TABLE TabHibernationCandidates ( tab_id INTEGER PRIMARY KEY REFERENCES SessionTabs(id) ON DELETE CASCADE, window_id INTEGER NOT NULL REFERENCES Sessions(id) ON DELETE CASCADE, source_generation INTEGER NOT NULL CHECK (typeof(source_generation) = 'integer' AND source_generation > 0 AND source_generation < 9223372036854775806), target_generation INTEGER NOT NULL CHECK (typeof(target_generation) = 'integer' AND target_generation = source_generation + 1 AND target_generation < 9223372036854775807), operation_nonce INTEGER NOT NULL CHECK (typeof(operation_nonce) = 'integer' AND operation_nonce > 0), source_boot_id TEXT NOT NULL CHECK (typeof(source_boot_id) = 'text' AND length(source_boot_id) = 36 AND source_boot_id NOT GLOB '*[^0-9a-f-]*' AND length(replace(source_boot_id, '-', '')) = 32 AND substr(source_boot_id, 9, 1) = '-' AND substr(source_boot_id, 14, 1) = '-' AND substr(source_boot_id, 19, 1) = '-' AND substr(source_boot_id, 24, 1) = '-'), source_pid INTEGER NOT NULL CHECK (typeof(source_pid) = 'integer' AND source_pid > 0 AND source_pid <= 2147483647), source_start_time_ticks INTEGER NOT NULL CHECK (typeof(source_start_time_ticks) = 'integer' AND source_start_time_ticks > 0), source_child_id INTEGER NOT NULL CHECK (typeof(source_child_id) = 'integer' AND source_child_id > 0), source_page_id INTEGER NOT NULL CHECK (typeof(source_page_id) = 'integer' AND source_page_id > 0), source_pidfs_inode BLOB NOT NULL CHECK (typeof(source_pidfs_inode) = 'text' AND length(source_pidfs_inode) = 16 AND source_pidfs_inode NOT GLOB '*[^0-9a-f]*' AND source_pidfs_inode != '0000000000000000'), phase INTEGER NOT NULL CHECK (typeof(phase) = 'integer' AND phase BETWEEN 0 AND 3), storage_revision INTEGER NOT NULL CHECK (typeof(storage_revision) = 'integer' AND storage_revision > 0), storage_payload BLOB NOT NULL CHECK (typeof(storage_payload) = 'blob' AND length(storage_payload) > 0 AND length(storage_payload) <= 16777216), storage_digest TEXT NOT NULL CHECK (typeof(storage_digest) = 'text' AND length(storage_digest) = 64 AND storage_digest NOT GLOB '*[^0-9a-f]*'), history_current_used_step_index INTEGER, pending_window_snapshot TEXT, wake_nonce INTEGER, wake_target_generation INTEGER, wake_boot_id TEXT, wake_pid INTEGER, wake_start_time_ticks INTEGER, wake_child_id INTEGER, wake_page_id INTEGER, wake_pidfs_inode BLOB, CHECK ((phase IN (0, 2) AND typeof(pending_window_snapshot) = 'text' AND length(CAST(pending_window_snapshot AS BLOB)) <= 16777216) OR (phase IN (1, 3) AND pending_window_snapshot IS NULL)), CHECK ((phase = 3 AND history_current_used_step_index IS NULL) OR (phase IN (0, 1, 2) AND typeof(history_current_used_step_index) = 'integer' AND history_current_used_step_index >= 0)), CHECK ((phase IN (0, 1) AND wake_nonce IS NULL AND wake_target_generation IS NULL AND wake_boot_id IS NULL AND wake_pid IS NULL AND wake_start_time_ticks IS NULL AND wake_child_id IS NULL AND wake_page_id IS NULL AND wake_pidfs_inode IS NULL) OR (phase IN (2, 3) AND typeof(wake_nonce) = 'integer' AND wake_nonce > 0 AND typeof(wake_target_generation) = 'integer' AND wake_target_generation = target_generation + 1 AND ((wake_pid IS NULL AND wake_boot_id IS NULL AND wake_start_time_ticks IS NULL AND wake_child_id IS NULL AND wake_page_id IS NULL AND wake_pidfs_inode IS NULL AND phase = 2) OR (wake_pid IS NOT NULL AND typeof(wake_pid) = 'integer' AND wake_pid > 0 AND wake_pid <= 2147483647 AND typeof(wake_boot_id) = 'text' AND length(wake_boot_id) = 36 AND wake_boot_id NOT GLOB '*[^0-9a-f-]*' AND length(replace(wake_boot_id, '-', '')) = 32 AND substr(wake_boot_id, 9, 1) = '-' AND substr(wake_boot_id, 14, 1) = '-' AND substr(wake_boot_id, 19, 1) = '-' AND substr(wake_boot_id, 24, 1) = '-') AND wake_start_time_ticks IS NOT NULL AND typeof(wake_start_time_ticks) = 'integer' AND wake_start_time_ticks > 0 AND wake_child_id IS NOT NULL AND typeof(wake_child_id) = 'integer' AND wake_child_id > 0 AND wake_page_id IS NOT NULL AND typeof(wake_page_id) = 'integer' AND wake_page_id > 0 AND wake_pidfs_inode IS NOT NULL AND typeof(wake_pidfs_inode) = 'text' AND length(wake_pidfs_inode) = 16 AND wake_pidfs_inode NOT GLOB '*[^0-9a-f]*' AND wake_pidfs_inode != '0000000000000000')))) )SQL"sv;

static ErrorOr<void> create_verified_hibernation_candidate_schema(Database::Database& database)
{
    TRY(database.execute_raw(VERIFIED_HIBERNATION_CANDIDATE_TABLE_SQL));
    TRY(database.execute_raw("CREATE INDEX TabHibernationCandidatesByWindow ON TabHibernationCandidates(window_id, tab_id);"sv));
    TRY(database.execute_raw("CREATE UNIQUE INDEX OneActiveHibernationCandidatePerWindow ON TabHibernationCandidates(window_id) WHERE phase IN (0, 2);"sv));
    return {};
}

// After this many unclean exits in a row, launch restore stops, so a session that crashes the browser doesn't restore
// into the same crash every time.
static constexpr u32 UNCLEAN_EXITS_THAT_STOP_LAUNCH_RESTORE = 2;
static constexpr u32 MAX_CLOSED_TABS = 25;
static constexpr u32 MAX_CLOSED_WINDOWS = 5;
static constexpr size_t MAX_ACTIVE_URL_BYTES = 8uz * 1024 * 1024;
static constexpr int FLUSH_TIMER_INTERVAL_MILLISECONDS = 30'000;

static bool bookmark_scale_profile_enabled()
{
    auto* environment = getenv("LADYBIRD_BOOKMARK_SCALE_PROFILE");
    return environment && environment[0] == '1' && environment[1] == '\0';
}

static bool should_emit_bookmark_scale_profile(size_t tab_count)
{
    constexpr size_t minimum_tab_count = 256;
    constexpr u32 maximum_profile_lines = 16;
    static Atomic<u32> emitted_lines { 0 };
    if (tab_count < minimum_tab_count)
        return false;
    return emitted_lines.fetch_add(1) < maximum_profile_lines;
}

static i64 elapsed_microseconds(MonotonicTime start, bool enabled)
{
    return enabled ? (MonotonicTime::now() - start).to_microseconds() : 0;
}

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

struct PendingReleaseSchemaObject {
    String type;
    String sql;
};

static ErrorOr<Optional<PendingReleaseSchemaObject>> read_pending_release_schema_object(Database::Database& database, StringView name)
{
    auto statement = TRY(database.prepare_statement("SELECT type, sql FROM sqlite_master WHERE name = :name;"sv));
    auto owned_name = TRY(String::from_utf8(name));
    Optional<PendingReleaseSchemaObject> object;
    TRY(database.try_execute_bound_statement(statement, [&](auto& bind) -> ErrorOr<void> { return bind("name"sv, owned_name); }, [&](Database::ResultRow& row) -> ErrorOr<void> {
            if (object.has_value())
                return Error::from_string_literal("Sessions pending-release schema has duplicate object names");
            object = PendingReleaseSchemaObject {
                .type = TRY(row.read_text("type"sv, 32)),
                .sql = TRY(row.read_text("sql"sv, 16 * 1024)),
            };
            return {}; }));
    return object;
}

static bool is_ascii_sql_whitespace(char ch)
{
    return ch == ' ' || ch == '\t' || ch == '\n' || ch == '\r' || ch == '\f' || ch == '\v';
}

static char ascii_lowercase(char ch)
{
    if (ch >= 'A' && ch <= 'Z')
        return static_cast<char>(ch + ('a' - 'A'));
    return ch;
}

// SQLite stores the executed definition without IF NOT EXISTS and the final
// semicolon. Ignore only ASCII case and whitespace so altered constraints or
// trigger bodies remain fail-closed.
static bool sql_definition_matches(StringView actual, StringView expected)
{
    size_t actual_index = 0;
    size_t expected_index = 0;
    for (;;) {
        while (actual_index < actual.length() && is_ascii_sql_whitespace(actual[actual_index]))
            ++actual_index;
        while (expected_index < expected.length() && is_ascii_sql_whitespace(expected[expected_index]))
            ++expected_index;
        if (actual_index == actual.length() || expected_index == expected.length())
            return actual_index == actual.length() && expected_index == expected.length();
        if (ascii_lowercase(actual[actual_index]) != ascii_lowercase(expected[expected_index]))
            return false;
        ++actual_index;
        ++expected_index;
    }
}

struct PendingReleaseTriggerDefinition {
    StringView name;
    StringView sql;
    u32 required_version;
};

static ErrorOr<void> validate_pending_release_schema(Database::Database& database, bool allow_verified_current_candidates)
{
    auto version = TRY(database.schema_version("Sessions"sv));
    if (version.value_or(0) >= SESSIONS_SCHEMA_HIBERNATION_CANDIDATE_VERSION) {
        if (version.value() > SESSIONS_SCHEMA_VERIFIED_HIBERNATION_CANDIDATE_VERSION)
            return Error::from_string_literal("Sessions database has a newer hibernation schema than this version understands");
        if (TRY(read_pending_release_schema_object(database, "PendingTabReleases"sv)).has_value())
            return Error::from_string_literal("Sessions schema contains an obsolete pending-release journal object");
        auto candidates = TRY(read_pending_release_schema_object(database, "TabHibernationCandidates"sv));
        if (!candidates.has_value() || candidates->type != "table"sv)
            return Error::from_string_literal("Sessions schema requires the hibernation candidate table");
        static constexpr StringView expected_v14_candidate_sql = "CREATE TABLE TabHibernationCandidates ( tab_id INTEGER PRIMARY KEY REFERENCES SessionTabs(id) ON DELETE CASCADE, window_id INTEGER NOT NULL REFERENCES Sessions(id) ON DELETE CASCADE, source_generation INTEGER NOT NULL CHECK (typeof(source_generation) = 'integer' AND source_generation > 0 AND source_generation < 9223372036854775806), target_generation INTEGER NOT NULL CHECK (typeof(target_generation) = 'integer' AND target_generation = source_generation + 1 AND target_generation < 9223372036854775807), operation_nonce INTEGER NOT NULL CHECK (typeof(operation_nonce) = 'integer' AND operation_nonce > 0), source_boot_id TEXT NOT NULL CHECK (typeof(source_boot_id) = 'text' AND length(source_boot_id) > 0 AND length(source_boot_id) <= 128), source_pid INTEGER NOT NULL CHECK (typeof(source_pid) = 'integer' AND source_pid > 0), source_start_time_ticks INTEGER NOT NULL CHECK (typeof(source_start_time_ticks) = 'integer' AND source_start_time_ticks > 0), source_child_id INTEGER NOT NULL CHECK (typeof(source_child_id) = 'integer' AND source_child_id > 0), source_page_id INTEGER NOT NULL CHECK (typeof(source_page_id) = 'integer' AND source_page_id > 0), phase INTEGER NOT NULL CHECK (typeof(phase) = 'integer' AND phase BETWEEN 0 AND 3), storage_payload BLOB NOT NULL CHECK (typeof(storage_payload) = 'blob' AND length(storage_payload) > 0 AND length(storage_payload) <= 16777216), storage_digest TEXT NOT NULL CHECK (typeof(storage_digest) = 'text' AND length(storage_digest) = 64), history_current_used_step_index INTEGER, pending_window_snapshot TEXT, wake_nonce INTEGER, wake_target_generation INTEGER, wake_boot_id TEXT, wake_pid INTEGER, wake_start_time_ticks INTEGER, wake_child_id INTEGER, wake_page_id INTEGER, CHECK ((phase IN (0, 2) AND typeof(pending_window_snapshot) = 'text' AND length(CAST(pending_window_snapshot AS BLOB)) <= 16777216) OR (phase IN (1, 3) AND pending_window_snapshot IS NULL)), CHECK ((phase = 3 AND history_current_used_step_index IS NULL) OR (phase IN (0, 1, 2) AND typeof(history_current_used_step_index) = 'integer' AND history_current_used_step_index >= 0)), CHECK ((phase IN (0, 1) AND wake_nonce IS NULL AND wake_target_generation IS NULL AND wake_boot_id IS NULL AND wake_pid IS NULL AND wake_start_time_ticks IS NULL AND wake_child_id IS NULL AND wake_page_id IS NULL) OR (phase IN (2, 3) AND typeof(wake_nonce) = 'integer' AND wake_nonce > 0 AND typeof(wake_target_generation) = 'integer' AND wake_target_generation = target_generation + 1 AND ((wake_pid IS NULL AND wake_boot_id IS NULL AND wake_start_time_ticks IS NULL AND wake_child_id IS NULL AND wake_page_id IS NULL AND phase = 2) OR (wake_pid IS NOT NULL AND typeof(wake_pid) = 'integer' AND wake_pid > 0 AND typeof(wake_boot_id) = 'text' AND length(wake_boot_id) > 0 AND length(wake_boot_id) <= 128 AND wake_start_time_ticks IS NOT NULL AND typeof(wake_start_time_ticks) = 'integer' AND wake_start_time_ticks > 0 AND wake_child_id IS NOT NULL AND typeof(wake_child_id) = 'integer' AND wake_child_id > 0 AND wake_page_id IS NOT NULL AND typeof(wake_page_id) = 'integer' AND wake_page_id > 0)))) )"sv;
        auto expected_candidate_sql = version.value() == SESSIONS_SCHEMA_HIBERNATION_CANDIDATE_VERSION ? expected_v14_candidate_sql : VERIFIED_HIBERNATION_CANDIDATE_TABLE_SQL;
        if (!sql_definition_matches(candidates->sql, expected_candidate_sql))
            return Error::from_string_literal("Sessions hibernation candidate table has unknown constraints or layout");
        static constexpr StringView required_v14_candidate_columns[] {
            "tab_id"sv,
            "window_id"sv,
            "source_generation"sv,
            "target_generation"sv,
            "operation_nonce"sv,
            "source_boot_id"sv,
            "source_pid"sv,
            "source_start_time_ticks"sv,
            "source_child_id"sv,
            "source_page_id"sv,
            "phase"sv,
            "storage_payload"sv,
            "storage_digest"sv,
            "history_current_used_step_index"sv,
            "pending_window_snapshot"sv,
            "wake_nonce"sv,
            "wake_target_generation"sv,
            "wake_boot_id"sv,
            "wake_pid"sv,
            "wake_start_time_ticks"sv,
            "wake_child_id"sv,
            "wake_page_id"sv,
        };
        static constexpr StringView required_v15_candidate_columns[] {
            "tab_id"sv, "window_id"sv, "source_generation"sv, "target_generation"sv, "operation_nonce"sv,
            "source_boot_id"sv, "source_pid"sv, "source_start_time_ticks"sv, "source_child_id"sv, "source_page_id"sv,
            "source_pidfs_inode"sv, "phase"sv, "storage_revision"sv, "storage_payload"sv, "storage_digest"sv,
            "history_current_used_step_index"sv, "pending_window_snapshot"sv, "wake_nonce"sv, "wake_target_generation"sv,
            "wake_boot_id"sv, "wake_pid"sv, "wake_start_time_ticks"sv, "wake_child_id"sv, "wake_page_id"sv, "wake_pidfs_inode"sv,
        };
        auto required_candidate_columns = version.value() == SESSIONS_SCHEMA_HIBERNATION_CANDIDATE_VERSION
            ? ReadonlySpan<StringView> { required_v14_candidate_columns }
            : ReadonlySpan<StringView> { required_v15_candidate_columns };
        for (auto column : required_candidate_columns) {
            auto statement = TRY(database.prepare_statement("SELECT 1 FROM pragma_table_info('TabHibernationCandidates') WHERE name = :name;"sv));
            bool found = false;
            TRY(database.try_execute_bound_statement(statement, [&](auto& bind) -> ErrorOr<void> { return bind("name"sv, TRY(String::from_utf8(column))); }, [&](auto&) -> ErrorOr<void> { found = true; return {}; }));
            if (!found)
                return Error::from_string_literal("Sessions hibernation candidate table has an unknown layout");
        }
        struct TableCheck {
            StringView name;
            StringView sql;
        };
        static constexpr Array<TableCheck, 9> candidate_history_tables { {
            { "HibernationCandidateUsedSteps"sv, "CREATE TABLE HibernationCandidateUsedSteps (tab_id INTEGER NOT NULL REFERENCES TabHibernationCandidates(tab_id) ON DELETE CASCADE, step_ordinal INTEGER NOT NULL, step INTEGER NOT NULL)"sv },
            { "HibernationCandidateHistories"sv, "CREATE TABLE HibernationCandidateHistories (id INTEGER PRIMARY KEY, tab_id INTEGER NOT NULL REFERENCES TabHibernationCandidates(tab_id) ON DELETE CASCADE)"sv },
            { "HibernationCandidateNestedHistories"sv, "CREATE TABLE HibernationCandidateNestedHistories (parent_history_id INTEGER NOT NULL, parent_entry_ordinal INTEGER NOT NULL, nested_ordinal INTEGER NOT NULL, nested_history_namespace_id INTEGER NOT NULL, nested_history_local_id INTEGER NOT NULL, child_history_id INTEGER NOT NULL UNIQUE REFERENCES HibernationCandidateHistories(id) ON DELETE CASCADE, FOREIGN KEY (parent_history_id, parent_entry_ordinal) REFERENCES HibernationCandidateEntries(history_id, entry_ordinal) ON DELETE CASCADE)"sv },
            { "HibernationCandidateEntries"sv, "CREATE TABLE HibernationCandidateEntries (id INTEGER PRIMARY KEY, history_id INTEGER NOT NULL REFERENCES HibernationCandidateHistories(id) ON DELETE CASCADE, entry_ordinal INTEGER NOT NULL, step INTEGER NOT NULL, url TEXT NOT NULL, document_state_namespace_id INTEGER NOT NULL, document_state_local_id INTEGER NOT NULL, classic_state BLOB NOT NULL, navigation_state BLOB NOT NULL, navigation_api_key TEXT NOT NULL, navigation_api_id TEXT NOT NULL, scroll_restoration_mode INTEGER NOT NULL, directive_state_namespace_id INTEGER NOT NULL DEFAULT 0, directive_state_local_id INTEGER NOT NULL DEFAULT 0, directive_state_value TEXT, scroll_x_raw INTEGER, scroll_y_raw INTEGER, origin_kind INTEGER NOT NULL, origin_nonce BLOB, origin_scheme TEXT, origin_host TEXT, origin_port INTEGER, origin_domain TEXT, initiator_origin_kind INTEGER NOT NULL, initiator_origin_nonce BLOB, initiator_origin_scheme TEXT, initiator_origin_host TEXT, initiator_origin_port INTEGER, initiator_origin_domain TEXT, referrer_kind INTEGER NOT NULL, referrer_url TEXT, referrer_policy INTEGER NOT NULL, resource_kind INTEGER NOT NULL, resource_string TEXT, about_base_url TEXT, navigable_target_name TEXT NOT NULL, ever_populated INTEGER NOT NULL, reload_pending INTEGER NOT NULL, user_agent_initiated INTEGER NOT NULL DEFAULT 0)"sv },
            { "HibernationCandidatePolicyContainers"sv, "CREATE TABLE HibernationCandidatePolicyContainers (id INTEGER PRIMARY KEY, history_id INTEGER NOT NULL, entry_ordinal INTEGER NOT NULL, referrer_policy INTEGER NOT NULL, embedder_policy_value INTEGER NOT NULL, embedder_policy_report_only_value INTEGER NOT NULL, embedder_policy_reporting_endpoint TEXT NOT NULL, embedder_policy_report_only_reporting_endpoint TEXT NOT NULL, force_load_at_top INTEGER NOT NULL DEFAULT 0, insecure_requests_policy INTEGER NOT NULL DEFAULT 0, FOREIGN KEY (history_id, entry_ordinal) REFERENCES HibernationCandidateEntries(history_id, entry_ordinal) ON DELETE CASCADE)"sv },
            { "HibernationCandidateCspPolicies"sv, "CREATE TABLE HibernationCandidateCspPolicies (id INTEGER PRIMARY KEY, container_id INTEGER NOT NULL REFERENCES HibernationCandidatePolicyContainers(id) ON DELETE CASCADE, policy_ordinal INTEGER NOT NULL, disposition INTEGER NOT NULL, source INTEGER NOT NULL, self_origin_kind INTEGER NOT NULL, self_origin_nonce BLOB, self_origin_scheme TEXT, self_origin_host TEXT, self_origin_port INTEGER, self_origin_domain TEXT, pre_parsed_policy_string TEXT NOT NULL)"sv },
            { "HibernationCandidateCspDirectives"sv, "CREATE TABLE HibernationCandidateCspDirectives (id INTEGER PRIMARY KEY, policy_id INTEGER NOT NULL REFERENCES HibernationCandidateCspPolicies(id) ON DELETE CASCADE, directive_ordinal INTEGER NOT NULL, name TEXT NOT NULL)"sv },
            { "HibernationCandidateCspDirectiveValues"sv, "CREATE TABLE HibernationCandidateCspDirectiveValues (directive_id INTEGER NOT NULL REFERENCES HibernationCandidateCspDirectives(id) ON DELETE CASCADE, value_ordinal INTEGER NOT NULL, value TEXT NOT NULL)"sv },
            { "HibernationCandidateUpgradeInsecureNavigations"sv, "CREATE TABLE HibernationCandidateUpgradeInsecureNavigations (container_id INTEGER NOT NULL REFERENCES HibernationCandidatePolicyContainers(id) ON DELETE CASCADE, tuple_ordinal INTEGER NOT NULL, host TEXT NOT NULL, port INTEGER)"sv },
        } };
        for (auto const& table_check : candidate_history_tables) {
            auto table = TRY(read_pending_release_schema_object(database, table_check.name));
            if (!table.has_value() || table->type != "table"sv || !sql_definition_matches(table->sql, table_check.sql))
                return Error::from_string_literal("Sessions hibernation history table family has an unknown definition");
        }
        struct IndexCheck {
            StringView name;
            StringView sql;
        };
        static constexpr Array<IndexCheck, 11> candidate_indexes { {
            { "TabHibernationCandidatesByWindow"sv, "CREATE INDEX TabHibernationCandidatesByWindow ON TabHibernationCandidates(window_id, tab_id)"sv },
            { "OneActiveHibernationCandidatePerWindow"sv, "CREATE UNIQUE INDEX OneActiveHibernationCandidatePerWindow ON TabHibernationCandidates(window_id) WHERE phase IN (0, 2)"sv },
            { "HibernationCandidateUsedStepsByTabIndex"sv, "CREATE UNIQUE INDEX HibernationCandidateUsedStepsByTabIndex ON HibernationCandidateUsedSteps(tab_id, step_ordinal)"sv },
            { "HibernationCandidateHistoriesByTabIndex"sv, "CREATE INDEX HibernationCandidateHistoriesByTabIndex ON HibernationCandidateHistories(tab_id)"sv },
            { "HibernationCandidateNestedHistoriesByParentIndex"sv, "CREATE UNIQUE INDEX HibernationCandidateNestedHistoriesByParentIndex ON HibernationCandidateNestedHistories(parent_history_id, parent_entry_ordinal, nested_ordinal)"sv },
            { "HibernationCandidateEntriesByHistoryIndex"sv, "CREATE UNIQUE INDEX HibernationCandidateEntriesByHistoryIndex ON HibernationCandidateEntries(history_id, entry_ordinal)"sv },
            { "HibernationCandidatePolicyContainersByHistoryIndex"sv, "CREATE UNIQUE INDEX HibernationCandidatePolicyContainersByHistoryIndex ON HibernationCandidatePolicyContainers(history_id, entry_ordinal)"sv },
            { "HibernationCandidateCspPoliciesByContainerIndex"sv, "CREATE UNIQUE INDEX HibernationCandidateCspPoliciesByContainerIndex ON HibernationCandidateCspPolicies(container_id, policy_ordinal)"sv },
            { "HibernationCandidateCspDirectivesByPolicyIndex"sv, "CREATE UNIQUE INDEX HibernationCandidateCspDirectivesByPolicyIndex ON HibernationCandidateCspDirectives(policy_id, directive_ordinal)"sv },
            { "HibernationCandidateCspDirectiveValuesByDirectiveIndex"sv, "CREATE UNIQUE INDEX HibernationCandidateCspDirectiveValuesByDirectiveIndex ON HibernationCandidateCspDirectiveValues(directive_id, value_ordinal)"sv },
            { "HibernationCandidateUpgradeInsecureNavigationsByContainerIndex"sv, "CREATE UNIQUE INDEX HibernationCandidateUpgradeInsecureNavigationsByContainerIndex ON HibernationCandidateUpgradeInsecureNavigations(container_id, tuple_ordinal)"sv },
        } };
        for (auto const& index_check : candidate_indexes) {
            auto index = TRY(read_pending_release_schema_object(database, index_check.name));
            if (!index.has_value() || index->type != "index"sv || !sql_definition_matches(index->sql, index_check.sql))
                return Error::from_string_literal("Sessions hibernation history index family is incomplete");
        }
        struct TriggerCheck {
            StringView name;
            StringView sql;
        };
        static constexpr Array<TriggerCheck, 9> candidate_triggers { {
            { "GuardHibernationCandidateTabDelete"sv, "CREATE TRIGGER GuardHibernationCandidateTabDelete BEFORE DELETE ON SessionTabs WHEN EXISTS (SELECT 1 FROM TabHibernationCandidates WHERE tab_id = OLD.id AND phase IN (0, 2)) BEGIN SELECT RAISE(ABORT, 'tab has an active hibernation operation'); END"sv },
            { "GuardHibernationCandidateTabUpdate"sv, "CREATE TRIGGER GuardHibernationCandidateTabUpdate BEFORE UPDATE OF id, session_id, tab_ordinal, active_url, current_used_step_index, pinned ON SessionTabs WHEN EXISTS (SELECT 1 FROM TabHibernationCandidates WHERE tab_id = OLD.id AND phase IN (0, 2)) AND (NEW.id != OLD.id OR NEW.session_id != OLD.session_id OR NEW.tab_ordinal != OLD.tab_ordinal OR NEW.active_url != OLD.active_url OR NEW.current_used_step_index != OLD.current_used_step_index OR NEW.pinned != OLD.pinned) BEGIN SELECT RAISE(ABORT, 'tab has an active hibernation operation'); END"sv },
            { "GuardHibernationCandidateWindowTabDelete"sv, "CREATE TRIGGER GuardHibernationCandidateWindowTabDelete BEFORE DELETE ON SessionTabs WHEN EXISTS (SELECT 1 FROM TabHibernationCandidates WHERE window_id = OLD.session_id AND phase IN (0, 2)) BEGIN SELECT RAISE(ABORT, 'window has an active hibernation operation'); END"sv },
            { "GuardHibernationCandidateWindowTabUpdate"sv, "CREATE TRIGGER GuardHibernationCandidateWindowTabUpdate BEFORE UPDATE OF session_id, tab_ordinal, active_url, current_used_step_index, pinned ON SessionTabs WHEN (EXISTS (SELECT 1 FROM TabHibernationCandidates WHERE window_id = OLD.session_id AND phase IN (0, 2)) OR EXISTS (SELECT 1 FROM TabHibernationCandidates WHERE window_id = NEW.session_id AND phase IN (0, 2))) AND (NEW.session_id != OLD.session_id OR NEW.tab_ordinal != OLD.tab_ordinal OR NEW.active_url != OLD.active_url OR NEW.current_used_step_index != OLD.current_used_step_index OR NEW.pinned != OLD.pinned) BEGIN SELECT RAISE(ABORT, 'window has an active hibernation operation'); END"sv },
            { "GuardHibernationCandidateWindowInsert"sv, "CREATE TRIGGER GuardHibernationCandidateWindowInsert BEFORE INSERT ON SessionTabs WHEN EXISTS (SELECT 1 FROM TabHibernationCandidates WHERE window_id = NEW.session_id AND phase IN (0, 2)) BEGIN SELECT RAISE(ABORT, 'window has an active hibernation operation'); END"sv },
            { "GuardHibernationCandidateWindowDelete"sv, "CREATE TRIGGER GuardHibernationCandidateWindowDelete BEFORE DELETE ON Sessions WHEN EXISTS (SELECT 1 FROM TabHibernationCandidates WHERE window_id = OLD.id AND phase IN (0, 2)) BEGIN SELECT RAISE(ABORT, 'window owns a hibernation candidate'); END"sv },
            { "GuardHibernationCandidateWindowKind"sv, "CREATE TRIGGER GuardHibernationCandidateWindowKind BEFORE UPDATE OF kind ON Sessions WHEN EXISTS (SELECT 1 FROM TabHibernationCandidates WHERE window_id = OLD.id AND phase IN (0, 2)) AND NEW.kind != OLD.kind BEGIN SELECT RAISE(ABORT, 'window has an active hibernation operation'); END"sv },
            { "GuardHibernationCandidateWindowMetadata"sv, "CREATE TRIGGER GuardHibernationCandidateWindowMetadata BEFORE UPDATE OF active_tab_index ON Sessions WHEN EXISTS (SELECT 1 FROM TabHibernationCandidates WHERE window_id = OLD.id AND phase IN (0, 2)) AND NEW.active_tab_index != OLD.active_tab_index BEGIN SELECT RAISE(ABORT, 'window has an active hibernation operation'); END"sv },
            { "GuardHibernationCandidateSnapshot"sv, "CREATE TRIGGER GuardHibernationCandidateSnapshot BEFORE UPDATE OF tab_model_snapshot ON Sessions WHEN EXISTS (SELECT 1 FROM TabHibernationCandidates WHERE window_id = OLD.id AND phase IN (0, 2) AND (pending_window_snapshot IS NULL OR pending_window_snapshot IS NOT NEW.tab_model_snapshot)) BEGIN SELECT RAISE(ABORT, 'window has an active hibernation operation'); END"sv },
        } };
        for (auto const& [name, expected_sql] : candidate_triggers) {
            auto trigger = TRY(read_pending_release_schema_object(database, name));
            if (!trigger.has_value() || trigger->type != "trigger"sv || !sql_definition_matches(trigger->sql, expected_sql))
                return Error::from_string_literal("Sessions hibernation guard trigger has an unknown definition");
        }
        auto count = TRY(database.prepare_statement("SELECT 1 FROM TabHibernationCandidates LIMIT 1;"sv));
        bool has_candidate = false;
        TRY(database.try_execute_statement(count, [&](auto) -> ErrorOr<void> { has_candidate = true; return {}; }));
        if (has_candidate && version.value() == SESSIONS_SCHEMA_HIBERNATION_CANDIDATE_VERSION)
            return Error::from_string_literal("Sessions v14 contains candidates whose process/storage identity cannot be upgraded safely");
        if (has_candidate && !allow_verified_current_candidates)
            return Error::from_string_literal("Sessions startup is blocked by an unresolved hibernation candidate");
        if (version.value() == SESSIONS_SCHEMA_HIBERNATION_CANDIDATE_VERSION) {
            for (auto const& table_check : candidate_history_tables) {
                auto statement = TRY(database.prepare_statement(MUST(String::formatted("SELECT 1 FROM {} LIMIT 1;", table_check.name))));
                bool has_orphaned_history = false;
                TRY(database.try_execute_statement(statement, [&](auto) -> ErrorOr<void> { has_orphaned_history = true; return {}; }));
                if (has_orphaned_history)
                    return Error::from_string_literal("Sessions v14 candidate history contains rows that cannot be rebound safely");
            }
            auto foreign_key_check = TRY(database.prepare_statement("PRAGMA foreign_key_check;"sv));
            bool has_foreign_key_error = false;
            TRY(database.try_execute_statement(foreign_key_check, [&](auto) -> ErrorOr<void> { has_foreign_key_error = true; return {}; }));
            if (has_foreign_key_error)
                return Error::from_string_literal("Sessions v14 candidate namespace has foreign-key errors");
            return {};
        }
        return {};
    }
    auto journal = TRY(read_pending_release_schema_object(database, "PendingTabReleases"sv));

    if (!journal.has_value()) {
        if (version.value_or(0) >= SESSIONS_SCHEMA_PENDING_TAB_RELEASE_VERSION)
            return Error::from_string_literal("Sessions schema requires a pending-release journal table, but it is missing");
        return {};
    }

    if (journal->type != "table"sv)
        return Error::from_string_literal("Sessions pending-release journal is not a table");
    if (!version.has_value() || *version < SESSIONS_SCHEMA_PENDING_TAB_RELEASE_VERSION)
        return Error::from_string_literal("Sessions pending-release journal is inconsistent with its schema version");

    static constexpr StringView expected_journal_sql = "CREATE TABLE PendingTabReleases (operation_nonce INTEGER PRIMARY KEY CHECK (operation_nonce > 0), window_id INTEGER NOT NULL, tab_id INTEGER NOT NULL UNIQUE, host_generation INTEGER NOT NULL CHECK (host_generation > 0))"sv;
    if (!sql_definition_matches(journal->sql, expected_journal_sql))
        return Error::from_string_literal("Sessions pending-release journal has unknown constraints or layout");

    // Preparing this bounded query verifies the expected journal columns before
    // any migration can change the database. Any row, even one with malformed
    // values, blocks migration and remains available for recovery.
    auto pending_statement = TRY(database.prepare_statement("SELECT operation_nonce, window_id, tab_id, host_generation FROM PendingTabReleases LIMIT 1;"sv));
    bool has_pending_row = false;
    TRY(database.try_execute_statement(pending_statement, [&](auto) -> ErrorOr<void> {
        has_pending_row = true;
        return {};
    }));
    if (has_pending_row)
        return Error::from_string_literal("Sessions migration is blocked by an unresolved pending tab release");

    static constexpr Array<PendingReleaseTriggerDefinition, 6> trigger_definitions { {
        { "GuardPendingReleaseTabDelete"sv, "CREATE TRIGGER GuardPendingReleaseTabDelete BEFORE DELETE ON SessionTabs WHEN EXISTS (SELECT 1 FROM PendingTabReleases WHERE tab_id = OLD.id) BEGIN SELECT RAISE(ABORT, 'tab has an unresolved pending release'); END"sv, SESSIONS_SCHEMA_PENDING_TAB_RELEASE_GUARDS_VERSION },
        { "GuardPendingReleaseTabUpdate"sv, "CREATE TRIGGER GuardPendingReleaseTabUpdate BEFORE UPDATE OF id, session_id, tab_ordinal, active_url, current_used_step_index, pinned ON SessionTabs WHEN EXISTS (SELECT 1 FROM PendingTabReleases WHERE tab_id = OLD.id) AND (NEW.id != OLD.id OR NEW.session_id != OLD.session_id OR NEW.tab_ordinal != OLD.tab_ordinal OR NEW.active_url != OLD.active_url OR NEW.current_used_step_index != OLD.current_used_step_index OR NEW.pinned != OLD.pinned) BEGIN SELECT RAISE(ABORT, 'tab has an unresolved pending release'); END"sv, SESSIONS_SCHEMA_PENDING_TAB_RELEASE_GUARDS_VERSION },
        { "GuardPendingReleaseWindowDelete"sv, "CREATE TRIGGER GuardPendingReleaseWindowDelete BEFORE DELETE ON Sessions WHEN EXISTS (SELECT 1 FROM PendingTabReleases WHERE window_id = OLD.id) BEGIN SELECT RAISE(ABORT, 'window has an unresolved pending release'); END"sv, SESSIONS_SCHEMA_PENDING_TAB_RELEASE_GUARDS_VERSION },
        { "GuardPendingReleaseWindowKind"sv, "CREATE TRIGGER GuardPendingReleaseWindowKind BEFORE UPDATE OF kind ON Sessions WHEN EXISTS (SELECT 1 FROM PendingTabReleases WHERE window_id = OLD.id) AND NEW.kind != OLD.kind BEGIN SELECT RAISE(ABORT, 'window has an unresolved pending release'); END"sv, SESSIONS_SCHEMA_PENDING_TAB_RELEASE_GUARDS_VERSION },
        { "GuardPendingReleaseSnapshot"sv, "CREATE TRIGGER GuardPendingReleaseSnapshot BEFORE UPDATE OF tab_model_snapshot ON Sessions WHEN EXISTS (SELECT 1 FROM PendingTabReleases WHERE window_id = OLD.id) AND NEW.tab_model_snapshot IS NOT OLD.tab_model_snapshot BEGIN SELECT RAISE(ABORT, 'window has an unresolved pending release'); END"sv, SESSIONS_SCHEMA_PENDING_TAB_RELEASE_GUARDS_VERSION },
        { "GuardPendingReleaseTabInsert"sv, "CREATE TRIGGER GuardPendingReleaseTabInsert BEFORE INSERT ON SessionTabs WHEN EXISTS (SELECT 1 FROM PendingTabReleases WHERE window_id = NEW.session_id) BEGIN SELECT RAISE(ABORT, 'window has an unresolved pending release'); END"sv, SESSIONS_SCHEMA_PENDING_TAB_INSERT_GUARD_VERSION },
    } };

    for (auto const& definition : trigger_definitions) {
        auto trigger = TRY(read_pending_release_schema_object(database, definition.name));
        if (!trigger.has_value()) {
            if (*version >= definition.required_version)
                return Error::from_string_literal("Sessions pending-release guard trigger is missing");
            continue;
        }
        if (trigger->type != "trigger"sv || !sql_definition_matches(trigger->sql, definition.sql))
            return Error::from_string_literal("Sessions pending-release guard trigger has an unknown definition");
    }

    return {};
}

static ErrorOr<void> reject_pending_release_rows_before_migration(Database::Database& database)
{
    return validate_pending_release_schema(database, false);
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
            .version = SESSIONS_SCHEMA_TAB_MODEL_SNAPSHOT_VERSION,
            .sql = R"#(
                ALTER TABLE Sessions ADD COLUMN tab_model_snapshot TEXT;
            )#"sv,
        },
        {
            .version = SESSIONS_SCHEMA_PENDING_TAB_RELEASE_VERSION,
            .sql = R"#(
                CREATE TABLE IF NOT EXISTS PendingTabReleases (
                    operation_nonce INTEGER PRIMARY KEY CHECK (operation_nonce > 0),
                    window_id INTEGER NOT NULL,
                    tab_id INTEGER NOT NULL UNIQUE,
                    host_generation INTEGER NOT NULL CHECK (host_generation > 0)
                );

                CREATE INDEX IF NOT EXISTS PendingTabReleasesByWindow ON PendingTabReleases(window_id, tab_id);
            )#"sv,
        },
        {
            .version = SESSIONS_SCHEMA_PENDING_TAB_RELEASE_GUARDS_VERSION,
            .sql = R"#(
                CREATE TRIGGER IF NOT EXISTS GuardPendingReleaseTabDelete
                BEFORE DELETE ON SessionTabs
                WHEN EXISTS (SELECT 1 FROM PendingTabReleases WHERE tab_id = OLD.id)
                BEGIN SELECT RAISE(ABORT, 'tab has an unresolved pending release'); END;

                CREATE TRIGGER IF NOT EXISTS GuardPendingReleaseTabUpdate
                BEFORE UPDATE OF id, session_id, tab_ordinal, active_url, current_used_step_index, pinned ON SessionTabs
                WHEN EXISTS (SELECT 1 FROM PendingTabReleases WHERE tab_id = OLD.id)
                    AND (NEW.id != OLD.id OR NEW.session_id != OLD.session_id OR NEW.tab_ordinal != OLD.tab_ordinal
                        OR NEW.active_url != OLD.active_url OR NEW.current_used_step_index != OLD.current_used_step_index OR NEW.pinned != OLD.pinned)
                BEGIN SELECT RAISE(ABORT, 'tab has an unresolved pending release'); END;

                CREATE TRIGGER IF NOT EXISTS GuardPendingReleaseWindowDelete
                BEFORE DELETE ON Sessions
                WHEN EXISTS (SELECT 1 FROM PendingTabReleases WHERE window_id = OLD.id)
                BEGIN SELECT RAISE(ABORT, 'window has an unresolved pending release'); END;

                CREATE TRIGGER IF NOT EXISTS GuardPendingReleaseWindowKind
                BEFORE UPDATE OF kind ON Sessions
                WHEN EXISTS (SELECT 1 FROM PendingTabReleases WHERE window_id = OLD.id) AND NEW.kind != OLD.kind
                BEGIN SELECT RAISE(ABORT, 'window has an unresolved pending release'); END;

                CREATE TRIGGER IF NOT EXISTS GuardPendingReleaseSnapshot
                BEFORE UPDATE OF tab_model_snapshot ON Sessions
                WHEN EXISTS (SELECT 1 FROM PendingTabReleases WHERE window_id = OLD.id)
                    AND NEW.tab_model_snapshot IS NOT OLD.tab_model_snapshot
                BEGIN SELECT RAISE(ABORT, 'window has an unresolved pending release'); END;
            )#"sv,
        },
        {
            .version = SESSIONS_SCHEMA_PENDING_TAB_INSERT_GUARD_VERSION,
            .sql = R"#(
                CREATE TRIGGER IF NOT EXISTS GuardPendingReleaseTabInsert
                BEFORE INSERT ON SessionTabs
                WHEN EXISTS (SELECT 1 FROM PendingTabReleases WHERE window_id = NEW.session_id)
                BEGIN SELECT RAISE(ABORT, 'window has an unresolved pending release'); END;
            )#"sv,
        },
        {
            .version = SESSIONS_SCHEMA_HIBERNATION_CANDIDATE_VERSION,
            .sql = R"#(
                DROP TRIGGER IF EXISTS GuardPendingReleaseTabDelete;
                DROP TRIGGER IF EXISTS GuardPendingReleaseTabUpdate;
                DROP TRIGGER IF EXISTS GuardPendingReleaseWindowDelete;
                DROP TRIGGER IF EXISTS GuardPendingReleaseWindowKind;
                DROP TRIGGER IF EXISTS GuardPendingReleaseSnapshot;
                DROP TRIGGER IF EXISTS GuardPendingReleaseTabInsert;
                DROP INDEX IF EXISTS PendingTabReleasesByWindow;
                DROP TABLE IF EXISTS PendingTabReleases;

                CREATE TABLE TabHibernationCandidates (
                    tab_id INTEGER PRIMARY KEY REFERENCES SessionTabs(id) ON DELETE CASCADE,
                    window_id INTEGER NOT NULL REFERENCES Sessions(id) ON DELETE CASCADE,
                    source_generation INTEGER NOT NULL CHECK (typeof(source_generation) = 'integer' AND source_generation > 0 AND source_generation < 9223372036854775806),
                    target_generation INTEGER NOT NULL CHECK (typeof(target_generation) = 'integer' AND target_generation = source_generation + 1 AND target_generation < 9223372036854775807),
                    operation_nonce INTEGER NOT NULL CHECK (typeof(operation_nonce) = 'integer' AND operation_nonce > 0),
                    source_boot_id TEXT NOT NULL CHECK (typeof(source_boot_id) = 'text' AND length(source_boot_id) > 0 AND length(source_boot_id) <= 128),
                    source_pid INTEGER NOT NULL CHECK (typeof(source_pid) = 'integer' AND source_pid > 0),
                    source_start_time_ticks INTEGER NOT NULL CHECK (typeof(source_start_time_ticks) = 'integer' AND source_start_time_ticks > 0),
                    source_child_id INTEGER NOT NULL CHECK (typeof(source_child_id) = 'integer' AND source_child_id > 0),
                    source_page_id INTEGER NOT NULL CHECK (typeof(source_page_id) = 'integer' AND source_page_id > 0),
                    phase INTEGER NOT NULL CHECK (typeof(phase) = 'integer' AND phase BETWEEN 0 AND 3),
                    storage_payload BLOB NOT NULL CHECK (typeof(storage_payload) = 'blob' AND length(storage_payload) > 0 AND length(storage_payload) <= 16777216),
                    storage_digest TEXT NOT NULL CHECK (typeof(storage_digest) = 'text' AND length(storage_digest) = 64),
                    history_current_used_step_index INTEGER,
                    pending_window_snapshot TEXT,
                    wake_nonce INTEGER,
                    wake_target_generation INTEGER,
                    wake_boot_id TEXT,
                    wake_pid INTEGER,
                    wake_start_time_ticks INTEGER,
                    wake_child_id INTEGER,
                    wake_page_id INTEGER,
                    CHECK ((phase IN (0, 2) AND typeof(pending_window_snapshot) = 'text' AND length(CAST(pending_window_snapshot AS BLOB)) <= 16777216) OR (phase IN (1, 3) AND pending_window_snapshot IS NULL)),
                    CHECK ((phase = 3 AND history_current_used_step_index IS NULL) OR (phase IN (0, 1, 2) AND typeof(history_current_used_step_index) = 'integer' AND history_current_used_step_index >= 0)),
                    CHECK ((phase IN (0, 1) AND wake_nonce IS NULL AND wake_target_generation IS NULL AND wake_boot_id IS NULL AND wake_pid IS NULL AND wake_start_time_ticks IS NULL AND wake_child_id IS NULL AND wake_page_id IS NULL)
                        OR (phase IN (2, 3) AND typeof(wake_nonce) = 'integer' AND wake_nonce > 0 AND typeof(wake_target_generation) = 'integer' AND wake_target_generation = target_generation + 1
                            AND ((wake_pid IS NULL AND wake_boot_id IS NULL AND wake_start_time_ticks IS NULL AND wake_child_id IS NULL AND wake_page_id IS NULL AND phase = 2)
                                OR (wake_pid IS NOT NULL AND typeof(wake_pid) = 'integer' AND wake_pid > 0 AND typeof(wake_boot_id) = 'text' AND length(wake_boot_id) > 0 AND length(wake_boot_id) <= 128 AND wake_start_time_ticks IS NOT NULL AND typeof(wake_start_time_ticks) = 'integer' AND wake_start_time_ticks > 0 AND wake_child_id IS NOT NULL AND typeof(wake_child_id) = 'integer' AND wake_child_id > 0 AND wake_page_id IS NOT NULL AND typeof(wake_page_id) = 'integer' AND wake_page_id > 0))))
                );
                CREATE INDEX TabHibernationCandidatesByWindow ON TabHibernationCandidates(window_id, tab_id);
                CREATE UNIQUE INDEX OneActiveHibernationCandidatePerWindow ON TabHibernationCandidates(window_id) WHERE phase IN (0, 2);

                CREATE TABLE HibernationCandidateUsedSteps (
                    tab_id INTEGER NOT NULL REFERENCES TabHibernationCandidates(tab_id) ON DELETE CASCADE,
                    step_ordinal INTEGER NOT NULL,
                    step INTEGER NOT NULL
                );
                CREATE TABLE HibernationCandidateHistories (
                    id INTEGER PRIMARY KEY,
                    tab_id INTEGER NOT NULL REFERENCES TabHibernationCandidates(tab_id) ON DELETE CASCADE
                );
                CREATE TABLE HibernationCandidateNestedHistories (
                    parent_history_id INTEGER NOT NULL,
                    parent_entry_ordinal INTEGER NOT NULL,
                    nested_ordinal INTEGER NOT NULL,
                    nested_history_namespace_id INTEGER NOT NULL,
                    nested_history_local_id INTEGER NOT NULL,
                    child_history_id INTEGER NOT NULL UNIQUE REFERENCES HibernationCandidateHistories(id) ON DELETE CASCADE,
                    FOREIGN KEY (parent_history_id, parent_entry_ordinal) REFERENCES HibernationCandidateEntries(history_id, entry_ordinal) ON DELETE CASCADE
                );
                CREATE TABLE HibernationCandidateEntries (
                    id INTEGER PRIMARY KEY,
                    history_id INTEGER NOT NULL REFERENCES HibernationCandidateHistories(id) ON DELETE CASCADE,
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
                    directive_state_namespace_id INTEGER NOT NULL DEFAULT 0,
                    directive_state_local_id INTEGER NOT NULL DEFAULT 0,
                    directive_state_value TEXT,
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
                    reload_pending INTEGER NOT NULL,
                    user_agent_initiated INTEGER NOT NULL DEFAULT 0
                );
                CREATE TABLE HibernationCandidatePolicyContainers (
                    id INTEGER PRIMARY KEY,
                    history_id INTEGER NOT NULL,
                    entry_ordinal INTEGER NOT NULL,
                    referrer_policy INTEGER NOT NULL,
                    embedder_policy_value INTEGER NOT NULL,
                    embedder_policy_report_only_value INTEGER NOT NULL,
                    embedder_policy_reporting_endpoint TEXT NOT NULL,
                    embedder_policy_report_only_reporting_endpoint TEXT NOT NULL,
                    force_load_at_top INTEGER NOT NULL DEFAULT 0,
                    insecure_requests_policy INTEGER NOT NULL DEFAULT 0,
                    FOREIGN KEY (history_id, entry_ordinal) REFERENCES HibernationCandidateEntries(history_id, entry_ordinal) ON DELETE CASCADE
                );
                CREATE TABLE HibernationCandidateCspPolicies (
                    id INTEGER PRIMARY KEY,
                    container_id INTEGER NOT NULL REFERENCES HibernationCandidatePolicyContainers(id) ON DELETE CASCADE,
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
                CREATE TABLE HibernationCandidateCspDirectives (
                    id INTEGER PRIMARY KEY,
                    policy_id INTEGER NOT NULL REFERENCES HibernationCandidateCspPolicies(id) ON DELETE CASCADE,
                    directive_ordinal INTEGER NOT NULL,
                    name TEXT NOT NULL
                );
                CREATE TABLE HibernationCandidateCspDirectiveValues (
                    directive_id INTEGER NOT NULL REFERENCES HibernationCandidateCspDirectives(id) ON DELETE CASCADE,
                    value_ordinal INTEGER NOT NULL,
                    value TEXT NOT NULL
                );
                CREATE TABLE HibernationCandidateUpgradeInsecureNavigations (
                    container_id INTEGER NOT NULL REFERENCES HibernationCandidatePolicyContainers(id) ON DELETE CASCADE,
                    tuple_ordinal INTEGER NOT NULL,
                    host TEXT NOT NULL,
                    port INTEGER
                );
                CREATE UNIQUE INDEX HibernationCandidateUsedStepsByTabIndex ON HibernationCandidateUsedSteps(tab_id, step_ordinal);
                CREATE INDEX HibernationCandidateHistoriesByTabIndex ON HibernationCandidateHistories(tab_id);
                CREATE UNIQUE INDEX HibernationCandidateNestedHistoriesByParentIndex ON HibernationCandidateNestedHistories(parent_history_id, parent_entry_ordinal, nested_ordinal);
                CREATE UNIQUE INDEX HibernationCandidateEntriesByHistoryIndex ON HibernationCandidateEntries(history_id, entry_ordinal);
                CREATE UNIQUE INDEX HibernationCandidatePolicyContainersByHistoryIndex ON HibernationCandidatePolicyContainers(history_id, entry_ordinal);
                CREATE UNIQUE INDEX HibernationCandidateCspPoliciesByContainerIndex ON HibernationCandidateCspPolicies(container_id, policy_ordinal);
                CREATE UNIQUE INDEX HibernationCandidateCspDirectivesByPolicyIndex ON HibernationCandidateCspDirectives(policy_id, directive_ordinal);
                CREATE UNIQUE INDEX HibernationCandidateCspDirectiveValuesByDirectiveIndex ON HibernationCandidateCspDirectiveValues(directive_id, value_ordinal);
                CREATE UNIQUE INDEX HibernationCandidateUpgradeInsecureNavigationsByContainerIndex ON HibernationCandidateUpgradeInsecureNavigations(container_id, tuple_ordinal);

                CREATE TRIGGER GuardHibernationCandidateTabDelete
                BEFORE DELETE ON SessionTabs WHEN EXISTS (SELECT 1 FROM TabHibernationCandidates WHERE tab_id = OLD.id AND phase IN (0, 2))
                BEGIN SELECT RAISE(ABORT, 'tab has an active hibernation operation'); END;
                CREATE TRIGGER GuardHibernationCandidateTabUpdate
                BEFORE UPDATE OF id, session_id, tab_ordinal, active_url, current_used_step_index, pinned ON SessionTabs
                WHEN EXISTS (SELECT 1 FROM TabHibernationCandidates WHERE tab_id = OLD.id AND phase IN (0, 2))
                    AND (NEW.id != OLD.id OR NEW.session_id != OLD.session_id OR NEW.tab_ordinal != OLD.tab_ordinal OR NEW.active_url != OLD.active_url OR NEW.current_used_step_index != OLD.current_used_step_index OR NEW.pinned != OLD.pinned)
                BEGIN SELECT RAISE(ABORT, 'tab has an active hibernation operation'); END;
                CREATE TRIGGER GuardHibernationCandidateWindowTabDelete
                BEFORE DELETE ON SessionTabs WHEN EXISTS (SELECT 1 FROM TabHibernationCandidates WHERE window_id = OLD.session_id AND phase IN (0, 2))
                BEGIN SELECT RAISE(ABORT, 'window has an active hibernation operation'); END;
                CREATE TRIGGER GuardHibernationCandidateWindowTabUpdate
                BEFORE UPDATE OF session_id, tab_ordinal, active_url, current_used_step_index, pinned ON SessionTabs
                WHEN (EXISTS (SELECT 1 FROM TabHibernationCandidates WHERE window_id = OLD.session_id AND phase IN (0, 2)) OR EXISTS (SELECT 1 FROM TabHibernationCandidates WHERE window_id = NEW.session_id AND phase IN (0, 2)))
                    AND (NEW.session_id != OLD.session_id OR NEW.tab_ordinal != OLD.tab_ordinal OR NEW.active_url != OLD.active_url OR NEW.current_used_step_index != OLD.current_used_step_index OR NEW.pinned != OLD.pinned)
                BEGIN SELECT RAISE(ABORT, 'window has an active hibernation operation'); END;
                CREATE TRIGGER GuardHibernationCandidateWindowDelete
                BEFORE DELETE ON Sessions WHEN EXISTS (SELECT 1 FROM TabHibernationCandidates WHERE window_id = OLD.id AND phase IN (0, 2))
                BEGIN SELECT RAISE(ABORT, 'window owns a hibernation candidate'); END;
                CREATE TRIGGER GuardHibernationCandidateWindowInsert
                BEFORE INSERT ON SessionTabs WHEN EXISTS (SELECT 1 FROM TabHibernationCandidates WHERE window_id = NEW.session_id AND phase IN (0, 2))
                BEGIN SELECT RAISE(ABORT, 'window has an active hibernation operation'); END;
                CREATE TRIGGER GuardHibernationCandidateWindowKind
                BEFORE UPDATE OF kind ON Sessions WHEN EXISTS (SELECT 1 FROM TabHibernationCandidates WHERE window_id = OLD.id AND phase IN (0, 2)) AND NEW.kind != OLD.kind
                BEGIN SELECT RAISE(ABORT, 'window has an active hibernation operation'); END;
                CREATE TRIGGER GuardHibernationCandidateWindowMetadata
                BEFORE UPDATE OF active_tab_index ON Sessions WHEN EXISTS (SELECT 1 FROM TabHibernationCandidates WHERE window_id = OLD.id AND phase IN (0, 2)) AND NEW.active_tab_index != OLD.active_tab_index
                BEGIN SELECT RAISE(ABORT, 'window has an active hibernation operation'); END;
                CREATE TRIGGER GuardHibernationCandidateSnapshot
                BEFORE UPDATE OF tab_model_snapshot ON Sessions
                WHEN EXISTS (SELECT 1 FROM TabHibernationCandidates WHERE window_id = OLD.id AND phase IN (0, 2) AND (pending_window_snapshot IS NULL OR pending_window_snapshot IS NOT NEW.tab_model_snapshot))
                BEGIN SELECT RAISE(ABORT, 'window has an active hibernation operation'); END;
            )#"sv,
        },
        {
            .version = SESSIONS_SCHEMA_VERIFIED_HIBERNATION_CANDIDATE_VERSION,
            .sql = "DROP TABLE TabHibernationCandidates;"sv,
            .backfill = create_verified_hibernation_candidate_schema,
        },
    });

    return database.migrate("Sessions"sv, migrations, mode, reject_pending_release_rows_before_migration);
}

ErrorOr<Database::MigrationOutcome> SessionStore::migrate_schema(Database::Database& database, Database::MigrationMode mode)
{
    return PersistedStorage::migrate_schema(database, mode);
}

ErrorOr<bool> SessionStore::has_persisted_hibernation_candidates(Database::Database& database)
{
    auto persisted_storage = TRY(PersistedStorage::create(database));
    return persisted_storage.has_any_hibernation_candidate();
}

ErrorOr<SessionStore::PersistedStorage> SessionStore::PersistedStorage::create(Database::Database& database)
{
    if (database.options().foreign_keys != Database::Database::ForeignKeys::Yes)
        return Error::from_string_literal("Session storage relies on cascading deletes; open the connection with foreign keys enabled");

    Statements statements {};
    statements.insert_session = TRY(database.prepare_statement("INSERT INTO Sessions (id, kind, closed_time, close_sequence, source_window_id, source_tab_index, origin, active_tab_index) VALUES (:id, :kind, :closed_time, :close_sequence, :source_window_id, :source_tab_index, :origin, :active_tab_index);"sv));
    statements.insert_tab = TRY(database.prepare_statement("INSERT INTO SessionTabs (id, session_id, tab_ordinal, active_url, current_used_step_index) VALUES (:id, :session_id, :tab_ordinal, :active_url, :current_used_step_index);"sv));
    statements.insert_tab_if_missing = TRY(database.prepare_statement("INSERT OR IGNORE INTO SessionTabs (id, session_id, tab_ordinal, active_url, current_used_step_index) VALUES (:id, :session_id, :tab_ordinal, :active_url, :current_used_step_index);"sv));
    statements.update_tab_row = TRY(database.prepare_statement("UPDATE SessionTabs SET active_url = :active_url, current_used_step_index = :current_used_step_index, pinned = :pinned WHERE id = :id;"sv));
    statements.update_tab_placement = TRY(database.prepare_statement("UPDATE SessionTabs SET session_id = :session_id, tab_ordinal = :tab_ordinal, pinned = :pinned WHERE id = :id;"sv));
    statements.update_tab_parent = TRY(database.prepare_statement("UPDATE SessionTabs SET session_id = :session_id, tab_ordinal = :tab_ordinal WHERE id = :id;"sv));
    statements.update_session_closed = TRY(database.prepare_statement("UPDATE Sessions SET kind = :kind, closed_time = :closed_time, close_sequence = :close_sequence, source_window_id = :source_window_id, source_tab_index = :source_tab_index, origin = :origin, active_tab_index = :active_tab_index, restore_at_launch = :restore_at_launch WHERE id = :id;"sv));
    statements.update_session_metadata = TRY(database.prepare_statement("UPDATE Sessions SET active_tab_index = :active_tab_index, activation_sequence = :activation_sequence WHERE id = :id;"sv));
    statements.delete_session = TRY(database.prepare_statement("DELETE FROM Sessions WHERE id = :id;"sv));
    statements.delete_tab = TRY(database.prepare_statement("DELETE FROM SessionTabs WHERE id = :id;"sv));
    statements.prune_closed = TRY(database.prepare_statement(R"#(
        DELETE FROM Sessions WHERE kind = :kind
            AND NOT EXISTS (
                SELECT 1 FROM TabHibernationCandidates c
                WHERE c.window_id = Sessions.id AND c.phase IN (1, 3)
                    AND Sessions.id = (
                        SELECT id FROM Sessions WHERE kind = :kind AND restore_at_launch != 0
                        ORDER BY close_sequence DESC, closed_time DESC, id DESC LIMIT 1))
            AND id NOT IN (
                SELECT id FROM Sessions WHERE kind = :kind ORDER BY close_sequence DESC, closed_time DESC, id DESC LIMIT :max_units);
    )#"sv));
    statements.select_max_session_id = TRY(database.prepare_statement("SELECT MAX(id) AS maximum_id FROM Sessions;"sv));
    statements.select_max_tab_id = TRY(database.prepare_statement("SELECT MAX(id) AS maximum_id FROM SessionTabs;"sv));
    statements.select_max_close_sequence = TRY(database.prepare_statement("SELECT MAX(close_sequence) AS maximum_id FROM Sessions;"sv));
    statements.select_closed_sessions = TRY(database.prepare_statement("SELECT id, closed_time, close_sequence, source_window_id, source_tab_index, origin, active_tab_index, x, y, width, height, maximized FROM Sessions WHERE kind = :kind ORDER BY close_sequence DESC, closed_time DESC, id DESC LIMIT :max_units;"sv));
    statements.select_session_tabs = TRY(database.prepare_statement("SELECT id, tab_ordinal, active_url, current_used_step_index, pinned FROM SessionTabs WHERE session_id = :session_id ORDER BY tab_ordinal;"sv));
    statements.select_max_activation_sequence = TRY(database.prepare_statement("SELECT MAX(activation_sequence) AS maximum_id FROM Sessions;"sv));
    statements.update_session_geometry = TRY(database.prepare_statement("UPDATE Sessions SET x = :x, y = :y, width = :width, height = :height, maximized = :maximized WHERE id = :id;"sv));
    statements.select_open_sessions = TRY(database.prepare_statement("SELECT id, active_tab_index, activation_sequence, x, y, width, height, maximized FROM Sessions WHERE kind = :open_window_kind ORDER BY activation_sequence, id;"sv));
    statements.select_restore_at_launch_session = TRY(database.prepare_statement("SELECT id, active_tab_index, activation_sequence, x, y, width, height, maximized FROM Sessions WHERE kind = :closed_window_kind AND restore_at_launch != 0 ORDER BY close_sequence DESC, id DESC LIMIT 1;"sv));
    statements.clear_restore_at_launch = TRY(database.prepare_statement("UPDATE Sessions SET restore_at_launch = 0 WHERE restore_at_launch != 0;"sv));
    statements.reopen_closed_session = TRY(database.prepare_statement("UPDATE Sessions SET kind = :open_window_kind, closed_time = 0, close_sequence = 0, source_window_id = NULL, source_tab_index = NULL, origin = :origin WHERE id = :id;"sv));
    statements.recover_open_session = TRY(database.prepare_statement("UPDATE Sessions SET kind = :closed_window_kind, closed_time = :closed_time, close_sequence = :close_sequence, source_window_id = NULL, source_tab_index = NULL, origin = :origin WHERE id = :id;"sv));
    statements.delete_empty_open_sessions = TRY(database.prepare_statement("DELETE FROM Sessions WHERE kind = :open_window_kind AND NOT EXISTS (SELECT 1 FROM SessionTabs WHERE session_id = Sessions.id);"sv));
    statements.select_lifecycle = TRY(database.prepare_statement("SELECT clean_exit, consecutive_unclean_exits FROM SessionLifecycle WHERE id = 1;"sv));
    statements.write_lifecycle = TRY(database.prepare_statement("INSERT INTO SessionLifecycle (id, clean_exit, consecutive_unclean_exits) VALUES (1, :clean_exit, :consecutive_unclean_exits) ON CONFLICT (id) DO UPDATE SET clean_exit = excluded.clean_exit, consecutive_unclean_exits = excluded.consecutive_unclean_exits;"sv));
    statements.select_snapshot_window = TRY(database.prepare_statement("SELECT kind FROM Sessions WHERE id = :id;"sv));
    statements.update_tab_model_snapshot = TRY(database.prepare_statement("UPDATE Sessions SET tab_model_snapshot = :snapshot WHERE id = :id AND kind = :open_window_kind;"sv));
    statements.select_tab_model_snapshot = TRY(database.prepare_statement("SELECT tab_model_snapshot IS NULL AS is_null, tab_model_snapshot FROM Sessions WHERE id = :id;"sv));
    statements.insert_hibernation_candidate = TRY(database.prepare_statement("INSERT INTO TabHibernationCandidates (tab_id, window_id, source_generation, target_generation, operation_nonce, source_boot_id, source_pid, source_start_time_ticks, source_child_id, source_page_id, source_pidfs_inode, phase, storage_revision, storage_payload, storage_digest, history_current_used_step_index, pending_window_snapshot) VALUES (:tab_id, :window_id, :source_generation, :target_generation, :operation_nonce, :source_boot_id, :source_pid, :source_start_time_ticks, :source_child_id, :source_page_id, :source_pidfs_inode, 0, :storage_revision, :storage_payload, :storage_digest, :history_current_used_step_index, :pending_window_snapshot);"sv));
    statements.select_hibernation_candidates = TRY(database.prepare_statement("SELECT c.tab_id, c.window_id, c.source_generation, c.target_generation, c.operation_nonce, c.source_boot_id, c.source_pid, c.source_start_time_ticks, c.source_child_id, c.source_page_id, c.source_pidfs_inode, c.phase, c.storage_revision, c.storage_payload, c.storage_digest, c.history_current_used_step_index, c.pending_window_snapshot, c.wake_nonce, c.wake_target_generation, c.wake_boot_id, c.wake_pid, c.wake_start_time_ticks, c.wake_child_id, c.wake_page_id, c.wake_pidfs_inode, t.session_id AS current_window_id, s.kind AS current_window_kind, s.tab_model_snapshot AS current_snapshot FROM TabHibernationCandidates c LEFT JOIN SessionTabs t ON t.id = c.tab_id LEFT JOIN Sessions s ON s.id = c.window_id ORDER BY c.window_id, c.tab_id;"sv));
    statements.select_hibernation_candidate_for_reader = TRY(database.prepare_statement("SELECT c.tab_id, c.window_id, c.source_generation, c.target_generation, c.operation_nonce, c.source_boot_id, c.source_pid, c.source_start_time_ticks, c.source_child_id, c.source_page_id, c.source_pidfs_inode, c.phase, c.storage_revision, c.storage_payload, c.storage_digest, c.history_current_used_step_index, c.pending_window_snapshot, c.wake_nonce, c.wake_target_generation, c.wake_boot_id, c.wake_pid, c.wake_start_time_ticks, c.wake_child_id, c.wake_page_id, c.wake_pidfs_inode, t.session_id AS current_window_id, s.kind AS current_window_kind, s.tab_model_snapshot AS current_snapshot FROM TabHibernationCandidates c LEFT JOIN SessionTabs t ON t.id = c.tab_id LEFT JOIN Sessions s ON s.id = c.window_id WHERE c.tab_id = :tab_id ORDER BY c.tab_id;"sv));
    statements.select_hibernation_candidate_page = TRY(database.prepare_statement("SELECT c.tab_id, c.window_id, c.source_generation, c.target_generation, c.operation_nonce, c.source_boot_id, c.source_pid, c.source_start_time_ticks, c.source_child_id, c.source_page_id, c.source_pidfs_inode, c.phase, c.storage_revision, c.storage_digest, typeof(c.storage_payload) AS payload_type, length(c.storage_payload) AS payload_bytes, c.history_current_used_step_index, c.wake_nonce, c.wake_target_generation, c.wake_boot_id, c.wake_pid, c.wake_start_time_ticks, c.wake_child_id, c.wake_page_id, c.wake_pidfs_inode, t.session_id AS current_window_id, s.kind AS current_window_kind, typeof(s.tab_model_snapshot) AS current_topology_type, length(CAST(s.tab_model_snapshot AS BLOB)) AS current_topology_bytes, typeof(c.pending_window_snapshot) AS pending_topology_type, length(CAST(c.pending_window_snapshot AS BLOB)) AS pending_topology_bytes, c.pending_window_snapshot IS s.tab_model_snapshot AS pending_matches_current FROM TabHibernationCandidates c LEFT JOIN SessionTabs t ON t.id = c.tab_id LEFT JOIN Sessions s ON s.id = c.window_id WHERE c.tab_id > :after_tab_id ORDER BY c.tab_id LIMIT :limit;"sv));
    statements.select_hibernation_candidate_storage_clear_page = TRY(database.prepare_statement("SELECT c.tab_id, c.window_id, c.source_generation, c.target_generation, c.operation_nonce, c.source_boot_id, c.source_pid, c.source_start_time_ticks, c.source_child_id, c.source_page_id, c.source_pidfs_inode, c.phase, c.storage_revision, c.storage_digest, typeof(c.storage_payload) AS payload_type, length(c.storage_payload) AS payload_bytes, c.history_current_used_step_index, c.pending_window_snapshot IS s.tab_model_snapshot AS pending_matches_current, typeof(s.tab_model_snapshot) AS current_topology_type, length(CAST(s.tab_model_snapshot AS BLOB)) AS current_topology_bytes, typeof(c.pending_window_snapshot) AS pending_topology_type, length(CAST(c.pending_window_snapshot AS BLOB)) AS pending_topology_bytes, t.session_id AS current_window_id, s.kind AS current_window_kind, c.wake_nonce, c.wake_target_generation, c.wake_boot_id, c.wake_pid, c.wake_start_time_ticks, c.wake_child_id, c.wake_page_id, c.wake_pidfs_inode FROM TabHibernationCandidates c LEFT JOIN SessionTabs t ON t.id = c.tab_id LEFT JOIN Sessions s ON s.id = c.window_id WHERE (:first_page = 1 OR c.tab_id > :after_tab_id) AND (:selected_tab_id = 0 OR c.tab_id = :selected_tab_id) ORDER BY c.tab_id LIMIT :limit;"sv));
    statements.select_hibernation_candidate_storage_payload = TRY(database.prepare_statement("SELECT storage_payload FROM TabHibernationCandidates WHERE tab_id = :tab_id;"sv));
    statements.select_hibernation_candidate_storage_payload_metadata = TRY(database.prepare_statement("SELECT typeof(storage_payload) AS payload_type, length(storage_payload) AS payload_bytes, storage_digest FROM TabHibernationCandidates WHERE tab_id = :tab_id;"sv));
    statements.update_hibernation_candidate_storage = TRY(database.prepare_statement("UPDATE TabHibernationCandidates SET storage_revision = :new_revision, storage_payload = :new_payload, storage_digest = :new_digest WHERE tab_id = :tab_id AND window_id = :window_id AND source_generation = :source_generation AND target_generation = :target_generation AND operation_nonce = :operation_nonce AND source_boot_id = :source_boot_id AND source_pid = :source_pid AND source_start_time_ticks = :source_start_time_ticks AND source_child_id = :source_child_id AND source_page_id = :source_page_id AND source_pidfs_inode = :source_pidfs_inode AND phase = :phase AND storage_revision = :old_revision AND storage_payload = :old_payload AND storage_digest = :old_digest AND wake_nonce IS :wake_nonce AND wake_target_generation IS :wake_target_generation AND wake_boot_id IS :wake_boot_id AND wake_pid IS :wake_pid AND wake_start_time_ticks IS :wake_start_time_ticks AND wake_child_id IS :wake_child_id AND wake_page_id IS :wake_page_id AND wake_pidfs_inode IS :wake_pidfs_inode RETURNING tab_id;"sv));
    statements.select_hibernation_candidate = TRY(database.prepare_statement("SELECT tab_id, window_id, source_generation, target_generation, operation_nonce, source_boot_id, source_pid, source_start_time_ticks, source_child_id, source_page_id, source_pidfs_inode, phase, storage_revision, storage_payload, storage_digest, history_current_used_step_index, pending_window_snapshot, wake_nonce, wake_target_generation, wake_boot_id, wake_pid, wake_start_time_ticks, wake_child_id, wake_page_id, wake_pidfs_inode FROM TabHibernationCandidates WHERE tab_id = :tab_id;"sv));
    statements.select_candidate_for_tab = TRY(database.prepare_statement("SELECT 1 FROM TabHibernationCandidates WHERE tab_id = :tab_id AND phase IN (0, 2) LIMIT 1;"sv));
    statements.select_candidate_for_window = TRY(database.prepare_statement("SELECT 1 FROM TabHibernationCandidates WHERE window_id = :window_id AND phase IN (0, 2) LIMIT 1;"sv));
    statements.select_stable_candidate_for_tab = TRY(database.prepare_statement("SELECT 1 FROM TabHibernationCandidates WHERE tab_id = :tab_id AND phase IN (1, 3) LIMIT 1;"sv));
    statements.select_any_hibernation_candidate = TRY(database.prepare_statement("SELECT 1 FROM TabHibernationCandidates LIMIT 1;"sv));
    statements.select_next_hibernation_candidate_tab = TRY(database.prepare_statement("SELECT tab_id FROM TabHibernationCandidates WHERE tab_id > :after_tab_id ORDER BY tab_id LIMIT 1;"sv));
    statements.select_invalid_hibernation_candidate_key = TRY(database.prepare_statement("SELECT tab_id FROM TabHibernationCandidates WHERE tab_id <= 0 LIMIT 1;"sv));
    statements.update_session_topology_for_hibernation_recovery = TRY(database.prepare_statement("UPDATE Sessions SET tab_model_snapshot = :snapshot WHERE id = :id AND kind IN (0, 2) AND tab_model_snapshot = :expected_snapshot RETURNING id;"sv));
    statements.insert_recovered_session_topology = TRY(database.prepare_statement("UPDATE Sessions SET tab_model_snapshot = :snapshot WHERE id = :id AND kind = 0 AND tab_model_snapshot IS NULL RETURNING id;"sv));
    statements.reset_pending_hibernation_wake = TRY(database.prepare_statement("UPDATE TabHibernationCandidates SET phase = 1, pending_window_snapshot = NULL, wake_nonce = NULL, wake_target_generation = NULL, wake_boot_id = NULL, wake_pid = NULL, wake_start_time_ticks = NULL, wake_child_id = NULL, wake_page_id = NULL, wake_pidfs_inode = NULL WHERE tab_id = :tab_id AND window_id = :window_id AND source_generation = :source_generation AND target_generation = :target_generation AND operation_nonce = :operation_nonce AND source_boot_id = :source_boot_id AND source_pid = :source_pid AND source_start_time_ticks = :source_start_time_ticks AND source_child_id = :source_child_id AND source_page_id = :source_page_id AND source_pidfs_inode = :source_pidfs_inode AND phase = 2 AND storage_revision = :storage_revision AND storage_payload = :storage_payload AND storage_digest = :storage_digest AND history_current_used_step_index = :history_index AND pending_window_snapshot = :expected_snapshot AND wake_nonce = :wake_nonce AND wake_target_generation = :wake_target_generation AND wake_boot_id IS :wake_boot_id AND wake_pid IS :wake_pid AND wake_start_time_ticks IS :wake_start_time_ticks AND wake_child_id IS :wake_child_id AND wake_page_id IS :wake_page_id AND wake_pidfs_inode IS :wake_pidfs_inode RETURNING tab_id;"sv));
    statements.rebase_live_hibernation_checkpoint = TRY(database.prepare_statement("UPDATE TabHibernationCandidates SET window_id = :new_window_id, source_generation = :new_source_generation, target_generation = :new_target_generation, operation_nonce = :new_operation_nonce, source_boot_id = :new_source_boot_id, source_pid = :new_source_pid, source_start_time_ticks = :new_source_start_time_ticks, source_child_id = :new_source_child_id, source_page_id = :new_source_page_id, source_pidfs_inode = :new_source_pidfs_inode, phase = 1, history_current_used_step_index = :new_history_index, pending_window_snapshot = NULL, wake_nonce = NULL, wake_target_generation = NULL, wake_boot_id = NULL, wake_pid = NULL, wake_start_time_ticks = NULL, wake_child_id = NULL, wake_page_id = NULL, wake_pidfs_inode = NULL WHERE tab_id = :tab_id AND window_id = :old_window_id AND source_generation = :old_source_generation AND target_generation = :old_target_generation AND operation_nonce = :old_operation_nonce AND source_boot_id = :old_source_boot_id AND source_pid = :old_source_pid AND source_start_time_ticks = :old_source_start_time_ticks AND source_child_id = :old_source_child_id AND source_page_id = :old_source_page_id AND source_pidfs_inode = :old_source_pidfs_inode AND phase = 3 AND storage_revision = :storage_revision AND storage_payload = :storage_payload AND storage_digest = :storage_digest AND wake_nonce = :wake_nonce AND wake_target_generation = :wake_target_generation AND wake_boot_id = :wake_boot_id AND wake_pid = :wake_pid AND wake_start_time_ticks = :wake_start_time_ticks AND wake_child_id = :wake_child_id AND wake_page_id = :wake_page_id AND wake_pidfs_inode = :wake_pidfs_inode RETURNING tab_id;"sv));
    statements.select_hibernation_tab_history_index = TRY(database.prepare_statement("SELECT current_used_step_index FROM SessionTabs WHERE id = :tab_id;"sv));
    statements.update_hibernation_release_finalize = TRY(database.prepare_statement("UPDATE TabHibernationCandidates SET phase = 1, pending_window_snapshot = NULL WHERE tab_id = :tab_id AND window_id = :window_id AND source_generation = :source_generation AND target_generation = :target_generation AND operation_nonce = :operation_nonce AND source_boot_id = :source_boot_id AND source_pid = :source_pid AND source_start_time_ticks = :source_start_time_ticks AND source_child_id = :source_child_id AND source_page_id = :source_page_id AND source_pidfs_inode = :source_pidfs_inode AND phase = 0 AND wake_nonce IS NULL AND wake_target_generation IS NULL AND wake_boot_id IS NULL AND wake_pid IS NULL AND wake_start_time_ticks IS NULL AND wake_child_id IS NULL AND wake_page_id IS NULL AND wake_pidfs_inode IS NULL AND pending_window_snapshot = :pending_window_snapshot RETURNING tab_id;"sv));
    statements.update_hibernation_begin_wake = TRY(database.prepare_statement("UPDATE TabHibernationCandidates SET phase = 2, wake_nonce = :wake_nonce, wake_target_generation = :wake_target_generation, pending_window_snapshot = :pending_window_snapshot, wake_boot_id = NULL, wake_pid = NULL, wake_start_time_ticks = NULL, wake_child_id = NULL, wake_page_id = NULL, wake_pidfs_inode = NULL WHERE tab_id = :tab_id AND window_id = :window_id AND source_generation = :source_generation AND target_generation = :target_generation AND operation_nonce = :operation_nonce AND source_boot_id = :source_boot_id AND source_pid = :source_pid AND source_start_time_ticks = :source_start_time_ticks AND source_child_id = :source_child_id AND source_page_id = :source_page_id AND source_pidfs_inode = :source_pidfs_inode AND storage_revision = :storage_revision AND storage_digest = :storage_digest AND phase = 1 AND wake_nonce IS NULL AND wake_target_generation IS NULL AND wake_boot_id IS NULL AND wake_pid IS NULL AND wake_start_time_ticks IS NULL AND wake_child_id IS NULL AND wake_page_id IS NULL AND wake_pidfs_inode IS NULL RETURNING tab_id;"sv));
    statements.bind_hibernation_wake_process = TRY(database.prepare_statement("UPDATE TabHibernationCandidates SET wake_boot_id = :wake_boot_id, wake_pid = :wake_pid, wake_start_time_ticks = :wake_start_time_ticks, wake_child_id = :wake_child_id, wake_page_id = :wake_page_id, wake_pidfs_inode = :wake_pidfs_inode WHERE tab_id = :tab_id AND window_id = :window_id AND source_generation = :source_generation AND target_generation = :target_generation AND operation_nonce = :operation_nonce AND source_boot_id = :source_boot_id AND source_pid = :source_pid AND source_start_time_ticks = :source_start_time_ticks AND source_child_id = :source_child_id AND source_page_id = :source_page_id AND source_pidfs_inode = :source_pidfs_inode AND wake_nonce = :wake_nonce AND wake_target_generation = :wake_target_generation AND phase = 2 AND wake_nonce IS NOT NULL AND wake_target_generation IS NOT NULL AND wake_boot_id IS NULL AND wake_pid IS NULL AND wake_start_time_ticks IS NULL AND wake_child_id IS NULL AND wake_page_id IS NULL AND wake_pidfs_inode IS NULL AND storage_revision = :storage_revision AND storage_digest = :storage_digest RETURNING tab_id;"sv));
    statements.abort_hibernation_wake = TRY(database.prepare_statement("UPDATE TabHibernationCandidates SET phase = 1, wake_nonce = NULL, wake_target_generation = NULL, pending_window_snapshot = NULL WHERE tab_id = :tab_id AND window_id = :window_id AND source_generation = :source_generation AND target_generation = :target_generation AND operation_nonce = :operation_nonce AND source_boot_id = :source_boot_id AND source_pid = :source_pid AND source_start_time_ticks = :source_start_time_ticks AND source_child_id = :source_child_id AND source_page_id = :source_page_id AND source_pidfs_inode = :source_pidfs_inode AND wake_nonce = :wake_nonce AND wake_target_generation = :wake_target_generation AND pending_window_snapshot = :pending_window_snapshot AND phase = 2 AND wake_nonce IS NOT NULL AND wake_target_generation IS NOT NULL AND wake_boot_id IS NULL AND wake_pid IS NULL AND wake_start_time_ticks IS NULL AND wake_child_id IS NULL AND wake_page_id IS NULL AND wake_pidfs_inode IS NULL AND storage_revision = :storage_revision AND storage_digest = :storage_digest RETURNING tab_id;"sv));
    statements.finalize_hibernation_wake = TRY(database.prepare_statement("UPDATE TabHibernationCandidates SET phase = 3, pending_window_snapshot = NULL, history_current_used_step_index = NULL WHERE tab_id = :tab_id AND window_id = :window_id AND source_generation = :source_generation AND target_generation = :target_generation AND operation_nonce = :operation_nonce AND source_boot_id = :source_boot_id AND source_pid = :source_pid AND source_start_time_ticks = :source_start_time_ticks AND source_child_id = :source_child_id AND source_page_id = :source_page_id AND source_pidfs_inode = :source_pidfs_inode AND wake_nonce = :wake_nonce AND wake_target_generation = :wake_target_generation AND wake_boot_id = :wake_boot_id AND wake_pid = :wake_pid AND wake_start_time_ticks = :wake_start_time_ticks AND wake_child_id = :wake_child_id AND wake_page_id = :wake_page_id AND wake_pidfs_inode = :wake_pidfs_inode AND storage_revision = :storage_revision AND storage_digest = :storage_digest AND pending_window_snapshot = :pending_window_snapshot AND phase = 2 RETURNING tab_id;"sv));
    statements.delete_hibernation_candidate = TRY(database.prepare_statement("DELETE FROM TabHibernationCandidates WHERE tab_id = :tab_id AND window_id = :window_id AND phase IN (1, 3);"sv));
    statements.update_candidate_window = TRY(database.prepare_statement("UPDATE TabHibernationCandidates SET window_id = :new_window_id WHERE tab_id = :tab_id AND window_id = :old_window_id AND phase IN (1, 3);"sv));
    statements.select_tab_window = TRY(database.prepare_statement("SELECT session_id FROM SessionTabs WHERE id = :tab_id;"sv));
    statements.snapshot_statements = TRY(prepare_session_history_snapshot_statements(database));

    return PersistedStorage { database, move(statements) };
}

ErrorOr<NonnullOwnPtr<SessionStore>> SessionStore::create(Database::Database& database, SessionLaunchPolicy policy, HibernationStartupRecoveryMode hibernation_recovery)
{
    auto persisted_storage = TRY(PersistedStorage::create(database));
    if (TRY(persisted_storage.has_any_hibernation_candidate())) {
        if (hibernation_recovery == HibernationStartupRecoveryMode::RefuseUnresolvedCandidates)
            return Error::from_string_literal("Session startup is blocked by an unresolved hibernation candidate; recovery is required before tabs can be restored");
        TRY(persisted_storage.recover_hibernation_candidates());
    }
    if (TRY(persisted_storage.has_any_hibernation_candidate()) && hibernation_recovery != HibernationStartupRecoveryMode::RecoverCandidates)
        return Error::from_string_literal("Session startup is blocked by an unresolved hibernation candidate; recovery is required before tabs can be restored");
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

void SessionStore::TransientStorage::set_tab_state(SessionTabId tab_id, Optional<SessionHistorySnapshot> history, URL::URL url, bool dirty)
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

void SessionStore::TransientStorage::clear_active_tab(SessionWindowId window_id)
{
    auto window = m_windows.find(window_id);
    if (window == m_windows.end() || window->value.active_tab == 0)
        return;
    window->value.active_tab = 0;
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

void SessionStore::prune_transient_tab_model_snapshots()
{
    HashTable<SessionWindowId> retained;
    m_transient_storage.for_each_window([&](auto window_id, auto const&) { retained.set(window_id); });
    for (auto const& unit : m_transient_storage.closed_units())
        retained.set(unit.session_id);
    for (auto const& pending : m_pending_window_closes) {
        if (!pending.discard)
            retained.set(pending.window_id);
    }
    m_transient_tab_model_snapshots.remove_all_matching([&](auto window_id, auto const&) { return !retained.contains(window_id); });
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
    size_t count = 0;
    for (auto const& unit : m_closed_units) {
        if (unit.kind == kind)
            ++count;
    }
    for (size_t i = 0; count > max_units && i < m_closed_units.size();) {
        if (m_closed_units[i].kind == kind) {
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
    if (history_debug_enabled())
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

ErrorOr<void> SessionStore::PersistedStorage::open_tab(OpenTabWrite const& write)
{
    return database->transaction([&]() -> ErrorOr<void> {
        TRY(database->try_execute_bound_statement(statements.insert_tab, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind("id"sv, write.tab.id));
            TRY(bind("session_id"sv, write.tab.window_id));
            TRY(bind("tab_ordinal"sv, write.tab.tab_ordinal));
            TRY(bind("active_url"sv, persistable_active_url(write.tab.url)));
            TRY(bind("current_used_step_index"sv, write.tab.current_used_step_index));
            return {};
        }));
        return apply_window_metadata(write.window);
    });
}

ErrorOr<void> SessionStore::PersistedStorage::append_tabs_with_model_snapshot(Vector<TabWrite> const& tabs, WindowMetadataWrite const& window, String const& snapshot)
{
    bool profile = bookmark_scale_profile_enabled() && should_emit_bookmark_scale_profile(tabs.size());
    auto transaction_start = profile ? MonotonicTime::now() : MonotonicTime {};
    i64 preimage_validation_microseconds = 0;
    i64 inserts_microseconds = 0;
    i64 metadata_snapshot_microseconds = 0;
    auto result = database->transaction([&]() -> ErrorOr<void> {
        auto preimage_validation_start = profile ? MonotonicTime::now() : MonotonicTime {};
        bool found_open_window = false;
        TRY(database->try_execute_bound_statement(statements.select_snapshot_window, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, window.id); }, [&](Database::ResultRow& row) -> ErrorOr<void> {
            if (TRY(row.read_integer<i64>("kind"sv)) != to_underlying(UnitKind::OpenWindow))
                return Error::from_string_literal("Session window is not open");
            found_open_window = true;
            return {}; }));
        if (!found_open_window)
            return Error::from_string_literal("Session window does not exist");

        if (tabs.size() > window.tabs_in_order.size())
            return Error::from_string_literal("Tab append metadata omits its existing window prefix");
        auto existing_count = window.tabs_in_order.size() - tabs.size();
        HashTable<SessionTabId> expected_existing_ids;
        for (size_t index = 0; index < existing_count; ++index) {
            auto tab_id = window.tabs_in_order[index];
            if (tab_id <= 0 || expected_existing_ids.set(tab_id) != HashSetResult::InsertedNewEntry)
                return Error::from_string_literal("Tab append metadata has duplicate or invalid existing membership");
        }

        // The inserts below already assign final placement. Before writing, prove the database still
        // has exactly the caller's old ordered/pinned prefix; otherwise do not append onto stale rows.
        size_t existing_index = 0;
        TRY(database->try_execute_bound_statement(statements.select_session_tabs, existing_count + 1, [&](auto& bind) -> ErrorOr<void> {
            return bind("session_id"sv, window.id);
        }, [&](Database::ResultRow& row) -> ErrorOr<void> {
            if (existing_index >= existing_count)
                return Error::from_string_literal("Persisted tab append preimage has extra membership");
            auto expected_id = window.tabs_in_order[existing_index];
            auto stored_id = TRY(row.read_integer<i64>("id"sv));
            auto stored_ordinal = TRY(row.read_integer<i64>("tab_ordinal"sv));
            auto stored_pinned = TRY(row.read_bool("pinned"sv));
            if (!expected_existing_ids.remove(expected_id) || stored_id != expected_id || stored_ordinal != index_as_i64(existing_index)
                || stored_pinned != window.pinned_tabs.contains(expected_id))
                return Error::from_string_literal("Persisted tab append preimage changed order, placement, or pin state");
            ++existing_index;
            return {};
        }));
        if (existing_index != existing_count || !expected_existing_ids.is_empty())
            return Error::from_string_literal("Persisted tab append preimage is missing existing membership");

        for (size_t index = 0; index < tabs.size(); ++index) {
            auto const& tab = tabs[index];
            auto expected_ordinal = index_as_i64(existing_count + index);
            auto expected_id = window.tabs_in_order[existing_count + index];
            if (tab.id != expected_id || tab.window_id != window.id || tab.tab_ordinal != expected_ordinal || tab.pinned || window.pinned_tabs.contains(tab.id))
                return Error::from_string_literal("New tab append rows do not match the metadata suffix");
        }
        preimage_validation_microseconds = elapsed_microseconds(preimage_validation_start, profile);

        auto inserts_start = profile ? MonotonicTime::now() : MonotonicTime {};
        for (auto const& tab : tabs) {
            TRY(database->try_execute_bound_statement(statements.insert_tab, [&](auto& bind) -> ErrorOr<void> {
                TRY(bind("id"sv, tab.id));
                TRY(bind("session_id"sv, tab.window_id));
                TRY(bind("tab_ordinal"sv, tab.tab_ordinal));
                TRY(bind("active_url"sv, persistable_active_url(tab.url)));
                TRY(bind("current_used_step_index"sv, tab.current_used_step_index));
                return {};
            }));
        }
        inserts_microseconds = elapsed_microseconds(inserts_start, profile);

        auto metadata_snapshot_start = profile ? MonotonicTime::now() : MonotonicTime {};
        TRY(write_session_metadata(window.id, window.active_tab_index, window.activation_sequence));
        // Preserve apply_window_metadata's behavior: closing windows do not overwrite saved geometry.
        if (window.geometry.has_value())
            TRY(write_session_geometry(window.id, *window.geometry));
        TRY(database->try_execute_bound_statement(statements.update_tab_model_snapshot, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind("snapshot"sv, snapshot));
            TRY(bind("id"sv, window.id));
            return bind("open_window_kind"sv, to_underlying(UnitKind::OpenWindow));
        }));
        metadata_snapshot_microseconds = elapsed_microseconds(metadata_snapshot_start, profile);
        return {};
    });
    if (profile && !result.is_error()) {
        warnln("BOOKMARK_SCALE_PROFILE append_sql tabs={} snapshot_bytes={} preimage_us={} inserts_us={} metadata_snapshot_us={} transaction_commit_us={}",
            tabs.size(), snapshot.bytes_as_string_view().length(), preimage_validation_microseconds, inserts_microseconds,
            metadata_snapshot_microseconds, elapsed_microseconds(transaction_start, profile));
    }
    return result;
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
        auto candidates = TRY(database->prepare_statement("SELECT c.tab_id, c.window_id, t.session_id FROM TabHibernationCandidates c INNER JOIN SessionTabs t ON t.id = c.tab_id WHERE c.phase IN (1, 3);"sv));
        struct CandidateMove {
            SessionTabId tab_id;
            SessionWindowId old_window;
            SessionWindowId new_window;
        };
        Vector<CandidateMove> moved_candidates;
        TRY(database->try_execute_bound_statement(candidates, [](auto&) -> ErrorOr<void> { return {}; }, [&](Database::ResultRow& row) -> ErrorOr<void> {
            auto tab_id = TRY(row.read_integer<i64>("tab_id"sv));
            auto old_window = TRY(row.read_integer<i64>("window_id"sv));
            auto new_window = TRY(row.read_integer<i64>("session_id"sv));
            if (old_window != new_window)
                moved_candidates.append({ tab_id, old_window, new_window });
            return {}; }));
        for (auto const& move : moved_candidates) {
            TRY(database->try_execute_bound_statement(statements.update_candidate_window, [&](auto& bind) -> ErrorOr<void> {
                TRY(bind("new_window_id"sv, move.new_window));
                TRY(bind("tab_id"sv, move.tab_id));
                return bind("old_window_id"sv, move.old_window);
            }));
        }
        return {};
    });
}

ErrorOr<void> SessionStore::PersistedStorage::transfer_tabs_and_save_snapshots(Vector<WindowMetadataWrite> const& writes, Vector<String> const& snapshots)
{
    if (writes.size() != 2 || snapshots.size() != 2)
        return Error::from_string_literal("Window transfer requires exactly two complete window snapshots");
    return database->transaction([&]() -> ErrorOr<void> {
        for (size_t i = 0; i < writes.size(); ++i) {
            bool found_open_window = false;
            TRY(database->try_execute_bound_statement(statements.select_snapshot_window, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, writes[i].id); }, [&](Database::ResultRow& row) -> ErrorOr<void> {
                auto kind = TRY(row.read_integer<i64>("kind"sv));
                if (kind != to_underlying(UnitKind::OpenWindow))
                    return Error::from_string_literal("Window transfer target is not an open session window");
                found_open_window = true;
                return {}; }));
            if (!found_open_window)
                return Error::from_string_literal("Window transfer session window does not exist");
        }
        for (size_t i = 0; i < writes.size(); ++i) {
            TRY(apply_window_metadata(writes[i]));
            TRY(database->try_execute_bound_statement(statements.update_tab_model_snapshot, [&](auto& bind) -> ErrorOr<void> {
                TRY(bind("snapshot"sv, snapshots[i]));
                TRY(bind("id"sv, writes[i].id));
                return bind("open_window_kind"sv, to_underlying(UnitKind::OpenWindow));
            }));
        }
        auto candidates = TRY(database->prepare_statement("SELECT c.tab_id, c.window_id, t.session_id FROM TabHibernationCandidates c INNER JOIN SessionTabs t ON t.id = c.tab_id WHERE c.phase IN (1, 3);"sv));
        struct CandidateMove {
            SessionTabId tab_id;
            SessionWindowId old_window;
            SessionWindowId new_window;
        };
        Vector<CandidateMove> moved_candidates;
        TRY(database->try_execute_bound_statement(candidates, [](auto&) -> ErrorOr<void> { return {}; }, [&](Database::ResultRow& row) -> ErrorOr<void> {
            auto tab_id = TRY(row.read_integer<i64>("tab_id"sv));
            auto old_window = TRY(row.read_integer<i64>("window_id"sv));
            auto new_window = TRY(row.read_integer<i64>("session_id"sv));
            if (old_window != new_window)
                moved_candidates.append({ tab_id, old_window, new_window });
            return {}; }));
        for (auto const& move : moved_candidates) {
            TRY(database->try_execute_bound_statement(statements.update_candidate_window, [&](auto& bind) -> ErrorOr<void> {
                TRY(bind("new_window_id"sv, move.new_window));
                TRY(bind("tab_id"sv, move.tab_id));
                return bind("old_window_id"sv, move.old_window);
            }));
        }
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
        TRY(database->try_execute_bound_statement(statements.delete_hibernation_candidate, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind("tab_id"sv, write.tab.id));
            return bind("window_id"sv, write.tab.window_id);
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
            TRY(database->try_execute_bound_statement(statements.update_candidate_window, [&](auto& bind) -> ErrorOr<void> {
                TRY(bind("new_window_id"sv, write.unit.id));
                TRY(bind("tab_id"sv, member.id));
                return bind("old_window_id"sv, member.window_id);
            }));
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

static ErrorOr<TabModelSnapshot> topology_for_selected_tabs(TabModelSnapshot const&, SessionWindowId, Vector<SessionTabId> const&, Vector<URL::URL> const&);

ErrorOr<SessionStore::RecoveryResult> SessionStore::PersistedStorage::recover_open_windows(RecoveryWrite const& write, IdAllocator& session_id_allocator, IdAllocator& close_sequence_allocator)
{
    RecoveryResult result;
    TRY(database->transaction([&]() -> ErrorOr<void> {
        result.consecutive_unclean_exits = TRY(record_run_start());
        auto policy = result.consecutive_unclean_exits >= UNCLEAN_EXITS_THAT_STOP_LAUNCH_RESTORE ? SessionLaunchPolicy::None : write.policy;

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
                    return bind("closed_window_kind"sv, to_underlying(UnitKind::ClosedWindow));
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
                Vector<SessionTabId> pinned_tab_ids;
                Vector<URL::URL> pinned_tab_urls;
                bool contains_stable_candidate = false;
                for (auto const& tab : pinned_tabs) {
                    pinned_tab_ids.append(tab.id);
                    pinned_tab_urls.append(tab.url);
                    contains_stable_candidate |= TRY(has_stable_hibernation_candidate_for_tab(tab.id));
                }
                if (contains_stable_candidate) {
                    auto source_snapshot_text = TRY(load_tab_model_snapshot(candidate.id));
                    if (!source_snapshot_text.has_value())
                        return Error::from_string_literal("Pinned hibernation candidate has no source topology during startup recovery");
                    auto source_snapshot = TRY(TabModelSnapshot::decode(*source_snapshot_text));
                    auto pinned_snapshot = TRY(topology_for_selected_tabs(source_snapshot, pinned_window_id, pinned_tab_ids, pinned_tab_urls));
                    auto serialized_pinned_snapshot = TRY(pinned_snapshot.encode());
                    bool snapshot_written = false;
                    TRY(database->try_execute_bound_statement(statements.insert_recovered_session_topology, [&](auto& bind) -> ErrorOr<void> {
                        TRY(bind("snapshot"sv, serialized_pinned_snapshot));
                        return bind("id"sv, pinned_window_id);
                    }, [&](Database::ResultRow&) -> ErrorOr<void> { snapshot_written = true; return {}; }));
                    if (!snapshot_written)
                        return Error::from_string_literal("Unable to install pinned candidate topology during startup recovery");
                }
                // Retarget stable candidates before the source Session row can be deleted below;
                // its foreign-key cascade must not retire a candidate whose tab was moved.
                for (auto const& tab : pinned_tabs) {
                    TRY(database->try_execute_bound_statement(statements.update_candidate_window, [&](auto& bind) -> ErrorOr<void> {
                        TRY(bind("new_window_id"sv, pinned_window_id));
                        TRY(bind("tab_id"sv, tab.id));
                        return bind("old_window_id"sv, candidate.id);
                    }));
                }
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

        // Pinned-only restore may move a stable candidate tab into a fresh window. Keep its
        // candidate ownership aligned with the tab's committed SessionTabs placement.
        auto stable_candidate_moves = TRY(database->prepare_statement("SELECT c.tab_id, c.window_id AS old_window_id, t.session_id AS new_window_id FROM TabHibernationCandidates c INNER JOIN SessionTabs t ON t.id = c.tab_id WHERE c.phase IN (1, 3);"sv));
        struct StableCandidateMove {
            SessionTabId tab_id;
            SessionWindowId old_window_id;
            SessionWindowId new_window_id;
        };
        Vector<StableCandidateMove> candidate_moves;
        TRY(database->try_execute_bound_statement(stable_candidate_moves, [](auto&) -> ErrorOr<void> { return {}; }, [&](Database::ResultRow& row) -> ErrorOr<void> {
            auto old_window_id = TRY(row.read_integer<i64>("old_window_id"sv));
            auto new_window_id = TRY(row.read_integer<i64>("new_window_id"sv));
            if (old_window_id != new_window_id)
                TRY(candidate_moves.try_append({ TRY(row.read_integer<i64>("tab_id"sv)), old_window_id, new_window_id }));
            return {};
        }));
        for (auto const& move : candidate_moves) {
            TRY(database->try_execute_bound_statement(statements.update_candidate_window, [&](auto& bind) -> ErrorOr<void> {
                TRY(bind("new_window_id"sv, move.new_window_id));
                TRY(bind("tab_id"sv, move.tab_id));
                return bind("old_window_id"sv, move.old_window_id);
            }));
        }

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

ErrorOr<void> SessionStore::PersistedStorage::save_tab_model_snapshot(SessionWindowId window_id, String const& snapshot)
{
    return database->transaction([&]() -> ErrorOr<void> {
        bool found_open_window = false;
        TRY(database->try_execute_bound_statement(statements.select_snapshot_window, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, window_id); }, [&](Database::ResultRow& row) -> ErrorOr<void> {
            auto kind = TRY(row.read_integer<i64>("kind"sv));
            if (kind != to_underlying(UnitKind::OpenWindow))
                return Error::from_string_literal("Tab model snapshots can only be saved for open windows");
            found_open_window = true;
            return {}; }));
        if (!found_open_window)
            return Error::from_string_literal("Session window does not exist");
        return database->try_execute_bound_statement(statements.update_tab_model_snapshot, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind("snapshot"sv, snapshot));
            TRY(bind("id"sv, window_id));
            return bind("open_window_kind"sv, to_underlying(UnitKind::OpenWindow));
        });
    });
}

static bool is_canonical_hibernation_boot_id(StringView view)
{
    if (view.length() != 36)
        return false;
    for (size_t index = 0; index < view.length(); ++index) {
        if (index == 8 || index == 13 || index == 18 || index == 23) {
            if (view[index] != '-')
                return false;
            continue;
        }
        auto ch = view[index];
        if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f')))
            return false;
    }
    return true;
}

static ErrorOr<void> validate_verified_process_identity(HibernationVerifiedProcessIdentity const& identity)
{
    auto const& birth = identity.birth;
    if (!is_canonical_hibernation_boot_id(birth.boot_id) || birth.pid <= 0 || !AK::is_within_range<pid_t>(birth.pid)
        || birth.start_time_ticks == 0 || !AK::is_within_range<i64>(birth.start_time_ticks)
        || birth.child_id == 0 || !AK::is_within_range<i64>(birth.child_id) || identity.pidfs_inode == 0)
        return Error::from_string_literal("Invalid verified hibernation process identity");
    return {};
}

static ErrorOr<String> serialize_pidfs_inode(u64 inode)
{
    if (inode == 0)
        return Error::from_string_literal("Invalid zero pidfs inode");
    constexpr StringView hex_digits = "0123456789abcdef"sv;
    char bytes[16];
    for (size_t index = 0; index < 16; ++index) {
        bytes[15 - index] = hex_digits[inode & 0xf];
        inode >>= 4;
    }
    return String::from_utf8(StringView { bytes, sizeof(bytes) });
}

static ErrorOr<u64> parse_pidfs_inode(StringView text)
{
    if (text.length() != 16)
        return Error::from_string_literal("Malformed persisted pidfs inode");
    u64 inode = 0;
    for (auto ch : text) {
        u8 nibble;
        if (ch >= '0' && ch <= '9')
            nibble = static_cast<u8>(ch - '0');
        else if (ch >= 'a' && ch <= 'f')
            nibble = static_cast<u8>(ch - 'a' + 10);
        else
            return Error::from_string_literal("Malformed persisted pidfs inode");
        inode = (inode << 4) | nibble;
    }
    if (inode == 0)
        return Error::from_string_literal("Malformed persisted zero pidfs inode");
    return inode;
}

static ErrorOr<void> validate_hibernation_storage_content_identity(HibernationStorageContentIdentity const& identity)
{
    if (identity.revision == 0 || !AK::is_within_range<i64>(identity.revision) || identity.digest.bytes_as_string_view().length() != 64)
        return Error::from_string_literal("Invalid hibernation storage content identity");
    for (auto ch : identity.digest.bytes_as_string_view()) {
        if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f')))
            return Error::from_string_literal("Invalid hibernation storage content digest");
    }
    return {};
}

static ErrorOr<void> validate_hibernation_ticket(HibernationCandidateTicket const& ticket)
{
    if (ticket.window_id <= 0 || ticket.tab_id <= 0 || ticket.source_generation == 0 || ticket.source_generation >= static_cast<u64>(NumericLimits<i64>::max() - 1) || ticket.target_generation != ticket.source_generation + 1 || ticket.operation_nonce == 0
        || ticket.source_page_id <= 0 || !AK::is_within_range<i64>(ticket.source_generation)
        || !AK::is_within_range<i64>(ticket.target_generation) || !AK::is_within_range<i64>(ticket.operation_nonce)
        || validate_verified_process_identity(ticket.source_process).is_error())
        return Error::from_string_literal("Invalid hibernation candidate identity");
    return {};
}

static ErrorOr<void> validate_hibernation_wake_ticket(HibernationWakeTicket const& wake)
{
    TRY(validate_hibernation_ticket(wake.candidate));
    TRY(validate_hibernation_storage_content_identity(wake.content_identity));
    if (wake.wake_nonce == 0 || !AK::is_within_range<i64>(wake.wake_nonce)
        || wake.candidate.target_generation >= static_cast<u64>(NumericLimits<i64>::max())
        || wake.target_generation != wake.candidate.target_generation + 1
        || !AK::is_within_range<i64>(wake.target_generation))
        return Error::from_string_literal("Invalid hibernation wake ticket");
    return {};
}

static ErrorOr<void> bind_hibernation_ticket(auto& bind, HibernationCandidateTicket const& ticket)
{
    TRY(bind("tab_id"sv, ticket.tab_id));
    TRY(bind("window_id"sv, ticket.window_id));
    TRY(bind("source_generation"sv, static_cast<i64>(ticket.source_generation)));
    TRY(bind("target_generation"sv, static_cast<i64>(ticket.target_generation)));
    TRY(bind("operation_nonce"sv, static_cast<i64>(ticket.operation_nonce)));
    TRY(bind("source_boot_id"sv, ticket.source_process.birth.boot_id));
    TRY(bind("source_pid"sv, ticket.source_process.birth.pid));
    TRY(bind("source_start_time_ticks"sv, static_cast<i64>(ticket.source_process.birth.start_time_ticks)));
    TRY(bind("source_child_id"sv, static_cast<i64>(ticket.source_process.birth.child_id)));
    TRY(bind("source_pidfs_inode"sv, TRY(serialize_pidfs_inode(ticket.source_process.pidfs_inode))));
    return bind("source_page_id"sv, ticket.source_page_id);
}

static ErrorOr<void> bind_wake_process(auto& bind, HibernationVerifiedProcessIdentity const& process)
{
    TRY(validate_verified_process_identity(process));
    TRY(bind("wake_boot_id"sv, process.birth.boot_id));
    TRY(bind("wake_pid"sv, process.birth.pid));
    TRY(bind("wake_start_time_ticks"sv, static_cast<i64>(process.birth.start_time_ticks)));
    TRY(bind("wake_child_id"sv, static_cast<i64>(process.birth.child_id)));
    return bind("wake_pidfs_inode"sv, TRY(serialize_pidfs_inode(process.pidfs_inode)));
}

ErrorOr<void> SessionStore::PersistedStorage::commit_hibernation_candidate(TabWrite const& tab, HibernationCandidateTicket const& ticket, String const& expected_source_snapshot, String const& pending_snapshot, SessionHistorySnapshot const& history, SessionStorageSnapshot const& storage, Optional<HibernationCandidateTicket> replacing_live_checkpoint)
{
    TRY(validate_hibernation_ticket(ticket));
    if (storage.payload.is_empty() || storage.payload.size() > SessionStorageSnapshot::maximum_serialized_bytes || storage.digest.is_empty())
        return Error::from_string_literal("Invalid hibernation storage snapshot");
    TRY(StorageJar::create_from_session_storage_snapshot(storage));
    return database->transaction([&]() -> ErrorOr<void> {
        if (replacing_live_checkpoint.has_value()) {
            TRY(validate_hibernation_ticket(*replacing_live_checkpoint));
            if (replacing_live_checkpoint->tab_id != ticket.tab_id)
                return Error::from_string_literal("Replacement checkpoint belongs to another tab");
            bool exact_live_checkpoint = false;
            Optional<HibernationVerifiedProcessIdentity> old_owner_process;
            Optional<i64> old_owner_page_id;
            Optional<i64> old_owner_generation;
            TRY(database->try_execute_bound_statement(statements.select_hibernation_candidate, [&](auto& bind) -> ErrorOr<void> { return bind("tab_id"sv, ticket.tab_id); }, [&](Database::ResultRow& row) -> ErrorOr<void> {
                HibernationCandidateTicket stored;
                stored.window_id = TRY(row.read_integer<i64>("window_id"sv));
                stored.tab_id = TRY(row.read_integer<i64>("tab_id"sv));
                stored.source_generation = static_cast<u64>(TRY(row.read_integer<i64>("source_generation"sv)));
                stored.target_generation = static_cast<u64>(TRY(row.read_integer<i64>("target_generation"sv)));
                stored.operation_nonce = static_cast<u64>(TRY(row.read_integer<i64>("operation_nonce"sv)));
                stored.source_process.birth.boot_id = TRY(row.read_text("source_boot_id"sv, 128));
                stored.source_process.birth.pid = TRY(row.read_integer<i64>("source_pid"sv));
                stored.source_process.birth.start_time_ticks = static_cast<u64>(TRY(row.read_integer<i64>("source_start_time_ticks"sv)));
                stored.source_process.birth.child_id = static_cast<u64>(TRY(row.read_integer<i64>("source_child_id"sv)));
                stored.source_process.pidfs_inode = TRY(parse_pidfs_inode(TRY(row.read_text("source_pidfs_inode"sv, 16))));
                stored.source_page_id = TRY(row.read_integer<i64>("source_page_id"sv));
                exact_live_checkpoint = stored == *replacing_live_checkpoint && TRY(row.read_integer<i64>("phase"sv)) == to_underlying(HibernationCandidatePhase::LiveCheckpoint);
                auto wake_boot_id = TRY(row.read_optional_text("wake_boot_id"sv, 128));
                auto wake_pid = TRY(row.read_optional_integer<i64>("wake_pid"sv));
                auto wake_start_time_ticks = TRY(row.read_optional_integer<i64>("wake_start_time_ticks"sv));
                auto wake_child_id = TRY(row.read_optional_integer<i64>("wake_child_id"sv));
                auto wake_pidfs_inode = TRY(row.read_optional_text("wake_pidfs_inode"sv, 16));
                old_owner_page_id = TRY(row.read_optional_integer<i64>("wake_page_id"sv));
                old_owner_generation = TRY(row.read_optional_integer<i64>("wake_target_generation"sv));
                if (wake_boot_id.has_value() && wake_pid.has_value() && wake_start_time_ticks.has_value() && wake_child_id.has_value() && wake_pidfs_inode.has_value()) {
                    old_owner_process = HibernationVerifiedProcessIdentity {
                        .birth = {
                            .boot_id = wake_boot_id.release_value(),
                            .pid = *wake_pid,
                            .start_time_ticks = static_cast<u64>(*wake_start_time_ticks),
                            .child_id = static_cast<u64>(*wake_child_id),
                        },
                        .pidfs_inode = TRY(parse_pidfs_inode(*wake_pidfs_inode)),
                    };
                }
                return {}; }));
            if (!exact_live_checkpoint || !old_owner_process.has_value() || *old_owner_process != ticket.source_process || old_owner_page_id != ticket.source_page_id || old_owner_generation != static_cast<i64>(ticket.source_generation))
                return Error::from_string_literal("Live checkpoint replacement ticket is stale");
            TRY(database->try_execute_bound_statement(statements.delete_hibernation_candidate, [&](auto& bind) -> ErrorOr<void> {
                TRY(bind("tab_id"sv, ticket.tab_id));
                return bind("window_id"sv, replacing_live_checkpoint->window_id);
            }));
        }
        bool found_tab = false;
        TRY(database->try_execute_bound_statement(statements.select_tab_window, [&](auto& bind) -> ErrorOr<void> { return bind("tab_id"sv, ticket.tab_id); }, [&](Database::ResultRow& row) -> ErrorOr<void> {
            if (TRY(row.read_integer<i64>("session_id"sv)) != ticket.window_id)
                return Error::from_string_literal("Hibernation candidate tab belongs to another window");
            found_tab = true;
            return {}; }));
        if (!found_tab)
            return Error::from_string_literal("Hibernation candidate tab does not exist");
        Optional<String> current_topology;
        TRY(database->try_execute_bound_statement(statements.select_tab_model_snapshot, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, ticket.window_id); }, [&](Database::ResultRow& row) -> ErrorOr<void> {
            current_topology = TRY(row.read_optional_text("tab_model_snapshot"sv, TabModelSnapshot::maximum_serialized_bytes));
            return {}; }));
        if (!current_topology.has_value() || current_topology->bytes_as_string_view() != expected_source_snapshot.bytes_as_string_view())
            return Error::from_string_literal("Persisted source topology changed before candidate commit");
        TRY(apply_tab_row_write(tab));
        TRY(database->try_execute_bound_statement(statements.update_tab_model_snapshot, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind("snapshot"sv, pending_snapshot));
            TRY(bind("id"sv, ticket.window_id));
            return bind("open_window_kind"sv, to_underlying(UnitKind::OpenWindow));
        }));
        TRY(database->try_execute_bound_statement(statements.insert_hibernation_candidate, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind_hibernation_ticket(bind, ticket));
            TRY(bind("storage_revision"sv, 1));
            TRY(bind("storage_payload"sv, storage.payload.bytes()));
            TRY(bind("storage_digest"sv, storage.digest));
            TRY(bind("history_current_used_step_index"sv, index_as_i64(history.current_used_step_index)));
            return bind("pending_window_snapshot"sv, pending_snapshot);
        }));
        TRY(store_session_history_snapshot(*database, statements.snapshot_statements, ticket.tab_id, history, SessionHistorySnapshotNamespace::HibernationCandidate));
        return {};
    });
}

ErrorOr<void> SessionStore::PersistedStorage::finalize_hibernation_release(HibernationCandidateTicket const& ticket, String const& expected_pending_snapshot, String const& final_snapshot)
{
    TRY(validate_hibernation_ticket(ticket));
    return database->transaction([&]() -> ErrorOr<void> {
        bool exact = false;
        TRY(database->try_execute_bound_statement(statements.select_hibernation_candidate, [&](auto& bind) -> ErrorOr<void> { return bind("tab_id"sv, ticket.tab_id); }, [&](Database::ResultRow& row) -> ErrorOr<void> {
            HibernationCandidateRecord stored;
            stored.ticket.window_id = TRY(row.read_integer<i64>("window_id"sv));
            stored.ticket.tab_id = TRY(row.read_integer<i64>("tab_id"sv));
            stored.ticket.source_generation = static_cast<u64>(TRY(row.read_integer<i64>("source_generation"sv)));
            stored.ticket.target_generation = static_cast<u64>(TRY(row.read_integer<i64>("target_generation"sv)));
            stored.ticket.operation_nonce = static_cast<u64>(TRY(row.read_integer<i64>("operation_nonce"sv)));
            stored.ticket.source_process.birth.boot_id = TRY(row.read_text("source_boot_id"sv, 128));
            stored.ticket.source_process.birth.pid = TRY(row.read_integer<i64>("source_pid"sv));
            stored.ticket.source_process.birth.start_time_ticks = static_cast<u64>(TRY(row.read_integer<i64>("source_start_time_ticks"sv)));
            stored.ticket.source_process.birth.child_id = static_cast<u64>(TRY(row.read_integer<i64>("source_child_id"sv)));
            stored.ticket.source_process.pidfs_inode = TRY(parse_pidfs_inode(TRY(row.read_text("source_pidfs_inode"sv, 16))));
            stored.ticket.source_page_id = TRY(row.read_integer<i64>("source_page_id"sv));
            stored.phase = static_cast<HibernationCandidatePhase>(TRY(row.read_integer<i64>("phase"sv)));
            auto pending = TRY(row.read_optional_text("pending_window_snapshot"sv, TabModelSnapshot::maximum_serialized_bytes));
            exact = stored.ticket == ticket && stored.phase == HibernationCandidatePhase::AwaitingRelease && pending.has_value() && pending->bytes_as_string_view() == expected_pending_snapshot.bytes_as_string_view();
            return {}; }));
        if (!exact)
            return Error::from_string_literal("Hibernation release ticket or pending topology is stale");
        Optional<String> current_topology;
        TRY(database->try_execute_bound_statement(statements.select_tab_model_snapshot, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, ticket.window_id); }, [&](Database::ResultRow& row) -> ErrorOr<void> {
            current_topology = TRY(row.read_optional_text("tab_model_snapshot"sv, TabModelSnapshot::maximum_serialized_bytes));
            return {}; }));
        if (!current_topology.has_value() || current_topology->bytes_as_string_view() != expected_pending_snapshot.bytes_as_string_view())
            return Error::from_string_literal("Persisted pending topology changed before release finalization");
        bool changed = false;
        TRY(database->try_execute_bound_statement(statements.update_hibernation_release_finalize, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind_hibernation_ticket(bind, ticket));
            return bind("pending_window_snapshot"sv, expected_pending_snapshot); }, [&](Database::ResultRow&) -> ErrorOr<void> { changed = true; return {}; }));
        if (!changed)
            return Error::from_string_literal("Hibernation release candidate changed during finalization");
        TRY(database->try_execute_bound_statement(statements.update_tab_model_snapshot, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind("snapshot"sv, final_snapshot));
            TRY(bind("id"sv, ticket.window_id));
            return bind("open_window_kind"sv, to_underlying(UnitKind::OpenWindow));
        }));
        return {};
    });
}

ErrorOr<void> SessionStore::PersistedStorage::begin_hibernation_wake(HibernationCandidateTicket const& ticket, HibernationStorageContentIdentity const& content_identity, u64 wake_nonce, u64 target_generation, String const& expected_source_topology, String const& pending_topology)
{
    TRY(validate_hibernation_ticket(ticket));
    TRY(validate_hibernation_storage_content_identity(content_identity));
    if (ticket.target_generation >= static_cast<u64>(NumericLimits<i64>::max()) || wake_nonce == 0 || !AK::is_within_range<i64>(wake_nonce) || target_generation != ticket.target_generation + 1 || !AK::is_within_range<i64>(target_generation))
        return Error::from_string_literal("Invalid hibernation wake identity");
    return database->transaction([&]() -> ErrorOr<void> {
        Optional<String> current_topology;
        TRY(database->try_execute_bound_statement(statements.select_tab_model_snapshot, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, ticket.window_id); }, [&](Database::ResultRow& row) -> ErrorOr<void> {
            current_topology = TRY(row.read_optional_text("tab_model_snapshot"sv, TabModelSnapshot::maximum_serialized_bytes));
            return {}; }));
        if (!current_topology.has_value() || current_topology->bytes_as_string_view() != expected_source_topology.bytes_as_string_view())
            return Error::from_string_literal("Persisted hibernated topology changed before wake");
        bool changed = false;
        TRY(database->try_execute_bound_statement(statements.update_hibernation_begin_wake, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind_hibernation_ticket(bind, ticket));
            TRY(bind("wake_nonce"sv, static_cast<i64>(wake_nonce)));
            TRY(bind("wake_target_generation"sv, static_cast<i64>(target_generation)));
            TRY(bind("storage_revision"sv, static_cast<i64>(content_identity.revision)));
            TRY(bind("storage_digest"sv, content_identity.digest));
            return bind("pending_window_snapshot"sv, pending_topology); }, [&](Database::ResultRow&) -> ErrorOr<void> { changed = true; return {}; }));
        if (!changed)
            return Error::from_string_literal("Only a stable hibernated candidate can begin wake");
        TRY(database->try_execute_bound_statement(statements.update_tab_model_snapshot, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind("snapshot"sv, pending_topology));
            TRY(bind("id"sv, ticket.window_id));
            return bind("open_window_kind"sv, to_underlying(UnitKind::OpenWindow));
        }));
        return {};
    });
}

ErrorOr<void> SessionStore::PersistedStorage::bind_hibernation_wake_process(HibernationWakeTicket const& wake, HibernationVerifiedProcessIdentity const& process, i64 page_id)
{
    TRY(validate_hibernation_wake_ticket(wake));
    if (page_id <= 0)
        return Error::from_string_literal("Invalid browser-owned hibernation wake page identity");
    return database->transaction([&]() -> ErrorOr<void> {
        bool changed = false;
        TRY(database->try_execute_bound_statement(statements.bind_hibernation_wake_process, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind_hibernation_ticket(bind, wake.candidate));
            TRY(bind("wake_nonce"sv, static_cast<i64>(wake.wake_nonce)));
            TRY(bind("wake_target_generation"sv, static_cast<i64>(wake.target_generation)));
            TRY(bind("storage_revision"sv, static_cast<i64>(wake.content_identity.revision)));
            TRY(bind("storage_digest"sv, wake.content_identity.digest));
            TRY(bind_wake_process(bind, process));
            return bind("wake_page_id"sv, page_id); }, [&](Database::ResultRow&) -> ErrorOr<void> { changed = true; return {}; }));
        if (!changed)
            return Error::from_string_literal("Hibernation wake ticket is stale or already bound");
        return {};
    });
}

ErrorOr<void> SessionStore::PersistedStorage::abort_unbound_hibernation_wake(HibernationWakeTicket const& wake)
{
    TRY(validate_hibernation_wake_ticket(wake));
    return database->transaction([&]() -> ErrorOr<void> {
        Optional<String> pending_text;
        TRY(database->try_execute_bound_statement(statements.select_hibernation_candidate, [&](auto& bind) -> ErrorOr<void> { return bind("tab_id"sv, wake.candidate.tab_id); }, [&](Database::ResultRow& row) -> ErrorOr<void> {
            auto const phase = TRY(row.read_integer<i64>("phase"sv));
            auto const content_revision = TRY(row.read_integer<i64>("storage_revision"sv));
            auto const content_digest = TRY(row.read_text("storage_digest"sv, 128));
            auto const nonce = TRY(row.read_optional_integer<i64>("wake_nonce"sv));
            auto const generation = TRY(row.read_optional_integer<i64>("wake_target_generation"sv));
            auto const page = TRY(row.read_optional_integer<i64>("wake_page_id"sv));
            auto const pid = TRY(row.read_optional_integer<i64>("wake_pid"sv));
            if (content_revision <= 0 || static_cast<u64>(content_revision) != wake.content_identity.revision || content_digest != wake.content_identity.digest || phase != to_underlying(HibernationCandidatePhase::PendingWake) || !nonce.has_value() || static_cast<u64>(*nonce) != wake.wake_nonce || !generation.has_value() || static_cast<u64>(*generation) != wake.target_generation || page.has_value() || pid.has_value())
                return Error::from_string_literal("Only the exact unbound hibernation wake can be aborted");
            pending_text = TRY(row.read_optional_text("pending_window_snapshot"sv, TabModelSnapshot::maximum_serialized_bytes));
            return {}; }));
        if (!pending_text.has_value())
            return Error::from_string_literal("Unbound hibernation wake has no pending topology");
        auto restored = TRY(TabModelSnapshot::decode(pending_text->bytes_as_string_view()));
        auto restored_tab = restored.tabs.find_if([&](auto const& entry) { return entry.record.id == wake.candidate.tab_id; });
        if (restored_tab == restored.tabs.end())
            return Error::from_string_literal("Pending wake topology omits its candidate tab");
        restored_tab->record.lifecycle = TabLifecycle::Hibernated;
        restored_tab->record.generation = wake.candidate.target_generation;
        auto restored_text = TRY(restored.encode());
        bool changed = false;
        TRY(database->try_execute_bound_statement(statements.abort_hibernation_wake, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind_hibernation_ticket(bind, wake.candidate));
            TRY(bind("wake_nonce"sv, static_cast<i64>(wake.wake_nonce)));
            TRY(bind("wake_target_generation"sv, static_cast<i64>(wake.target_generation)));
            TRY(bind("storage_revision"sv, static_cast<i64>(wake.content_identity.revision)));
            TRY(bind("storage_digest"sv, wake.content_identity.digest));
            return bind("pending_window_snapshot"sv, *pending_text); }, [&](Database::ResultRow&) -> ErrorOr<void> { changed = true; return {}; }));
        if (!changed)
            return Error::from_string_literal("Bound or stale hibernation wake cannot be aborted as unbound");
        TRY(database->try_execute_bound_statement(statements.update_tab_model_snapshot, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind("snapshot"sv, restored_text));
            TRY(bind("id"sv, wake.candidate.window_id));
            return bind("open_window_kind"sv, to_underlying(UnitKind::OpenWindow));
        }));
        return {};
    });
}

ErrorOr<void> SessionStore::PersistedStorage::finalize_hibernation_wake(HibernationWakeTicket const& wake, HibernationVerifiedProcessIdentity const& process, i64 page_id, String const& expected_pending_snapshot, String const& final_snapshot)
{
    TRY(validate_hibernation_wake_ticket(wake));
    if (page_id <= 0)
        return Error::from_string_literal("Invalid browser-owned hibernation wake page identity");
    return database->transaction([&]() -> ErrorOr<void> {
        bool exact_pending_topology = false;
        TRY(database->try_execute_bound_statement(statements.select_hibernation_candidate, [&](auto& bind) -> ErrorOr<void> { return bind("tab_id"sv, wake.candidate.tab_id); }, [&](Database::ResultRow& row) -> ErrorOr<void> {
            auto const phase = TRY(row.read_integer<i64>("phase"sv));
            auto const content_revision = TRY(row.read_integer<i64>("storage_revision"sv));
            auto const content_digest = TRY(row.read_text("storage_digest"sv, 128));
            auto const nonce = TRY(row.read_optional_integer<i64>("wake_nonce"sv));
            auto const generation = TRY(row.read_optional_integer<i64>("wake_target_generation"sv));
            auto const boot_id = TRY(row.read_optional_text("wake_boot_id"sv, 128));
            auto const pid = TRY(row.read_optional_integer<i64>("wake_pid"sv));
            auto const start = TRY(row.read_optional_integer<i64>("wake_start_time_ticks"sv));
            auto const child = TRY(row.read_optional_integer<i64>("wake_child_id"sv));
            auto const stored_page = TRY(row.read_optional_integer<i64>("wake_page_id"sv));
            auto const stored_inode = TRY(row.read_optional_text("wake_pidfs_inode"sv, 16));
            auto pending = TRY(row.read_optional_text("pending_window_snapshot"sv, TabModelSnapshot::maximum_serialized_bytes));
            exact_pending_topology = phase == to_underlying(HibernationCandidatePhase::PendingWake)
                && content_revision > 0 && static_cast<u64>(content_revision) == wake.content_identity.revision && content_digest == wake.content_identity.digest
                && nonce.has_value() && static_cast<u64>(*nonce) == wake.wake_nonce
                && generation.has_value() && static_cast<u64>(*generation) == wake.target_generation
                && boot_id.has_value() && *boot_id == process.birth.boot_id
                && pid.has_value() && *pid == process.birth.pid
                && start.has_value() && static_cast<u64>(*start) == process.birth.start_time_ticks
                && child.has_value() && static_cast<u64>(*child) == process.birth.child_id
                && stored_inode.has_value() && TRY(parse_pidfs_inode(*stored_inode)) == process.pidfs_inode
                && stored_page.has_value() && *stored_page == page_id
                && pending.has_value() && pending->bytes_as_string_view() == expected_pending_snapshot.bytes_as_string_view();
            return {}; }));
        if (!exact_pending_topology)
            return Error::from_string_literal("Hibernation wake ticket, owner, or pending topology is stale");
        Optional<String> current_topology;
        TRY(database->try_execute_bound_statement(statements.select_tab_model_snapshot, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, wake.candidate.window_id); }, [&](Database::ResultRow& row) -> ErrorOr<void> {
            current_topology = TRY(row.read_optional_text("tab_model_snapshot"sv, TabModelSnapshot::maximum_serialized_bytes));
            return {}; }));
        if (!current_topology.has_value() || current_topology->bytes_as_string_view() != expected_pending_snapshot.bytes_as_string_view())
            return Error::from_string_literal("Persisted pending wake topology changed before finalization");
        bool changed = false;
        TRY(database->try_execute_bound_statement(statements.finalize_hibernation_wake, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind_hibernation_ticket(bind, wake.candidate));
            TRY(bind("wake_nonce"sv, static_cast<i64>(wake.wake_nonce)));
            TRY(bind("wake_target_generation"sv, static_cast<i64>(wake.target_generation)));
            TRY(bind("storage_revision"sv, static_cast<i64>(wake.content_identity.revision)));
            TRY(bind("storage_digest"sv, wake.content_identity.digest));
            TRY(bind_wake_process(bind, process));
            TRY(bind("wake_page_id"sv, page_id));
            return bind("pending_window_snapshot"sv, expected_pending_snapshot); }, [&](Database::ResultRow&) -> ErrorOr<void> { changed = true; return {}; }));
        if (!changed)
            return Error::from_string_literal("Hibernation wake finalization ticket is stale");
        TRY(database->try_execute_bound_statement(statements.update_tab_model_snapshot, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind("snapshot"sv, final_snapshot));
            TRY(bind("id"sv, wake.candidate.window_id));
            return bind("open_window_kind"sv, to_underlying(UnitKind::OpenWindow));
        }));
        TRY(delete_session_history_snapshot(*database, statements.snapshot_statements, wake.candidate.tab_id, SessionHistorySnapshotNamespace::HibernationCandidate));
        return {};
    });
}

ErrorOr<Vector<HibernationCandidateRecord>> SessionStore::PersistedStorage::load_hibernation_candidates_for_reader(Optional<SessionTabId> only_tab_id, Optional<TabModelSnapshot>* current_topology) const
{
    Vector<HibernationCandidateRecord> records;
    auto statement = only_tab_id.has_value() ? statements.select_hibernation_candidate_for_reader : statements.select_hibernation_candidates;
    TRY(database->try_execute_bound_statement(statement, [&](auto& bind) -> ErrorOr<void> {
        if (only_tab_id.has_value())
            return bind("tab_id"sv, *only_tab_id);
        return {};
    }, [&](Database::ResultRow& row) -> ErrorOr<void> {
        HibernationCandidateRecord record;
        record.ticket.tab_id = TRY(row.read_integer<i64>("tab_id"sv));
        record.ticket.window_id = TRY(row.read_integer<i64>("window_id"sv));
        record.ticket.source_generation = static_cast<u64>(TRY(row.read_integer<i64>("source_generation"sv)));
        record.ticket.target_generation = static_cast<u64>(TRY(row.read_integer<i64>("target_generation"sv)));
        record.ticket.operation_nonce = static_cast<u64>(TRY(row.read_integer<i64>("operation_nonce"sv)));
        record.ticket.source_process.birth.boot_id = TRY(row.read_text("source_boot_id"sv, 128));
        record.ticket.source_process.birth.pid = TRY(row.read_integer<i64>("source_pid"sv));
        record.ticket.source_process.birth.start_time_ticks = static_cast<u64>(TRY(row.read_integer<i64>("source_start_time_ticks"sv)));
        record.ticket.source_process.birth.child_id = static_cast<u64>(TRY(row.read_integer<i64>("source_child_id"sv)));
        record.ticket.source_process.pidfs_inode = TRY(parse_pidfs_inode(TRY(row.read_text("source_pidfs_inode"sv, 16))));
        record.ticket.source_page_id = TRY(row.read_integer<i64>("source_page_id"sv));
        auto phase = TRY(row.read_integer<i64>("phase"sv));
        if (phase < 0 || phase > 3)
            return Error::from_string_literal("Invalid hibernation candidate phase");
        record.phase = static_cast<HibernationCandidatePhase>(phase);
        record.session_storage.payload = TRY(row.read_blob("storage_payload"sv, SessionStorageSnapshot::maximum_serialized_bytes));
        record.session_storage.digest = TRY(row.read_text("storage_digest"sv, 128));
        auto storage_revision = TRY(row.read_integer<i64>("storage_revision"sv));
        if (storage_revision <= 0)
            return Error::from_string_literal("Invalid hibernation candidate storage revision");
        record.storage_revision = static_cast<u64>(storage_revision);
        auto current_used_step_index = TRY(row.read_optional_integer<i64>("history_current_used_step_index"sv));
        if (current_used_step_index.has_value()) {
            if (*current_used_step_index < 0 || !AK::is_within_range<size_t>(*current_used_step_index))
                return Error::from_string_literal("Invalid hibernation candidate history index");
            record.history_current_used_step_index = static_cast<size_t>(*current_used_step_index);
        }
        auto wake_nonce = TRY(row.read_optional_integer<i64>("wake_nonce"sv));
        if (wake_nonce.has_value()) record.wake_nonce = static_cast<u64>(*wake_nonce);
        auto wake_generation = TRY(row.read_optional_integer<i64>("wake_target_generation"sv));
        if (wake_generation.has_value()) record.wake_target_generation = static_cast<u64>(*wake_generation);
        auto wake_boot = TRY(row.read_optional_text("wake_boot_id"sv, 128));
        auto wake_pid = TRY(row.read_optional_integer<i64>("wake_pid"sv));
        auto wake_start = TRY(row.read_optional_integer<i64>("wake_start_time_ticks"sv));
        auto wake_child = TRY(row.read_optional_integer<i64>("wake_child_id"sv));
        auto wake_pidfs_inode = TRY(row.read_optional_text("wake_pidfs_inode"sv, 16));
        auto wake_page_id = TRY(row.read_optional_integer<i64>("wake_page_id"sv));
        bool has_any_wake_owner_field = wake_boot.has_value() || wake_pid.has_value() || wake_start.has_value() || wake_child.has_value() || wake_pidfs_inode.has_value() || wake_page_id.has_value();
        bool has_complete_wake_owner = wake_boot.has_value() && wake_pid.has_value() && wake_start.has_value() && wake_child.has_value() && wake_pidfs_inode.has_value() && wake_page_id.has_value();
        if (has_complete_wake_owner && *wake_pid > 0 && *wake_start > 0 && *wake_child > 0 && *wake_page_id > 0) {
            record.wake_process = HibernationVerifiedProcessIdentity {
                .birth = { .boot_id = *wake_boot, .pid = *wake_pid, .start_time_ticks = static_cast<u64>(*wake_start), .child_id = static_cast<u64>(*wake_child) },
                .pidfs_inode = TRY(parse_pidfs_inode(*wake_pidfs_inode)),
            };
            TRY(validate_verified_process_identity(*record.wake_process));
        }
        else if (has_any_wake_owner_field)
            return Error::from_string_literal("Incomplete hibernation wake owner identity");
        record.wake_page_id = wake_page_id;
        TRY(validate_hibernation_ticket(record.ticket));
        TRY(validate_hibernation_storage_content_identity({ .revision = record.storage_revision, .digest = record.session_storage.digest }));

        auto wake_tuple_is_empty = !wake_nonce.has_value() && !wake_generation.has_value() && !has_any_wake_owner_field;
        auto wake_tuple_is_unbound = wake_nonce.has_value() && wake_generation.has_value() && !has_any_wake_owner_field;
        auto wake_tuple_is_bound = wake_nonce.has_value() && wake_generation.has_value() && has_complete_wake_owner && record.wake_process.has_value();
        if (record.phase == HibernationCandidatePhase::AwaitingRelease || record.phase == HibernationCandidatePhase::Hibernated) {
            if (!wake_tuple_is_empty)
                return Error::from_string_literal("Unexpected wake identity on an unclaimed hibernation candidate");
        } else if (record.phase == HibernationCandidatePhase::PendingWake) {
            if ((!wake_tuple_is_unbound && !wake_tuple_is_bound) || *record.wake_nonce == 0 || !AK::is_within_range<i64>(*record.wake_nonce)
                || *record.wake_target_generation != record.ticket.target_generation + 1
                || !AK::is_within_range<i64>(*record.wake_target_generation))
                return Error::from_string_literal("Invalid pending hibernation wake identity");
        } else if (record.phase == HibernationCandidatePhase::LiveCheckpoint) {
            if (!wake_tuple_is_bound || *record.wake_nonce == 0 || !AK::is_within_range<i64>(*record.wake_nonce)
                || *record.wake_target_generation != record.ticket.target_generation + 1
                || !AK::is_within_range<i64>(*record.wake_target_generation))
                return Error::from_string_literal("Invalid live checkpoint owner identity");
        }

        auto current_window_id = TRY(row.read_optional_integer<i64>("current_window_id"sv));
        if (!current_window_id.has_value() || *current_window_id != record.ticket.window_id)
            return Error::from_string_literal("Hibernation candidate no longer matches its tab placement");
        auto current_window_kind = TRY(row.read_optional_integer<i64>("current_window_kind"sv));
        bool phase_allows_closed_window = record.phase == HibernationCandidatePhase::Hibernated || record.phase == HibernationCandidatePhase::LiveCheckpoint;
        if (!current_window_kind.has_value() || (*current_window_kind != to_underlying(UnitKind::OpenWindow) && (!phase_allows_closed_window || *current_window_kind != to_underlying(UnitKind::ClosedWindow))))
            return Error::from_string_literal("Hibernation candidate placement is not valid for its phase");
        auto current_snapshot_text = TRY(row.read_optional_text("current_snapshot"sv, TabModelSnapshot::maximum_serialized_bytes));
        if (!current_snapshot_text.has_value())
            return Error::from_string_literal("Hibernation candidate window has no persisted topology");
        auto current_snapshot = TRY(TabModelSnapshot::decode(*current_snapshot_text));
        if (current_snapshot.window_id != record.ticket.window_id)
            return Error::from_string_literal("Hibernation candidate window topology has a different owner");
        auto current_tab = current_snapshot.tabs.find_if([&](auto const& entry) { return entry.record.id == record.ticket.tab_id; });
        if (current_tab == current_snapshot.tabs.end())
            return Error::from_string_literal("Hibernation candidate tab is missing from its persisted topology");
        auto expected_lifecycle = TabLifecycle::Live;
        auto expected_generation = record.ticket.target_generation;
        if (record.phase == HibernationCandidatePhase::AwaitingRelease) {
            expected_lifecycle = TabLifecycle::Hibernating;
            expected_generation = record.ticket.source_generation;
        } else if (record.phase == HibernationCandidatePhase::Hibernated) {
            expected_lifecycle = TabLifecycle::Hibernated;
        } else if (record.phase == HibernationCandidatePhase::PendingWake) {
            expected_lifecycle = TabLifecycle::Loading;
            expected_generation = *record.wake_target_generation;
        } else {
            expected_generation = *record.wake_target_generation;
        }
        if (current_tab->record.lifecycle != expected_lifecycle || current_tab->record.generation != expected_generation)
            return Error::from_string_literal("Hibernation candidate phase disagrees with its persisted tab generation");
        if (current_topology)
            *current_topology = current_snapshot;
        auto pending_snapshot = TRY(row.read_optional_text("pending_window_snapshot"sv, TabModelSnapshot::maximum_serialized_bytes));
        if (record.phase == HibernationCandidatePhase::AwaitingRelease || record.phase == HibernationCandidatePhase::PendingWake) {
            if (!pending_snapshot.has_value() || pending_snapshot->bytes_as_string_view() != current_snapshot_text->bytes_as_string_view())
                return Error::from_string_literal("Hibernation candidate pending topology is stale");
        } else if (pending_snapshot.has_value()) {
            return Error::from_string_literal("Stable hibernation candidate retains a pending topology");
        }
        TRY(StorageJar::create_from_session_storage_snapshot(record.session_storage));
        records.append(move(record));
        return {}; }));
    for (auto& record : records) {
        if (record.phase == HibernationCandidatePhase::LiveCheckpoint) {
            if (record.history_current_used_step_index.has_value() || record.history.has_value())
                return Error::from_string_literal("Live checkpoint unexpectedly retains candidate history index");
            continue;
        }
        if (!record.history_current_used_step_index.has_value())
            return Error::from_string_literal("Hibernation candidate is missing its captured history index");
        record.history = TRY(load_session_history_snapshot(*database, statements.snapshot_statements, record.ticket.tab_id, *record.history_current_used_step_index, SessionHistorySnapshotNamespace::HibernationCandidate));
    }
    if (only_tab_id.has_value() && records.size() != 1)
        return Error::from_string_literal("Selected hibernation candidate is no longer present");
    return records;
}

ErrorOr<Vector<HibernationCandidateRecord>> SessionStore::PersistedStorage::hibernation_candidates() const
{
    return load_hibernation_candidates_for_reader({}, nullptr);
}

static ErrorOr<void> require_hibernation_process_terminal(HibernationVerifiedProcessIdentity const& identity, MonotonicTime deadline)
{
    auto handle = TRY(HibernationProcessHandle::probe(identity));
    if (!handle.has_value())
        return {};
    if (TRY(handle->is_terminal()))
        return {};

    // This is deliberately the only process-directed action in startup recovery. If signaling or
    // observing the exact pidfd fails, leave the durable candidate untouched and refuse startup.
    TRY(handle->request_forceful_termination());
    auto remaining = deadline - MonotonicTime::now();
    auto remaining_milliseconds = remaining.to_floored_milliseconds();
    auto bounded_wait = static_cast<u32>(max<i64>(0, min<i64>(remaining_milliseconds, NumericLimits<u32>::max())));
    if (!TRY(handle->wait_until_terminal(bounded_wait)))
        return Error::from_string_literal("Timed out waiting for the verified hibernation process to exit");
    return {};
}

static ErrorOr<String> encode_hibernated_topology(TabModelSnapshot const& current, SessionTabId tab_id, u64 generation)
{
    auto updated = current;
    auto tab = updated.tabs.find_if([&](auto const& entry) { return entry.record.id == tab_id; });
    if (tab == updated.tabs.end())
        return Error::from_string_literal("Hibernation recovery tab is missing from its topology");
    tab->record.lifecycle = TabLifecycle::Hibernated;
    tab->record.generation = generation;
    return updated.encode();
}

static ErrorOr<TabModelSnapshot> topology_for_selected_tabs(TabModelSnapshot const& source, SessionWindowId new_window_id, Vector<SessionTabId> const& selected_tabs, Vector<URL::URL> const& selected_urls)
{
    if (new_window_id <= 0 || selected_tabs.is_empty() || selected_tabs.size() > TabModelSnapshot::maximum_nodes || selected_tabs.size() != selected_urls.size())
        return Error::from_string_literal("Invalid selected-tab startup topology");
    HashMap<SessionTabId, size_t> tab_indexes;
    HashTable<SessionTabId> selected;
    for (size_t i = 0; i < source.tabs.size(); ++i)
        tab_indexes.set(source.tabs[i].record.id, i);

    TabModelSnapshot result;
    result.version = source.version;
    result.window_id = new_window_id;
    for (size_t i = 0; i < selected_tabs.size(); ++i) {
        auto tab_id = selected_tabs[i];
        if (tab_id <= 0 || selected.contains(tab_id))
            return Error::from_string_literal("Selected-tab startup topology has duplicate or invalid tabs");
        selected.set(tab_id);
        auto source_index = tab_indexes.get(tab_id);
        if (!source_index.has_value())
            return Error::from_string_literal("Selected tab is absent from its source topology");
        auto record = source.tabs[source_index.value()].record;
        record.window_id = new_window_id;
        record.url = selected_urls[i];
        record.pinned = true;
        record.parent_stack = {};
        result.tabs.append({ move(record) });
        result.root_children.append(ModelItemId::tab(tab_id));
    }

    auto preferred = source.selected_tab.has_value() && selected.contains(source.selected_tab.value()) ? source.selected_tab : Optional<SessionTabId> { selected_tabs[0] };
    auto active = source.active_tab.has_value() && selected.contains(source.active_tab.value()) ? source.active_tab : preferred;
    result.selected_tab = preferred;
    result.active_tab = active;
    TRY(result.encode());
    return result;
}

ErrorOr<void> SessionStore::PersistedStorage::recover_hibernation_candidates()
{
    bool has_invalid_key = false;
    TRY(database->try_execute_bound_statement(statements.select_invalid_hibernation_candidate_key, [](auto&) -> ErrorOr<void> { return {}; }, [&](Database::ResultRow&) -> ErrorOr<void> {
        has_invalid_key = true;
        return {};
    }));
    if (has_invalid_key)
        return Error::from_string_literal("Startup recovery found an invalid hibernation candidate key");

    auto reader = TRY(HibernationCandidateReader::open(database));
    Optional<SessionTabId> cursor;
    for (;;) {
        auto page = TRY(reader->read_page(cursor, 100));
        if (page.candidates.is_empty())
            break;
        // The page validates every key, phase, placement and bounded metadata row before we
        // signal or mutate any process/candidate. Payloads are still loaded one at a time below.
        cursor = page.candidates.last().ticket.tab_id;
        if (!page.next_cursor.has_value())
            break;
    }

    constexpr u32 startup_process_terminal_deadline_milliseconds = 5'000;
    auto process_terminal_deadline = MonotonicTime::now() + AK::Duration::from_milliseconds(startup_process_terminal_deadline_milliseconds);
    i64 after_tab_id = 0;
    for (;;) {
        Optional<SessionTabId> next_tab_id;
        TRY(database->try_execute_bound_statement(statements.select_next_hibernation_candidate_tab, [&](auto& bind) -> ErrorOr<void> {
            return bind("after_tab_id"sv, after_tab_id);
        }, [&](Database::ResultRow& row) -> ErrorOr<void> {
            next_tab_id = TRY(row.read_integer<SessionTabId>("tab_id"sv));
            return {};
        }));
        if (!next_tab_id.has_value())
            return {};
        after_tab_id = *next_tab_id;

        Optional<TabModelSnapshot> topology;
        auto records = TRY(load_hibernation_candidates_for_reader(*next_tab_id, &topology));
        if (records.size() != 1 || !topology.has_value())
            return Error::from_string_literal("Startup recovery could not load the exact hibernation candidate");
        auto& candidate = records[0];

        TRY(require_hibernation_process_terminal(candidate.ticket.source_process, process_terminal_deadline));
        if (candidate.wake_process.has_value())
            TRY(require_hibernation_process_terminal(*candidate.wake_process, process_terminal_deadline));

        if (candidate.phase == HibernationCandidatePhase::Hibernated)
            continue;

        if (candidate.phase == HibernationCandidatePhase::AwaitingRelease) {
            auto final_snapshot = TRY(encode_hibernated_topology(*topology, candidate.ticket.tab_id, candidate.ticket.target_generation));
            TRY(finalize_hibernation_release(candidate.ticket, TRY(topology->encode()), final_snapshot));
            continue;
        }

        if (candidate.phase == HibernationCandidatePhase::PendingWake) {
            TRY(reset_pending_hibernation_candidate(candidate, *topology));
            continue;
        }

        VERIFY(candidate.phase == HibernationCandidatePhase::LiveCheckpoint);
        if (!candidate.wake_process.has_value() || !candidate.wake_page_id.has_value() || !candidate.wake_nonce.has_value() || !candidate.wake_target_generation.has_value())
            return Error::from_string_literal("Live hibernation checkpoint has no exact replacement owner");
        if (candidate.wake_target_generation.value() >= static_cast<u64>(NumericLimits<i64>::max() - 1))
            return Error::from_string_literal("Hibernation recovery generation space is exhausted");

        HibernationCandidateTicket rebased_ticket {
            .window_id = candidate.ticket.window_id,
            .tab_id = candidate.ticket.tab_id,
            .source_generation = candidate.wake_target_generation.value(),
            .target_generation = candidate.wake_target_generation.value() + 1,
            .operation_nonce = candidate.wake_nonce.value(),
            .source_process = *candidate.wake_process,
            .source_page_id = candidate.wake_page_id.value(),
        };
        TRY(validate_hibernation_ticket(rebased_ticket));
        auto final_snapshot = TRY(encode_hibernated_topology(*topology, candidate.ticket.tab_id, rebased_ticket.target_generation));
        auto expected_snapshot = TRY(topology->encode());

        TRY(database->transaction([&]() -> ErrorOr<void> {
            size_t current_used_step_index = 0;
            bool found_tab = false;
            TRY(database->try_execute_bound_statement(statements.select_hibernation_tab_history_index, [&](auto& bind) -> ErrorOr<void> {
                return bind("tab_id"sv, candidate.ticket.tab_id);
            }, [&](Database::ResultRow& row) -> ErrorOr<void> {
                auto index = TRY(row.read_integer<i64>("current_used_step_index"sv));
                if (index < 0 || !AK::is_within_range<size_t>(index))
                    return Error::from_string_literal("Live hibernation history index is invalid");
                current_used_step_index = static_cast<size_t>(index);
                found_tab = true;
                return {};
            }));
            if (!found_tab)
                return Error::from_string_literal("Live hibernation tab disappeared during startup recovery");
            auto current_history = TRY(load_tab_snapshot(candidate.ticket.tab_id, current_used_step_index));

            bool changed = false;
            TRY(database->try_execute_bound_statement(statements.rebase_live_hibernation_checkpoint, [&](auto& bind) -> ErrorOr<void> {
                TRY(bind("new_window_id"sv, rebased_ticket.window_id));
                TRY(bind("new_source_generation"sv, static_cast<i64>(rebased_ticket.source_generation)));
                TRY(bind("new_target_generation"sv, static_cast<i64>(rebased_ticket.target_generation)));
                TRY(bind("new_operation_nonce"sv, static_cast<i64>(rebased_ticket.operation_nonce)));
                TRY(bind("new_source_boot_id"sv, rebased_ticket.source_process.birth.boot_id));
                TRY(bind("new_source_pid"sv, rebased_ticket.source_process.birth.pid));
                TRY(bind("new_source_start_time_ticks"sv, static_cast<i64>(rebased_ticket.source_process.birth.start_time_ticks)));
                TRY(bind("new_source_child_id"sv, static_cast<i64>(rebased_ticket.source_process.birth.child_id)));
                TRY(bind("new_source_page_id"sv, rebased_ticket.source_page_id));
                TRY(bind("new_source_pidfs_inode"sv, TRY(serialize_pidfs_inode(rebased_ticket.source_process.pidfs_inode))));
                TRY(bind("new_history_index"sv, index_as_i64(current_used_step_index)));
                TRY(bind("old_window_id"sv, candidate.ticket.window_id));
                TRY(bind("old_source_generation"sv, static_cast<i64>(candidate.ticket.source_generation)));
                TRY(bind("old_target_generation"sv, static_cast<i64>(candidate.ticket.target_generation)));
                TRY(bind("old_operation_nonce"sv, static_cast<i64>(candidate.ticket.operation_nonce)));
                TRY(bind("old_source_boot_id"sv, candidate.ticket.source_process.birth.boot_id));
                TRY(bind("old_source_pid"sv, candidate.ticket.source_process.birth.pid));
                TRY(bind("old_source_start_time_ticks"sv, static_cast<i64>(candidate.ticket.source_process.birth.start_time_ticks)));
                TRY(bind("old_source_child_id"sv, static_cast<i64>(candidate.ticket.source_process.birth.child_id)));
                TRY(bind("old_source_page_id"sv, candidate.ticket.source_page_id));
                TRY(bind("old_source_pidfs_inode"sv, TRY(serialize_pidfs_inode(candidate.ticket.source_process.pidfs_inode))));
                TRY(bind("storage_revision"sv, static_cast<i64>(candidate.storage_revision)));
                TRY(bind("storage_payload"sv, candidate.session_storage.payload.bytes()));
                TRY(bind("storage_digest"sv, candidate.session_storage.digest));
                TRY(bind("wake_nonce"sv, static_cast<i64>(candidate.wake_nonce.value())));
                TRY(bind("wake_target_generation"sv, static_cast<i64>(candidate.wake_target_generation.value())));
                TRY(bind("wake_boot_id"sv, candidate.wake_process->birth.boot_id));
                TRY(bind("wake_pid"sv, candidate.wake_process->birth.pid));
                TRY(bind("wake_start_time_ticks"sv, static_cast<i64>(candidate.wake_process->birth.start_time_ticks)));
                TRY(bind("wake_child_id"sv, static_cast<i64>(candidate.wake_process->birth.child_id)));
                TRY(bind("wake_page_id"sv, candidate.wake_page_id.value()));
                TRY(bind("wake_pidfs_inode"sv, TRY(serialize_pidfs_inode(candidate.wake_process->pidfs_inode))));
                return bind("tab_id"sv, candidate.ticket.tab_id);
            }, [&](Database::ResultRow&) -> ErrorOr<void> { changed = true; return {}; }));
            if (!changed)
                return Error::from_string_literal("Live hibernation checkpoint changed during startup recovery");

            bool topology_changed = false;
            TRY(database->try_execute_bound_statement(statements.update_session_topology_for_hibernation_recovery, [&](auto& bind) -> ErrorOr<void> {
                TRY(bind("snapshot"sv, final_snapshot));
                TRY(bind("id"sv, candidate.ticket.window_id));
                return bind("expected_snapshot"sv, expected_snapshot);
            }, [&](Database::ResultRow&) -> ErrorOr<void> { topology_changed = true; return {}; }));
            if (!topology_changed)
                return Error::from_string_literal("Live hibernation topology changed during startup recovery");
            TRY(delete_session_history_snapshot(*database, statements.snapshot_statements, candidate.ticket.tab_id, SessionHistorySnapshotNamespace::HibernationCandidate));
            TRY(store_session_history_snapshot(*database, statements.snapshot_statements, candidate.ticket.tab_id, current_history, SessionHistorySnapshotNamespace::HibernationCandidate));
            return {};
        }));
    }

    cursor = {};
    for (;;) {
        auto page = TRY(reader->read_page(cursor, 100));
        for (auto const& candidate : page.candidates) {
            if (candidate.phase != HibernationCandidatePhase::Hibernated)
                return Error::from_string_literal("Startup recovery left a non-stable hibernation candidate");
        }
        if (page.candidates.is_empty() || !page.next_cursor.has_value())
            break;
        cursor = page.next_cursor;
    }
    return {};
}

ErrorOr<void> SessionStore::PersistedStorage::reset_pending_hibernation_candidate(HibernationCandidateRecord const& candidate, TabModelSnapshot const& current_topology)
{
    if (candidate.phase != HibernationCandidatePhase::PendingWake || !candidate.history_current_used_step_index.has_value() || !candidate.wake_nonce.has_value() || !candidate.wake_target_generation.has_value())
        return Error::from_string_literal("Only an exact pending wake can be reset");
    auto final_snapshot = TRY(encode_hibernated_topology(current_topology, candidate.ticket.tab_id, candidate.ticket.target_generation));
    auto expected_snapshot = TRY(current_topology.encode());
    return database->transaction([&]() -> ErrorOr<void> {
        bool changed = false;
        TRY(database->try_execute_bound_statement(statements.reset_pending_hibernation_wake, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind_hibernation_ticket(bind, candidate.ticket));
            TRY(bind("storage_revision"sv, static_cast<i64>(candidate.storage_revision)));
            TRY(bind("storage_payload"sv, candidate.session_storage.payload.bytes()));
            TRY(bind("storage_digest"sv, candidate.session_storage.digest));
            TRY(bind("history_index"sv, index_as_i64(candidate.history_current_used_step_index.value())));
            TRY(bind("expected_snapshot"sv, expected_snapshot));
            TRY(bind("wake_nonce"sv, static_cast<i64>(candidate.wake_nonce.value())));
            TRY(bind("wake_target_generation"sv, static_cast<i64>(candidate.wake_target_generation.value())));
            Optional<String> wake_boot;
            Optional<i64> wake_pid;
            Optional<i64> wake_start;
            Optional<i64> wake_child;
            Optional<i64> wake_page = candidate.wake_page_id;
            Optional<String> wake_inode;
            if (candidate.wake_process.has_value()) {
                wake_boot = candidate.wake_process->birth.boot_id;
                wake_pid = candidate.wake_process->birth.pid;
                wake_start = static_cast<i64>(candidate.wake_process->birth.start_time_ticks);
                wake_child = static_cast<i64>(candidate.wake_process->birth.child_id);
                wake_inode = TRY(serialize_pidfs_inode(candidate.wake_process->pidfs_inode));
            }
            TRY(bind("wake_boot_id"sv, wake_boot));
            TRY(bind("wake_pid"sv, wake_pid));
            TRY(bind("wake_start_time_ticks"sv, wake_start));
            TRY(bind("wake_child_id"sv, wake_child));
            TRY(bind("wake_page_id"sv, wake_page));
            TRY(bind("wake_pidfs_inode"sv, wake_inode));
            return {};
        }, [&](Database::ResultRow&) -> ErrorOr<void> { changed = true; return {}; }));
        if (!changed)
            return Error::from_string_literal("Pending hibernation wake changed during reset");

        bool topology_changed = false;
        TRY(database->try_execute_bound_statement(statements.update_session_topology_for_hibernation_recovery, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind("snapshot"sv, final_snapshot));
            TRY(bind("id"sv, candidate.ticket.window_id));
            return bind("expected_snapshot"sv, expected_snapshot);
        }, [&](Database::ResultRow&) -> ErrorOr<void> { topology_changed = true; return {}; }));
        if (!topology_changed)
            return Error::from_string_literal("Pending hibernation topology changed during reset");
        return {};
    });
}

namespace {

struct CandidateStorageClearMetadata {
    HibernationCandidateTicket ticket;
    HibernationCandidatePhase phase { HibernationCandidatePhase::AwaitingRelease };
    i64 revision { 0 };
    String digest;
    Optional<i64> history_index;
    Optional<i64> wake_nonce;
    Optional<i64> wake_generation;
    Optional<String> wake_boot_id;
    Optional<i64> wake_pid;
    Optional<i64> wake_start_time;
    Optional<i64> wake_child_id;
    Optional<i64> wake_page_id;
    Optional<String> wake_pidfs_inode;
};

static ErrorOr<void> validate_candidate_storage_clear_metadata(CandidateStorageClearMetadata const& metadata)
{
    TRY(validate_hibernation_ticket(metadata.ticket));
    if (metadata.revision <= 0)
        return Error::from_string_literal("Invalid retained session storage revision");
    TRY(validate_hibernation_storage_content_identity({ static_cast<u64>(metadata.revision), metadata.digest }));

    bool has_any_wake_owner = metadata.wake_boot_id.has_value() || metadata.wake_pid.has_value() || metadata.wake_start_time.has_value() || metadata.wake_child_id.has_value() || metadata.wake_page_id.has_value() || metadata.wake_pidfs_inode.has_value();
    bool has_complete_wake_owner = metadata.wake_boot_id.has_value() && metadata.wake_pid.has_value() && metadata.wake_start_time.has_value() && metadata.wake_child_id.has_value() && metadata.wake_page_id.has_value() && metadata.wake_pidfs_inode.has_value();
    if (has_any_wake_owner != has_complete_wake_owner)
        return Error::from_string_literal("Incomplete retained session storage wake owner");

    Optional<HibernationVerifiedProcessIdentity> wake_process;
    if (has_complete_wake_owner) {
        if (*metadata.wake_pid <= 0 || *metadata.wake_start_time <= 0 || *metadata.wake_child_id <= 0 || *metadata.wake_page_id <= 0)
            return Error::from_string_literal("Invalid retained session storage wake owner");
        auto inode = TRY(parse_pidfs_inode(*metadata.wake_pidfs_inode));
        wake_process = HibernationVerifiedProcessIdentity {
            .birth = { .boot_id = *metadata.wake_boot_id, .pid = *metadata.wake_pid, .start_time_ticks = static_cast<u64>(*metadata.wake_start_time), .child_id = static_cast<u64>(*metadata.wake_child_id) },
            .pidfs_inode = inode,
        };
        TRY(validate_verified_process_identity(*wake_process));
    }

    auto wake_tuple_empty = !metadata.wake_nonce.has_value() && !metadata.wake_generation.has_value() && !has_any_wake_owner;
    auto wake_tuple_unbound = metadata.wake_nonce.has_value() && metadata.wake_generation.has_value() && !has_any_wake_owner;
    auto wake_tuple_bound = metadata.wake_nonce.has_value() && metadata.wake_generation.has_value() && has_complete_wake_owner;
    if (metadata.phase == HibernationCandidatePhase::AwaitingRelease || metadata.phase == HibernationCandidatePhase::Hibernated) {
        if (!wake_tuple_empty)
            return Error::from_string_literal("Unexpected wake identity in retained session storage candidate");
    } else {
        if ((!wake_tuple_unbound && !wake_tuple_bound) || !metadata.wake_nonce.has_value() || !metadata.wake_generation.has_value()
            || *metadata.wake_nonce <= 0 || !AK::is_within_range<u64>(*metadata.wake_nonce)
            || *metadata.wake_generation != static_cast<i64>(metadata.ticket.target_generation + 1))
            return Error::from_string_literal("Invalid retained session storage wake identity");
        if (metadata.phase == HibernationCandidatePhase::LiveCheckpoint && !wake_tuple_bound)
            return Error::from_string_literal("Live retained session storage checkpoint has no owner");
    }

    if (metadata.phase == HibernationCandidatePhase::LiveCheckpoint) {
        if (metadata.history_index.has_value())
            return Error::from_string_literal("Live retained session storage checkpoint has a history index");
    } else if (!metadata.history_index.has_value() || *metadata.history_index < 0)
        return Error::from_string_literal("Retained session storage candidate has an invalid history index");
    return {};
}

}

ErrorOr<size_t> SessionStore::PersistedStorage::clear_hibernation_candidate_storage_internal(Optional<UnixDateTime> since, Optional<SessionTabId> selected_tab, String const* selected_key, Utf16String const* selected_item_key)
{
    if (selected_tab.has_value() && *selected_tab <= 0)
        return Error::from_string_literal("Retained session storage tab ID must be positive");
    if (selected_key && (selected_key->is_empty() || selected_key->bytes().size() > 16 * 1024))
        return Error::from_string_literal("Retained session storage key must be nonempty and at most 16 KiB");
    if (selected_item_key && selected_item_key->utf16_view().length_in_code_units() > SessionStorageSnapshot::maximum_serialized_bytes / sizeof(u16))
        return Error::from_string_literal("Retained session storage item key exceeds the supported size limit");
    if (selected_item_key && (!selected_tab.has_value() || !selected_key))
        return Error::from_string_literal("Retained session storage item deletion requires an exact tab and storage key");

    size_t changed_count = 0;
    TRY(database->transaction([&]() -> ErrorOr<void> {
        constexpr size_t page_size = 100;
        i64 after_tab_id = 0;
        bool first_page = true;
        bool finished = false;
        while (!finished) {
            Vector<CandidateStorageClearMetadata> page;
            TRY(page.try_ensure_capacity(page_size));
            TRY(database->try_execute_bound_statement(statements.select_hibernation_candidate_storage_clear_page, [&](auto& bind) -> ErrorOr<void> {
                TRY(bind("first_page"sv, first_page));
                TRY(bind("after_tab_id"sv, after_tab_id));
                TRY(bind("selected_tab_id"sv, selected_tab.value_or(0)));
                return bind("limit"sv, static_cast<i64>(page_size));
            }, [&](Database::ResultRow& row) -> ErrorOr<void> {
                CandidateStorageClearMetadata metadata;
                metadata.ticket.tab_id = TRY(row.read_integer<i64>("tab_id"sv));
                metadata.ticket.window_id = TRY(row.read_integer<i64>("window_id"sv));
                metadata.ticket.source_generation = static_cast<u64>(TRY(row.read_integer<i64>("source_generation"sv)));
                metadata.ticket.target_generation = static_cast<u64>(TRY(row.read_integer<i64>("target_generation"sv)));
                metadata.ticket.operation_nonce = static_cast<u64>(TRY(row.read_integer<i64>("operation_nonce"sv)));
                metadata.ticket.source_process.birth.boot_id = TRY(row.read_text("source_boot_id"sv, 128));
                metadata.ticket.source_process.birth.pid = TRY(row.read_integer<i64>("source_pid"sv));
                metadata.ticket.source_process.birth.start_time_ticks = static_cast<u64>(TRY(row.read_integer<i64>("source_start_time_ticks"sv)));
                metadata.ticket.source_process.birth.child_id = static_cast<u64>(TRY(row.read_integer<i64>("source_child_id"sv)));
                metadata.ticket.source_process.pidfs_inode = TRY(parse_pidfs_inode(TRY(row.read_text("source_pidfs_inode"sv, 16))));
                metadata.ticket.source_page_id = TRY(row.read_integer<i64>("source_page_id"sv));
                auto phase = TRY(row.read_integer<i64>("phase"sv));
                if (phase < 0 || phase > 3)
                    return Error::from_string_literal("Invalid retained session storage candidate phase");
                metadata.phase = static_cast<HibernationCandidatePhase>(phase);
                metadata.revision = TRY(row.read_integer<i64>("storage_revision"sv));
                metadata.digest = TRY(row.read_text("storage_digest"sv, 64));
                metadata.history_index = TRY(row.read_optional_integer<i64>("history_current_used_step_index"sv));
                metadata.wake_nonce = TRY(row.read_optional_integer<i64>("wake_nonce"sv));
                metadata.wake_generation = TRY(row.read_optional_integer<i64>("wake_target_generation"sv));
                metadata.wake_boot_id = TRY(row.read_optional_text("wake_boot_id"sv, 128));
                metadata.wake_pid = TRY(row.read_optional_integer<i64>("wake_pid"sv));
                metadata.wake_start_time = TRY(row.read_optional_integer<i64>("wake_start_time_ticks"sv));
                metadata.wake_child_id = TRY(row.read_optional_integer<i64>("wake_child_id"sv));
                metadata.wake_page_id = TRY(row.read_optional_integer<i64>("wake_page_id"sv));
                metadata.wake_pidfs_inode = TRY(row.read_optional_text("wake_pidfs_inode"sv, 16));
                TRY(validate_candidate_storage_clear_metadata(metadata));

                if (TRY(row.read_text("payload_type"sv, 16)) != "blob"sv)
                    return Error::from_string_literal("Invalid retained session storage payload type");
                auto payload_bytes = TRY(row.read_integer<i64>("payload_bytes"sv));
                if (payload_bytes <= 0 || static_cast<u64>(payload_bytes) > SessionStorageSnapshot::maximum_serialized_bytes)
                    return Error::from_string_literal("Invalid retained session storage payload size");
                if (TRY(row.read_optional_integer<i64>("current_window_id"sv)).value_or(0) != metadata.ticket.window_id
                    || TRY(row.read_optional_integer<i64>("current_window_kind"sv)).value_or(-1) != to_underlying(SessionStore::UnitKind::OpenWindow))
                    return Error::from_string_literal("Retained session storage candidate has no matching open tab owner");
                if (TRY(row.read_text("current_topology_type"sv, 16)) != "text"sv)
                    return Error::from_string_literal("Retained session storage candidate has no current window snapshot");
                auto topology_bytes = TRY(row.read_optional_integer<i64>("current_topology_bytes"sv));
                if (!topology_bytes.has_value() || *topology_bytes <= 0 || static_cast<u64>(*topology_bytes) > TabModelSnapshot::maximum_serialized_bytes)
                    return Error::from_string_literal("Invalid retained session storage window snapshot size");
                auto pending_type = TRY(row.read_optional_text("pending_topology_type"sv, 16));
                auto pending_bytes = TRY(row.read_optional_integer<i64>("pending_topology_bytes"sv));
                auto pending_matches = TRY(row.read_integer<i64>("pending_matches_current"sv)) != 0;
                if (metadata.phase == HibernationCandidatePhase::AwaitingRelease || metadata.phase == HibernationCandidatePhase::PendingWake) {
                    if (!pending_type.has_value() || *pending_type != "text"sv || !pending_bytes.has_value() || *pending_bytes <= 0 || static_cast<u64>(*pending_bytes) > TabModelSnapshot::maximum_serialized_bytes || !pending_matches)
                        return Error::from_string_literal("Retained session storage pending window snapshot is stale");
                } else if (!pending_type.has_value() || *pending_type != "null"sv || pending_bytes.has_value())
                    return Error::from_string_literal("Stable retained session storage candidate has a pending window snapshot");

                TRY(page.try_append(move(metadata)));
                return {};
            }));
            if (page.is_empty())
                break;
            first_page = false;
            after_tab_id = page.last().ticket.tab_id;
            finished = page.size() < page_size || selected_tab.has_value();

            for (auto const& metadata : page) {
                i64 payload_size = 0;
                String persisted_digest;
                TRY(database->try_execute_bound_statement(statements.select_hibernation_candidate_storage_payload_metadata, [&](auto& bind) -> ErrorOr<void> { return bind("tab_id"sv, metadata.ticket.tab_id); }, [&](Database::ResultRow& row) -> ErrorOr<void> {
                    if (TRY(row.read_text("payload_type"sv, 16)) != "blob"sv)
                        return Error::from_string_literal("Invalid retained session storage payload type");
                    payload_size = TRY(row.read_integer<i64>("payload_bytes"sv));
                    if (payload_size <= 0 || static_cast<u64>(payload_size) > SessionStorageSnapshot::maximum_serialized_bytes)
                        return Error::from_string_literal("Invalid retained session storage payload size");
                    persisted_digest = TRY(row.read_text("storage_digest"sv, 64));
                    return {};
                }));
                if (payload_size == 0)
                    return Error::from_string_literal("Retained session storage candidate disappeared");

                SessionStorageSnapshot old_snapshot;
                TRY(database->try_execute_bound_statement(statements.select_hibernation_candidate_storage_payload, [&](auto& bind) -> ErrorOr<void> { return bind("tab_id"sv, metadata.ticket.tab_id); }, [&](Database::ResultRow& row) -> ErrorOr<void> {
                    old_snapshot.payload = TRY(row.read_blob("storage_payload"sv, SessionStorageSnapshot::maximum_serialized_bytes));
                    return {};
                }));
                old_snapshot.digest = move(persisted_digest);
                if (old_snapshot.digest != metadata.digest)
                    return Error::from_string_literal("Retained session storage metadata changed during clear");
                auto jar = TRY(StorageJar::create_from_session_storage_snapshot(old_snapshot));
                if (since.has_value())
                    jar->remove_items_accessed_since(*since);
                else if (selected_item_key)
                    jar->remove_item(StorageEndpointType::SessionStorage, *selected_key, *selected_item_key);
                else
                    jar->clear_storage_key(StorageEndpointType::SessionStorage, *selected_key);
                auto replacement = TRY(jar->snapshot_session_storage());
                if (replacement.digest == old_snapshot.digest && replacement.payload.bytes() == old_snapshot.payload.bytes())
                    continue;
                if (metadata.revision == NumericLimits<i64>::max())
                    return Error::from_string_literal("Retained session storage revision is exhausted");
                auto wake_nonce = metadata.wake_nonce;
                auto wake_generation = metadata.wake_generation;
                auto wake_pid = metadata.wake_pid;
                auto wake_start = metadata.wake_start_time;
                auto wake_child = metadata.wake_child_id;
                auto wake_page = metadata.wake_page_id;
                auto wake_boot = metadata.wake_boot_id;
                auto wake_inode = metadata.wake_pidfs_inode;
                bool updated = false;
                TRY(database->try_execute_bound_statement(statements.update_hibernation_candidate_storage, [&](auto& bind) -> ErrorOr<void> {
                    TRY(bind("new_revision"sv, metadata.revision + 1));
                    TRY(bind("new_payload"sv, replacement.payload.bytes()));
                    TRY(bind("new_digest"sv, replacement.digest));
                    TRY(bind("tab_id"sv, metadata.ticket.tab_id));
                    TRY(bind("window_id"sv, metadata.ticket.window_id));
                    TRY(bind("source_generation"sv, static_cast<i64>(metadata.ticket.source_generation)));
                    TRY(bind("target_generation"sv, static_cast<i64>(metadata.ticket.target_generation)));
                    TRY(bind("operation_nonce"sv, static_cast<i64>(metadata.ticket.operation_nonce)));
                    TRY(bind("source_boot_id"sv, metadata.ticket.source_process.birth.boot_id));
                    TRY(bind("source_pid"sv, metadata.ticket.source_process.birth.pid));
                    TRY(bind("source_start_time_ticks"sv, static_cast<i64>(metadata.ticket.source_process.birth.start_time_ticks)));
                    TRY(bind("source_child_id"sv, static_cast<i64>(metadata.ticket.source_process.birth.child_id)));
                    TRY(bind("source_page_id"sv, metadata.ticket.source_page_id));
                    TRY(bind("source_pidfs_inode"sv, TRY(serialize_pidfs_inode(metadata.ticket.source_process.pidfs_inode))));
                    TRY(bind("phase"sv, to_underlying(metadata.phase)));
                    TRY(bind("old_revision"sv, metadata.revision));
                    TRY(bind("old_payload"sv, old_snapshot.payload.bytes()));
                    TRY(bind("old_digest"sv, metadata.digest));
                    TRY(bind("wake_nonce"sv, wake_nonce));
                    TRY(bind("wake_target_generation"sv, wake_generation));
                    TRY(bind("wake_boot_id"sv, wake_boot));
                    TRY(bind("wake_pid"sv, wake_pid));
                    TRY(bind("wake_start_time_ticks"sv, wake_start));
                    TRY(bind("wake_child_id"sv, wake_child));
                    TRY(bind("wake_page_id"sv, wake_page));
                    TRY(bind("wake_pidfs_inode"sv, wake_inode));
                    return {};
                }, [&](Database::ResultRow&) -> ErrorOr<void> { updated = true; return {}; }));
                if (!updated)
                    return Error::from_string_literal("Retained session storage changed during clear");
                ++changed_count;
            }
        }
        return {};
    }));
    return changed_count;
}

ErrorOr<size_t> SessionStore::PersistedStorage::clear_hibernation_candidate_storage_since(UnixDateTime since)
{
    return clear_hibernation_candidate_storage_internal(since, {}, nullptr);
}

ErrorOr<size_t> SessionStore::PersistedStorage::clear_hibernation_candidate_storage_key(SessionTabId tab_id, String const& storage_key)
{
    return clear_hibernation_candidate_storage_internal({}, tab_id, &storage_key);
}

ErrorOr<size_t> SessionStore::PersistedStorage::remove_hibernation_candidate_storage_item(SessionTabId tab_id, String const& storage_key, Utf16String const& item_key)
{
    return clear_hibernation_candidate_storage_internal({}, tab_id, &storage_key, &item_key);
}

SessionStore::HibernationCandidateReader::HibernationCandidateReader(NonnullRefPtr<Database::Database> database, PersistedStorage persisted_storage, Database::StatementID page_statement)
    : m_database(move(database))
    , m_persisted_storage(move(persisted_storage))
    , m_page_statement(page_statement)
{
}

ErrorOr<NonnullOwnPtr<SessionStore::HibernationCandidateReader>> SessionStore::HibernationCandidateReader::open(NonnullRefPtr<Database::Database> database)
{
    if (database->options().foreign_keys != Database::Database::ForeignKeys::Yes)
        return Error::from_string_literal("Hibernation candidate reader requires foreign keys enabled");
    auto version = TRY(database->schema_version("Sessions"sv));
    if (version.value_or(0) != SESSIONS_SCHEMA_VERIFIED_HIBERNATION_CANDIDATE_VERSION)
        return Error::from_string_literal("Hibernation candidate reader requires the exact verified Sessions schema version");

    TRY(validate_pending_release_schema(*database, true));
    auto malformed_key_statement = TRY(database->prepare_statement("SELECT 1 FROM TabHibernationCandidates WHERE tab_id <= 0 LIMIT 1;"sv));
    bool has_nonpositive_candidate_key = false;
    TRY(database->try_execute_statement(malformed_key_statement, [&](auto) -> ErrorOr<void> {
        has_nonpositive_candidate_key = true;
        return {};
    }));
    if (has_nonpositive_candidate_key)
        return Error::from_string_literal("Hibernation candidate database contains a nonpositive tab key");
    auto foreign_key_check = TRY(database->prepare_statement("PRAGMA foreign_key_check;"sv));
    bool has_foreign_key_error = false;
    TRY(database->try_execute_statement(foreign_key_check, [&](auto) -> ErrorOr<void> {
        has_foreign_key_error = true;
        return {};
    }));
    if (has_foreign_key_error)
        return Error::from_string_literal("Hibernation candidate database has foreign key violations");

    auto persisted_storage = TRY(PersistedStorage::create(*database));
    auto page_statement = TRY(database->prepare_statement("SELECT c.tab_id, c.window_id, c.source_generation, c.target_generation, c.operation_nonce, c.source_boot_id, c.source_pid, c.source_start_time_ticks, c.source_child_id, c.source_page_id, c.source_pidfs_inode, c.phase, c.storage_revision, c.storage_digest, typeof(c.storage_payload) AS payload_type, length(c.storage_payload) AS payload_bytes, c.history_current_used_step_index, c.wake_nonce, c.wake_target_generation, c.wake_boot_id, c.wake_pid, c.wake_start_time_ticks, c.wake_child_id, c.wake_page_id, c.wake_pidfs_inode, t.session_id AS current_window_id, s.kind AS current_window_kind, typeof(s.tab_model_snapshot) AS current_topology_type, length(CAST(s.tab_model_snapshot AS BLOB)) AS current_topology_bytes, typeof(c.pending_window_snapshot) AS pending_topology_type, length(CAST(c.pending_window_snapshot AS BLOB)) AS pending_topology_bytes, c.pending_window_snapshot IS s.tab_model_snapshot AS pending_matches_current FROM TabHibernationCandidates c LEFT JOIN SessionTabs t ON t.id = c.tab_id LEFT JOIN Sessions s ON s.id = c.window_id WHERE c.tab_id > :after_tab_id ORDER BY c.tab_id LIMIT :limit;"sv));
    return adopt_own(*new HibernationCandidateReader(move(database), move(persisted_storage), page_statement));
}

ErrorOr<HibernationCandidatePage> SessionStore::HibernationCandidateReader::read_page(Optional<SessionTabId> after_tab_id, size_t limit) const
{
    constexpr size_t maximum_page_size = 100;
    if (limit == 0 || limit > maximum_page_size)
        return Error::from_string_literal("Hibernation candidate page size must be between 1 and 100");
    if (after_tab_id.has_value() && *after_tab_id <= 0)
        return Error::from_string_literal("Hibernation candidate cursor must be positive");

    HibernationCandidatePage page;
    auto max_rows = limit + 1;
    TRY(page.candidates.try_ensure_capacity(limit));
    TRY(m_database->try_execute_bound_statement(m_page_statement, [&](auto& bind) -> ErrorOr<void> {
        TRY(bind("after_tab_id"sv, after_tab_id.value_or(0)));
        return bind("limit"sv, static_cast<i64>(max_rows));
    }, [&](Database::ResultRow& row) -> ErrorOr<void> {
        if (page.candidates.size() == max_rows)
            return Error::from_string_literal("Hibernation candidate page exceeded its bounded row count");
        HibernationCandidateSummary summary;
        auto& ticket = summary.ticket;
        ticket.tab_id = TRY(row.read_integer<i64>("tab_id"sv));
        ticket.window_id = TRY(row.read_integer<i64>("window_id"sv));
        ticket.source_generation = static_cast<u64>(TRY(row.read_integer<i64>("source_generation"sv)));
        ticket.target_generation = static_cast<u64>(TRY(row.read_integer<i64>("target_generation"sv)));
        ticket.operation_nonce = static_cast<u64>(TRY(row.read_integer<i64>("operation_nonce"sv)));
        ticket.source_process.birth.boot_id = TRY(row.read_text("source_boot_id"sv, 128));
        ticket.source_process.birth.pid = TRY(row.read_integer<i64>("source_pid"sv));
        ticket.source_process.birth.start_time_ticks = static_cast<u64>(TRY(row.read_integer<i64>("source_start_time_ticks"sv)));
        ticket.source_process.birth.child_id = static_cast<u64>(TRY(row.read_integer<i64>("source_child_id"sv)));
        ticket.source_process.pidfs_inode = TRY(parse_pidfs_inode(TRY(row.read_text("source_pidfs_inode"sv, 16))));
        ticket.source_page_id = TRY(row.read_integer<i64>("source_page_id"sv));
        TRY(validate_hibernation_ticket(ticket));

        auto phase = TRY(row.read_integer<i64>("phase"sv));
        if (phase < 0 || phase > 3)
            return Error::from_string_literal("Invalid hibernation candidate phase");
        summary.phase = static_cast<HibernationCandidatePhase>(phase);
        auto revision = TRY(row.read_integer<i64>("storage_revision"sv));
        auto digest = TRY(row.read_text("storage_digest"sv, 64));
        if (revision <= 0)
            return Error::from_string_literal("Invalid hibernation candidate storage revision");
        summary.content_identity = { .revision = static_cast<u64>(revision), .digest = move(digest) };
        TRY(validate_hibernation_storage_content_identity(summary.content_identity));
        summary.storage_payload_storage_class = TRY(row.read_text("payload_type"sv, 16));
        auto payload_bytes = TRY(row.read_integer<i64>("payload_bytes"sv));
        if (summary.storage_payload_storage_class != "blob"sv || payload_bytes <= 0 || static_cast<u64>(payload_bytes) > SessionStorageSnapshot::maximum_serialized_bytes)
            return Error::from_string_literal("Invalid hibernation candidate storage payload metadata");
        summary.storage_payload_bytes = static_cast<size_t>(payload_bytes);

        auto history_index = TRY(row.read_optional_integer<i64>("history_current_used_step_index"sv));
        if (history_index.has_value()) {
            if (*history_index < 0 || !AK::is_within_range<size_t>(*history_index))
                return Error::from_string_literal("Invalid hibernation candidate history index");
            summary.history_current_used_step_index = static_cast<size_t>(*history_index);
        }

        summary.wake_nonce = TRY(row.read_optional_integer<u64>("wake_nonce"sv));
        summary.wake_target_generation = TRY(row.read_optional_integer<u64>("wake_target_generation"sv));
        auto wake_boot = TRY(row.read_optional_text("wake_boot_id"sv, 128));
        auto wake_pid = TRY(row.read_optional_integer<i64>("wake_pid"sv));
        auto wake_start = TRY(row.read_optional_integer<u64>("wake_start_time_ticks"sv));
        auto wake_child = TRY(row.read_optional_integer<u64>("wake_child_id"sv));
        summary.wake_page_id = TRY(row.read_optional_integer<i64>("wake_page_id"sv));
        auto wake_inode = TRY(row.read_optional_text("wake_pidfs_inode"sv, 16));
        auto has_any_wake_owner = wake_boot.has_value() || wake_pid.has_value() || wake_start.has_value() || wake_child.has_value() || summary.wake_page_id.has_value() || wake_inode.has_value();
        auto has_full_wake_owner = wake_boot.has_value() && wake_pid.has_value() && wake_start.has_value() && wake_child.has_value() && summary.wake_page_id.has_value() && wake_inode.has_value();
        if (has_full_wake_owner) {
            if (*wake_pid <= 0 || *wake_child == 0 || *summary.wake_page_id <= 0)
                return Error::from_string_literal("Invalid hibernation wake process identity");
            summary.wake_process = HibernationVerifiedProcessIdentity {
                .birth = { .boot_id = *wake_boot, .pid = *wake_pid, .start_time_ticks = *wake_start, .child_id = *wake_child },
                .pidfs_inode = TRY(parse_pidfs_inode(*wake_inode)),
            };
            TRY(validate_verified_process_identity(*summary.wake_process));
        } else if (has_any_wake_owner) {
            return Error::from_string_literal("Incomplete hibernation wake owner identity");
        }
        auto wake_tuple_empty = !summary.wake_nonce.has_value() && !summary.wake_target_generation.has_value() && !has_any_wake_owner;
        auto wake_tuple_unbound = summary.wake_nonce.has_value() && summary.wake_target_generation.has_value() && !has_any_wake_owner;
        auto wake_tuple_bound = summary.wake_nonce.has_value() && summary.wake_target_generation.has_value() && has_full_wake_owner;
        if (summary.phase == HibernationCandidatePhase::AwaitingRelease || summary.phase == HibernationCandidatePhase::Hibernated) {
            if (!wake_tuple_empty)
                return Error::from_string_literal("Unexpected wake identity on unclaimed hibernation candidate");
        } else if (summary.phase == HibernationCandidatePhase::PendingWake) {
            if ((!wake_tuple_unbound && !wake_tuple_bound) || *summary.wake_nonce == 0 || !AK::is_within_range<i64>(*summary.wake_nonce)
                || *summary.wake_target_generation != ticket.target_generation + 1 || !AK::is_within_range<i64>(*summary.wake_target_generation))
                return Error::from_string_literal("Invalid pending hibernation wake identity");
        } else if (!wake_tuple_bound || *summary.wake_nonce == 0 || !AK::is_within_range<i64>(*summary.wake_nonce)
            || *summary.wake_target_generation != ticket.target_generation + 1 || !AK::is_within_range<i64>(*summary.wake_target_generation)) {
            return Error::from_string_literal("Invalid live checkpoint wake identity");
        }
        if (summary.phase == HibernationCandidatePhase::LiveCheckpoint ? summary.history_current_used_step_index.has_value() : !summary.history_current_used_step_index.has_value())
            return Error::from_string_literal("Hibernation candidate history index disagrees with its phase");

        summary.current_tab_window_id = TRY(row.read_optional_integer<i64>("current_window_id"sv));
        summary.current_window_kind = TRY(row.read_optional_integer<i64>("current_window_kind"sv));
        bool phase_allows_closed_window = summary.phase == HibernationCandidatePhase::Hibernated || summary.phase == HibernationCandidatePhase::LiveCheckpoint;
        if (!summary.current_tab_window_id.has_value() || *summary.current_tab_window_id != ticket.window_id || !summary.current_window_kind.has_value()
            || (*summary.current_window_kind != to_underlying(UnitKind::OpenWindow) && (!phase_allows_closed_window || *summary.current_window_kind != to_underlying(UnitKind::ClosedWindow))))
            return Error::from_string_literal("Hibernation candidate placement is invalid for its phase");
        summary.current_topology_storage_class = TRY(row.read_text("current_topology_type"sv, 16));
        auto current_topology_bytes = TRY(row.read_optional_integer<i64>("current_topology_bytes"sv));
        if (summary.current_topology_storage_class != "text"sv || !current_topology_bytes.has_value() || *current_topology_bytes < 0 || static_cast<u64>(*current_topology_bytes) > TabModelSnapshot::maximum_serialized_bytes)
            return Error::from_string_literal("Invalid current hibernation topology metadata");
        summary.current_topology_bytes = static_cast<size_t>(*current_topology_bytes);
        summary.pending_topology_storage_class = TRY(row.read_text("pending_topology_type"sv, 16));
        auto pending_topology_bytes = TRY(row.read_optional_integer<i64>("pending_topology_bytes"sv));
        if (summary.phase == HibernationCandidatePhase::AwaitingRelease || summary.phase == HibernationCandidatePhase::PendingWake) {
            if (summary.pending_topology_storage_class != "text"sv || !pending_topology_bytes.has_value() || *pending_topology_bytes < 0 || static_cast<u64>(*pending_topology_bytes) > TabModelSnapshot::maximum_serialized_bytes)
                return Error::from_string_literal("Invalid pending hibernation topology metadata");
            summary.pending_topology_bytes = static_cast<size_t>(*pending_topology_bytes);
            summary.pending_topology_matches_current = TRY(row.read_bool("pending_matches_current"sv));
            if (!summary.pending_topology_matches_current || summary.pending_topology_bytes != summary.current_topology_bytes)
                return Error::from_string_literal("Hibernation candidate pending topology is stale");
        } else if (summary.pending_topology_storage_class != "null"sv || pending_topology_bytes.has_value()) {
            return Error::from_string_literal("Stable hibernation candidate retains pending topology");
        }

        if (!page.candidates.is_empty() && page.candidates.last().ticket.tab_id >= ticket.tab_id)
            return Error::from_string_literal("Hibernation candidate key order is invalid");
        page.candidates.append(move(summary));
        return {};
    }));

    if (page.candidates.size() > limit) {
        page.candidates.take_last();
        page.next_cursor = page.candidates.last().ticket.tab_id;
    }
    return page;
}

ErrorOr<HibernationCandidateLoad> SessionStore::HibernationCandidateReader::load(HibernationCandidateSummary const& expected) const
{
    auto tab_id = expected.ticket.tab_id;
    if (tab_id <= 0)
        return Error::from_string_literal("Invalid hibernation candidate selection");
    TRY(m_database->execute_raw("BEGIN;"sv));
    bool transaction_open = true;
    ScopeGuard rollback = [&] {
        if (transaction_open)
            (void)m_database->execute_raw("ROLLBACK;"sv);
    };

    auto page = TRY(read_page(tab_id == 1 ? Optional<SessionTabId> {} : Optional<SessionTabId> { tab_id - 1 }, 1));
    if (page.candidates.size() != 1 || page.candidates[0] != expected)
        return Error::from_string_literal("Hibernation candidate summary is stale");
    Optional<TabModelSnapshot> topology;
    auto records = TRY(m_persisted_storage.load_hibernation_candidates_for_reader(tab_id, &topology));
    if (records.size() != 1 || !topology.has_value())
        return Error::from_string_literal("Selected hibernation candidate could not be loaded");
    auto& record = records[0];
    if (record.ticket != expected.ticket || record.phase != expected.phase || record.storage_revision != expected.content_identity.revision
        || record.session_storage.digest != expected.content_identity.digest || record.session_storage.payload.size() != expected.storage_payload_bytes
        || record.history_current_used_step_index != expected.history_current_used_step_index || record.wake_nonce != expected.wake_nonce
        || record.wake_target_generation != expected.wake_target_generation || record.wake_process != expected.wake_process || record.wake_page_id != expected.wake_page_id)
        return Error::from_string_literal("Loaded hibernation candidate differs from its selected summary");
    TRY(m_database->execute_raw("COMMIT;"sv));
    transaction_open = false;
    return HibernationCandidateLoad { .candidate = move(record), .current_window_topology = topology.release_value() };
}

static ErrorOr<bool> hibernation_candidate_query(Database::Database& database, Database::StatementID statement, StringView bind_name, Optional<i64> id = {})
{
    bool found = false;
    TRY(database.try_execute_bound_statement(statement, [&](auto& bind) -> ErrorOr<void> { if (id.has_value()) return bind(bind_name, *id); return {}; }, [&](Database::ResultRow&) -> ErrorOr<void> { found = true; return {}; }));
    return found;
}

ErrorOr<bool> SessionStore::PersistedStorage::has_hibernation_candidate_for_tab(SessionTabId id) const { return hibernation_candidate_query(*database, statements.select_candidate_for_tab, "tab_id"sv, id); }
ErrorOr<bool> SessionStore::PersistedStorage::has_hibernation_candidate_for_window(SessionWindowId id) const { return hibernation_candidate_query(*database, statements.select_candidate_for_window, "window_id"sv, id); }
ErrorOr<bool> SessionStore::PersistedStorage::has_stable_hibernation_candidate_for_tab(SessionTabId id) const { return hibernation_candidate_query(*database, statements.select_stable_candidate_for_tab, "tab_id"sv, id); }
ErrorOr<bool> SessionStore::PersistedStorage::has_any_hibernation_candidate() const { return hibernation_candidate_query(*database, statements.select_any_hibernation_candidate, {}); }

ErrorOr<Optional<String>> SessionStore::PersistedStorage::load_tab_model_snapshot(SessionWindowId window_id)
{
    Optional<String> snapshot;
    TRY(database->try_execute_bound_statement(statements.select_tab_model_snapshot, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, window_id); }, [&](Database::ResultRow& row) -> ErrorOr<void> {
        snapshot = TRY(row.read_optional_text("tab_model_snapshot"sv, TabModelSnapshot::maximum_serialized_bytes));
        return {}; }));
    return snapshot;
}

ErrorOr<void> SessionStore::PersistedStorage::write_lifecycle(bool clean_exit, u32 consecutive_unclean_exits)
{
    return database->try_execute_bound_statement(statements.write_lifecycle, [&](auto& bind) -> ErrorOr<void> {
        TRY(bind("clean_exit"sv, i64 { clean_exit ? 1 : 0 }));
        TRY(bind("consecutive_unclean_exits"sv, i64 { consecutive_unclean_exits }));
        return {};
    });
}

// Runs inside the recovery transaction, so it opens none of its own.
ErrorOr<u32> SessionStore::PersistedStorage::record_run_start()
{
    // A first run has no row yet, and counts as following a clean exit.
    bool last_run_exited_cleanly = true;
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
            if (clean_exit.is_error() || unclean_exits.is_error())
                return {};
            last_run_exited_cleanly = clean_exit.value() != 0;
            consecutive_unclean_exits = unclean_exits.value();
            return {};
        }));

    if (last_run_exited_cleanly)
        consecutive_unclean_exits = 0;
    else if (consecutive_unclean_exits < NumericLimits<u32>::max())
        ++consecutive_unclean_exits;

    // This run counts as unclean until mark_clean_exit() says otherwise.
    TRY(write_lifecycle(false, consecutive_unclean_exits));
    return consecutive_unclean_exits;
}

ErrorOr<void> SessionStore::PersistedStorage::prune_closed_units(UnitKind kind, u32 max_units)
{
    return database->try_execute_bound_statement(statements.prune_closed, [&](auto& bind) -> ErrorOr<void> {
        TRY(bind("kind"sv, to_underlying(kind)));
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

ErrorOr<SessionHistorySnapshot> SessionStore::PersistedStorage::load_tab_snapshot(SessionTabId tab_id, size_t current_used_step_index)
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
                TRY(bind("kind"sv, to_underlying(kind)));
                TRY(bind("max_units"sv, kind == UnitKind::ClosedTab ? MAX_CLOSED_TABS : MAX_CLOSED_WINDOWS));
                return {};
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
                .history = history.is_error() ? Optional<SessionHistorySnapshot> {} : Optional<SessionHistorySnapshot> { history.release_value() },
                .pinned = tab_row.pinned,
            });
        }
        return database->try_execute_bound_statement(statements.delete_session, [&](auto& bind) -> ErrorOr<void> {
            return bind("id"sv, unit_id);
        });
    }));
    return tabs;
}

static UnixDateTime canonicalized_to_milliseconds(UnixDateTime time)
{
    // Match persisted millisecond precision when ordering closes.
    return UnixDateTime::from_milliseconds_since_epoch(time.milliseconds_since_epoch());
}

static bool is_storable(Optional<SessionHistorySnapshot> const& history)
{
    if (!history.has_value())
        return false;

    auto result = validate_session_history_snapshot_storable(*history);
    if (result.is_error() && history_debug_enabled())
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

static bool snapshots_match(Optional<SessionHistorySnapshot> const& a, Optional<SessionHistorySnapshot> const& b)
{
    if (a.has_value() != b.has_value())
        return false;
    if (!a.has_value())
        return true;
    if (a->current_used_step_index != b->current_used_step_index || a->used_steps != b->used_steps)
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

    for (auto& window : recovery.windows) {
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
        m_launch_plan.append(move(restored));
    }

    m_transient_storage.set_closed_units(TRY(m_persisted_storage->load_closed_units()));
    return {};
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

bool SessionStore::reject_mutation_during_snapshot_builder()
{
    if (!m_building_tab_model_snapshot)
        return false;
    m_snapshot_builder_reentry_detected = true;
    return true;
}

ErrorOr<SessionWindowId> SessionStore::window_opened()
{
    if (reject_mutation_during_snapshot_builder())
        return Error::from_string_literal("SessionStore cannot be mutated from a tab model snapshot builder");
    auto window_id = TRY(m_session_id_allocator.allocate());
    if (m_persisted_storage.has_value()) {
        TRY(m_persisted_storage->insert_open_window(window_id));
        // A window that opens after the last one closed means the closed one no longer counts as left open. The window
        // is already tracked by now, so a failed clear is logged rather than failing the open.
        if (auto result = m_persisted_storage->clear_restore_at_launch(); result.is_error() && history_debug_enabled())
            dbgln("[History] Failed to clear the restore-at-launch flag: {}", result.error());
    }
    for (auto& pending : m_pending_window_closes)
        pending.restore_at_launch = false;
    m_transient_storage.open_window(window_id);
    return window_id;
}

ErrorOr<SessionWindowId> SessionStore::reserve_untracked_window_id()
{
    if (reject_mutation_during_snapshot_builder())
        return Error::from_string_literal("SessionStore cannot be mutated from a tab model snapshot builder");
    return m_session_id_allocator.allocate();
}

ErrorOr<SessionTabId> SessionStore::reserve_untracked_tab_id()
{
    if (reject_mutation_during_snapshot_builder())
        return Error::from_string_literal("SessionStore cannot be mutated from a tab model snapshot builder");
    return m_tab_id_allocator.allocate();
}

void SessionStore::window_detached(SessionWindowId window_id)
{
    if (reject_mutation_during_snapshot_builder())
        return;
    auto pending_release = has_hibernation_candidate_for_window(window_id);
    if (pending_release.is_error() || pending_release.value())
        return;
    auto const* window = m_transient_storage.find_window(window_id);
    if (!window || !window->tabs.is_empty())
        return;

    if (!m_persisted_storage.has_value()) {
        m_transient_storage.remove_window(window_id);
        prune_transient_tab_model_snapshots();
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
    prune_transient_tab_model_snapshots();
}

ErrorOr<SessionWindowId> SessionStore::default_window()
{
    if (!m_transient_storage.default_window.has_value())
        m_transient_storage.default_window = TRY(window_opened());
    return *m_transient_storage.default_window;
}

void SessionStore::window_geometry_changed(SessionWindowId window_id, SessionWindowGeometry geometry)
{
    if (reject_mutation_during_snapshot_builder())
        return;
    m_transient_storage.set_geometry(window_id, geometry);
}

void SessionStore::window_activated(SessionWindowId window_id)
{
    if (reject_mutation_during_snapshot_builder())
        return;
    if (!m_transient_storage.find_window(window_id))
        return;
    auto activation_sequence = m_activation_sequence_allocator.allocate();
    if (activation_sequence.is_error())
        return;
    m_transient_storage.set_activation_sequence(window_id, activation_sequence.value());
}

ErrorOr<SessionTabId> SessionStore::tab_opened(TabOpened opened)
{
    if (reject_mutation_during_snapshot_builder())
        return Error::from_string_literal("SessionStore cannot be mutated from a tab model snapshot builder");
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

    auto tab_id = TRY(m_tab_id_allocator.allocate());
    auto resolved_window_id = opened.window_id.has_value() ? *opened.window_id : TRY(default_window());
    if (TRY(has_hibernation_candidate_for_window(resolved_window_id)))
        return Error::from_string_literal("Cannot add a tab to a window with an unresolved pending release");
    auto const* window = m_transient_storage.find_window(resolved_window_id);
    if (!window)
        return tab_id;

    auto insert_at = min(insertion_index.value_or(window->tabs.size()), window->tabs.size());
    if (m_persisted_storage.has_value()) {
        TRY(drain_window_metadata());

        auto metadata = window_metadata_write(resolved_window_id, *window);
        metadata.tabs_in_order.insert(insert_at, tab_id);
        auto active_tab = opened.is_active == IsActive::Yes ? tab_id : window->active_tab;
        metadata.active_tab_index = index_as_i64(metadata.tabs_in_order.find_first_index(active_tab).value_or(0));

        TRY(m_persisted_storage->open_tab({
            .tab = {
                .id = tab_id,
                .window_id = resolved_window_id,
                .tab_ordinal = index_as_i64(insert_at),
                .url = opened.initial_url,
                .current_used_step_index = 0,
                .snapshot_disposition = SnapshotDisposition::Preserve,
                .snapshot = nullptr,
            },
            .window = move(metadata),
        }));
    }

    (void)m_transient_storage.open_tab(resolved_window_id, tab_id,
        OpenTab { .window_id = resolved_window_id, .url = move(opened.initial_url), .current_used_step_index = 0, .history = {}, .dirty = false }, insert_at);
    if (opened.is_active == IsActive::Yes)
        m_transient_storage.set_active_tab(tab_id);
    if (m_persisted_storage.has_value())
        m_transient_storage.mark_window_metadata_clean(resolved_window_id);
    return tab_id;
}

void SessionStore::update_tab_state(TabStateUpdate update)
{
    if (reject_mutation_during_snapshot_builder())
        return;
    auto pending_release = has_hibernation_candidate_for_tab(update.tab_id);
    if (pending_release.is_error() || pending_release.value())
        return;
    auto const* tab = m_transient_storage.find_tab(update.tab_id);
    if (!tab)
        return;

    // A clean persisted tab has dropped its snapshot, so there is nothing to compare a push against.
    auto cache_is_authoritative = !m_persisted_storage.has_value() || tab->dirty;
    if (cache_is_authoritative && tab->url == update.url && snapshots_match(tab->history, update.history))
        return;

    m_transient_storage.set_tab_state(update.tab_id, move(update.history), move(update.url), m_persisted_storage.has_value());
}

ErrorOr<void> SessionStore::commit_tab_state(TabStateUpdate update)
{
    if (reject_mutation_during_snapshot_builder())
        return Error::from_string_literal("SessionStore cannot be mutated from a tab model snapshot builder");
    auto const* tab = m_transient_storage.find_tab(update.tab_id);
    if (!tab)
        return Error::from_string_literal("Cannot commit state for an unknown or closed session tab");
    if (TRY(has_hibernation_candidate_for_tab(update.tab_id)))
        return Error::from_string_literal("Cannot commit tab state while a release operation is unresolved");
    auto const* window = m_transient_storage.find_window(tab->window_id);
    if (!window || !window->tabs.contains_slow(update.tab_id))
        return Error::from_string_literal("Cannot commit state for a tab outside an open session window");
    if (update.history.has_value())
        TRY(validate_snapshot_is_restorable(update.history->entries, update.history->used_steps, update.history->current_used_step_index));

    // Install the latest captured state first. If draining topology or the tab write fails, retain it dirty for retry.
    m_transient_storage.set_tab_state(update.tab_id, move(update.history), move(update.url), m_persisted_storage.has_value());
    TRY(drain_window_metadata());
    if (!m_persisted_storage.has_value())
        return {};

    auto const* latest_tab = m_transient_storage.find_tab(update.tab_id);
    VERIFY(latest_tab);
    return flush_tab(update.tab_id, *latest_tab);
}

ErrorOr<void> SessionStore::commit_hibernation_candidate(TabStateUpdate update, HibernationCandidateTicket const& ticket, TabModelSnapshot const& snapshot, SessionHistorySnapshot const& candidate_history, SessionStorageSnapshot const& storage, Optional<HibernationCandidateTicket> replacing_live_checkpoint)
{
    if (reject_mutation_during_snapshot_builder())
        return Error::from_string_literal("SessionStore cannot be mutated from a tab model snapshot builder");
    TRY(validate_hibernation_ticket(ticket));
    if (!m_persisted_storage.has_value())
        return Error::from_string_literal("Hibernation candidate requires persistent session storage");
    if (update.tab_id != ticket.tab_id || snapshot.window_id != ticket.window_id)
        return Error::from_string_literal("Hibernation candidate state does not match its ticket");
    if (!replacing_live_checkpoint.has_value() && TRY(has_hibernation_candidate_for_window(ticket.window_id)))
        return Error::from_string_literal("Window already has an active hibernation operation");
    if (!snapshots_match(update.history, Optional<SessionHistorySnapshot> { candidate_history }))
        return Error::from_string_literal("Candidate history differs from the captured tab state");
    update.history = candidate_history;
    auto serialized_url = update.url.serialize();
    if (serialized_url.is_empty() || serialized_url.byte_count() > MAX_ACTIVE_URL_BYTES)
        return Error::from_string_literal("Hibernation candidate URL exceeds the persisted active URL limit");
    TRY(validate_snapshot_is_restorable(candidate_history.entries, candidate_history.used_steps, candidate_history.current_used_step_index));
    if (storage.payload.is_empty() || storage.payload.size() > SessionStorageSnapshot::maximum_serialized_bytes || storage.digest.is_empty())
        return Error::from_string_literal("Hibernation candidate storage snapshot is invalid");
    TRY(StorageJar::create_from_session_storage_snapshot(storage));
    TRY(validate_tab_model_snapshot_membership(ticket.window_id, snapshot));
    auto target = snapshot.tabs.find_if([&](auto const& entry) { return entry.record.id == ticket.tab_id; });
    if (target == snapshot.tabs.end() || target->record.url != update.url || target->record.lifecycle != TabLifecycle::Hibernating || target->record.generation != ticket.source_generation)
        return Error::from_string_literal("Pending candidate topology must retain the source hibernating generation");
    auto const* tab = m_transient_storage.find_tab(ticket.tab_id);
    if (!tab || tab->window_id != ticket.window_id)
        return Error::from_string_literal("Hibernation candidate tab is not open in the requested window");
    auto serialized_snapshot = TRY(snapshot.encode());
    auto expected_source_snapshot = snapshot;
    auto source_target = expected_source_snapshot.tabs.find_if([&](auto const& entry) { return entry.record.id == ticket.tab_id; });
    VERIFY(source_target != expected_source_snapshot.tabs.end());
    source_target->record.lifecycle = TabLifecycle::Live;
    auto serialized_source_snapshot = TRY(expected_source_snapshot.encode());
    TRY(drain_window_metadata());
    OpenTab state_for_write { .window_id = ticket.window_id, .url = update.url, .current_used_step_index = candidate_history.current_used_step_index, .history = candidate_history, .dirty = true, .pinned = tab->pinned };
    TRY(m_persisted_storage->commit_hibernation_candidate(tab_write_for(ticket.tab_id, state_for_write, 0), ticket, serialized_source_snapshot, serialized_snapshot, candidate_history, storage, replacing_live_checkpoint));
    m_transient_storage.set_tab_state(ticket.tab_id, move(update.history), move(update.url), true);
    m_transient_storage.mark_tab_flushed(ticket.tab_id, state_for_write.current_used_step_index);
    return {};
}

ErrorOr<void> SessionStore::finalize_hibernation_release(HibernationCandidateTicket const& ticket, TabModelSnapshot const& snapshot)
{
    if (reject_mutation_during_snapshot_builder())
        return Error::from_string_literal("SessionStore cannot be mutated from a tab model snapshot builder");
    TRY(validate_hibernation_ticket(ticket));
    if (!m_persisted_storage.has_value() || snapshot.window_id != ticket.window_id)
        return Error::from_string_literal("Hibernation release snapshot has no matching persistent window");
    TRY(validate_tab_model_snapshot_membership(ticket.window_id, snapshot));
    auto target = snapshot.tabs.find_if([&](auto const& entry) { return entry.record.id == ticket.tab_id; });
    if (target == snapshot.tabs.end() || target->record.lifecycle != TabLifecycle::Hibernated || target->record.generation != ticket.target_generation)
        return Error::from_string_literal("Final hibernated topology has the wrong target generation");
    auto final_snapshot = TRY(snapshot.encode());
    auto pending = snapshot;
    auto pending_tab = pending.tabs.find_if([&](auto const& entry) { return entry.record.id == ticket.tab_id; });
    VERIFY(pending_tab != pending.tabs.end());
    pending_tab->record.lifecycle = TabLifecycle::Hibernating;
    pending_tab->record.generation = ticket.source_generation;
    return m_persisted_storage->finalize_hibernation_release(ticket, TRY(pending.encode()), final_snapshot);
}

ErrorOr<HibernationWakeTicket> SessionStore::begin_hibernation_wake(HibernationCandidateTicket const& ticket, HibernationStorageContentIdentity const& content_identity, u64 wake_nonce, TabModelSnapshot const& snapshot)
{
    TRY(validate_hibernation_storage_content_identity(content_identity));
    if (reject_mutation_during_snapshot_builder())
        return Error::from_string_literal("SessionStore cannot be mutated from a tab model snapshot builder");
    TRY(validate_hibernation_ticket(ticket));
    if (!m_persisted_storage.has_value() || snapshot.window_id != ticket.window_id || ticket.target_generation >= static_cast<u64>(NumericLimits<i64>::max()) || wake_nonce == 0 || !AK::is_within_range<i64>(wake_nonce))
        return Error::from_string_literal("Invalid hibernation wake request");
    if (TRY(has_hibernation_candidate_for_window(ticket.window_id)))
        return Error::from_string_literal("Window already has an active hibernation operation");
    TRY(validate_tab_model_snapshot_membership(ticket.window_id, snapshot));
    auto target = snapshot.tabs.find_if([&](auto const& entry) { return entry.record.id == ticket.tab_id; });
    if (target == snapshot.tabs.end() || target->record.lifecycle != TabLifecycle::Loading || target->record.generation != ticket.target_generation + 1)
        return Error::from_string_literal("Pending wake topology must use the next generation and loading state");
    auto pending = snapshot;
    auto pending_tab = pending.tabs.find_if([&](auto const& entry) { return entry.record.id == ticket.tab_id; });
    VERIFY(pending_tab != pending.tabs.end());
    pending_tab->record.lifecycle = TabLifecycle::Hibernated;
    pending_tab->record.generation = ticket.target_generation;
    auto expected_source = TRY(pending.encode());
    auto serialized = TRY(snapshot.encode());
    auto wake = HibernationWakeTicket { .candidate = ticket, .wake_nonce = wake_nonce, .target_generation = ticket.target_generation + 1, .content_identity = content_identity };
    TRY(m_persisted_storage->begin_hibernation_wake(ticket, content_identity, wake_nonce, wake.target_generation, expected_source, serialized));
    return wake;
}

ErrorOr<void> SessionStore::bind_hibernation_wake_process(HibernationWakeTicket const& wake, HibernationVerifiedProcessIdentity const& process, i64 page_id)
{
    if (!m_persisted_storage.has_value())
        return Error::from_string_literal("Hibernation wake requires persistent session storage");
    return m_persisted_storage->bind_hibernation_wake_process(wake, process, page_id);
}

ErrorOr<void> SessionStore::abort_unbound_hibernation_wake(HibernationWakeTicket const& wake)
{
    TRY(validate_hibernation_wake_ticket(wake));
    if (!m_persisted_storage.has_value())
        return Error::from_string_literal("Hibernation wake requires persistent session storage");
    return m_persisted_storage->abort_unbound_hibernation_wake(wake);
}

ErrorOr<void> SessionStore::abort_hibernation_wake_after_terminal(HibernationWakeTicket const& wake)
{
    TRY(validate_hibernation_wake_ticket(wake));
    if (!m_persisted_storage.has_value())
        return Error::from_string_literal("Hibernation wake requires persistent session storage");
    Optional<TabModelSnapshot> topology;
    auto records = TRY(m_persisted_storage->load_hibernation_candidates_for_reader(wake.candidate.tab_id, &topology));
    if (records.size() != 1 || !topology.has_value())
        return Error::from_string_literal("Selected hibernation wake is no longer present");
    auto const& candidate = records[0];
    if (candidate.ticket != wake.candidate || candidate.phase != HibernationCandidatePhase::PendingWake
        || candidate.wake_nonce != wake.wake_nonce || candidate.wake_target_generation != wake.target_generation)
        return Error::from_string_literal("Selected hibernation wake identity is stale");

    constexpr u32 terminal_wait_milliseconds = 5'000;
    auto deadline = MonotonicTime::now() + AK::Duration::from_milliseconds(terminal_wait_milliseconds);
    TRY(require_hibernation_process_terminal(candidate.ticket.source_process, deadline));
    if (candidate.wake_process.has_value())
        TRY(require_hibernation_process_terminal(*candidate.wake_process, deadline));
    return m_persisted_storage->reset_pending_hibernation_candidate(candidate, *topology);
}

ErrorOr<void> SessionStore::finalize_hibernation_wake(HibernationWakeTicket const& wake, HibernationVerifiedProcessIdentity const& process, i64 page_id, TabModelSnapshot const& snapshot)
{
    TRY(validate_hibernation_wake_ticket(wake));
    if (reject_mutation_during_snapshot_builder())
        return Error::from_string_literal("SessionStore cannot be mutated from a tab model snapshot builder");
    if (!m_persisted_storage.has_value() || snapshot.window_id != wake.candidate.window_id)
        return Error::from_string_literal("Hibernation wake snapshot has no matching persistent window");
    TRY(validate_tab_model_snapshot_membership(wake.candidate.window_id, snapshot));
    auto target = snapshot.tabs.find_if([&](auto const& entry) { return entry.record.id == wake.candidate.tab_id; });
    if (target == snapshot.tabs.end() || target->record.lifecycle != TabLifecycle::Live || target->record.generation != wake.target_generation)
        return Error::from_string_literal("Final wake topology has the wrong generation or lifecycle");
    auto expected_pending = snapshot;
    auto pending_target = expected_pending.tabs.find_if([&](auto const& entry) { return entry.record.id == wake.candidate.tab_id; });
    VERIFY(pending_target != expected_pending.tabs.end());
    pending_target->record.lifecycle = TabLifecycle::Loading;
    return m_persisted_storage->finalize_hibernation_wake(wake, process, page_id, TRY(expected_pending.encode()), TRY(snapshot.encode()));
}

ErrorOr<Vector<HibernationCandidateRecord>> SessionStore::hibernation_candidates() const
{
    if (!m_persisted_storage.has_value())
        return Error::from_string_literal("Hibernation candidates require persistent session storage");
    return m_persisted_storage->hibernation_candidates();
}

ErrorOr<Optional<HibernationCandidateLoad>> SessionStore::load_hibernation_candidate(SessionTabId tab_id) const
{
    if (tab_id <= 0)
        return Error::from_string_literal("Hibernation candidate tab ID must be positive");
    if (!m_persisted_storage.has_value())
        return Error::from_string_literal("Hibernation candidates require persistent session storage");

    auto reader = TRY(HibernationCandidateReader::open(m_persisted_storage->database));
    auto page = TRY(reader->read_page(tab_id == 1 ? Optional<SessionTabId> {} : Optional<SessionTabId> { tab_id - 1 }, 1));
    if (page.candidates.is_empty() || page.candidates[0].ticket.tab_id != tab_id)
        return Optional<HibernationCandidateLoad> {};

    return Optional<HibernationCandidateLoad> { TRY(reader->load(page.candidates[0])) };
}

ErrorOr<size_t> SessionStore::clear_hibernation_candidate_storage_since(UnixDateTime since)
{
    if (reject_mutation_during_snapshot_builder())
        return Error::from_string_literal("SessionStore cannot be mutated from a tab model snapshot builder");
    if (!m_persisted_storage.has_value())
        return 0;
    return m_persisted_storage->clear_hibernation_candidate_storage_since(since);
}

ErrorOr<size_t> SessionStore::clear_hibernation_candidate_storage_key(SessionTabId tab_id, String const& storage_key)
{
    if (reject_mutation_during_snapshot_builder())
        return Error::from_string_literal("SessionStore cannot be mutated from a tab model snapshot builder");
    if (tab_id <= 0)
        return Error::from_string_literal("Retained session storage tab ID must be positive");
    if (storage_key.is_empty() || storage_key.bytes().size() > 16 * 1024)
        return Error::from_string_literal("Retained session storage key must be nonempty and at most 16 KiB");
    if (!m_persisted_storage.has_value())
        return 0;
    return m_persisted_storage->clear_hibernation_candidate_storage_key(tab_id, storage_key);
}

ErrorOr<size_t> SessionStore::remove_hibernation_candidate_storage_item(SessionTabId tab_id, String const& storage_key, Utf16String const& item_key)
{
    if (reject_mutation_during_snapshot_builder())
        return Error::from_string_literal("SessionStore cannot be mutated from a tab model snapshot builder");
    if (tab_id <= 0)
        return Error::from_string_literal("Retained session storage tab ID must be positive");
    if (storage_key.is_empty() || storage_key.bytes().size() > 16 * 1024)
        return Error::from_string_literal("Retained session storage key must be nonempty and at most 16 KiB");
    if (item_key.utf16_view().length_in_code_units() > SessionStorageSnapshot::maximum_serialized_bytes / sizeof(u16))
        return Error::from_string_literal("Retained session storage item key exceeds the supported size limit");
    if (!m_persisted_storage.has_value())
        return 0;
    return m_persisted_storage->remove_hibernation_candidate_storage_item(tab_id, storage_key, item_key);
}

ErrorOr<bool> SessionStore::has_hibernation_candidate_for_tab(SessionTabId tab_id) const
{
    if (!m_persisted_storage.has_value())
        return false;
    return m_persisted_storage->has_hibernation_candidate_for_tab(tab_id);
}

ErrorOr<bool> SessionStore::has_hibernation_candidate_for_window(SessionWindowId window_id) const
{
    if (!m_persisted_storage.has_value())
        return false;
    return m_persisted_storage->has_hibernation_candidate_for_window(window_id);
}

void SessionStore::active_tab_changed(SessionTabId tab_id)
{
    if (reject_mutation_during_snapshot_builder())
        return;
    auto const* tab = m_transient_storage.find_tab(tab_id);
    if (!tab)
        return;
    auto pending_release = has_hibernation_candidate_for_window(tab->window_id);
    if (pending_release.is_error() || pending_release.value())
        return;
    m_transient_storage.set_active_tab(tab_id);
}

ErrorOr<void> SessionStore::save_tab_model_snapshot(SessionWindowId window_id, StringView serialized_snapshot)
{
    if (reject_mutation_during_snapshot_builder())
        return Error::from_string_literal("SessionStore cannot be mutated from a tab model snapshot builder");
    auto snapshot = TRY(TabModelSnapshot::decode(serialized_snapshot));
    return save_validated_tab_model_snapshot(window_id, snapshot, serialized_snapshot);
}

ErrorOr<void> SessionStore::save_tab_model_snapshot(SessionWindowId window_id, TabModelSnapshot const& snapshot)
{
    if (reject_mutation_during_snapshot_builder())
        return Error::from_string_literal("SessionStore cannot be mutated from a tab model snapshot builder");
    // Encoding validates the complete typed value, including version, graph shape, bounds, and IDs.
    // This path is for trusted in-process callers and avoids decoding the JSON it just produced.
    auto snapshot_text = TRY(snapshot.encode());
    return save_validated_tab_model_snapshot(window_id, snapshot, snapshot_text.bytes_as_string_view());
}

ErrorOr<void> SessionStore::save_validated_tab_model_snapshot(SessionWindowId window_id, TabModelSnapshot const& snapshot, StringView serialized_snapshot)
{
    if (TRY(has_hibernation_candidate_for_window(window_id)))
        return Error::from_string_literal("Cannot replace tab topology while a release operation is unresolved");
    TRY(validate_tab_model_snapshot_membership(window_id, snapshot));

    TRY(drain_window_metadata());
    auto snapshot_text = TRY(String::from_utf8(serialized_snapshot));
    if (m_persisted_storage.has_value())
        TRY(m_persisted_storage->save_tab_model_snapshot(window_id, snapshot_text));
    else
        m_transient_tab_model_snapshots.set(window_id, move(snapshot_text));
    return {};
}

ErrorOr<void> SessionStore::validate_tab_model_snapshot_membership(SessionWindowId window_id, TabModelSnapshot const& snapshot) const
{
    if (snapshot.window_id != window_id)
        return Error::from_string_literal("Tab model snapshot belongs to another window");
    auto const* window = m_transient_storage.find_window(window_id);
    if (!window)
        return Error::from_string_literal("Session window is not open");

    HashTable<SessionTabId> expected_tabs;
    for (auto tab_id : window->tabs)
        expected_tabs.set(tab_id);
    if (expected_tabs.size() != window->tabs.size() || snapshot.tabs.size() != window->tabs.size())
        return Error::from_string_literal("Tab model snapshot does not match the window's tab membership");
    for (auto const& row : snapshot.tabs) {
        if (!expected_tabs.remove(row.record.id))
            return Error::from_string_literal("Tab model snapshot does not match the window's tab membership");
    }
    if (!expected_tabs.is_empty())
        return Error::from_string_literal("Tab model snapshot does not match the window's tab membership");
    return {};
}

ErrorOr<Optional<String>> SessionStore::load_tab_model_snapshot(SessionWindowId window_id)
{
    Optional<String> snapshot;
    if (m_persisted_storage.has_value()) {
        snapshot = TRY(m_persisted_storage->load_tab_model_snapshot(window_id));
    } else {
        auto it = m_transient_tab_model_snapshots.find(window_id);
        if (it != m_transient_tab_model_snapshots.end())
            snapshot = it->value;
    }
    if (!snapshot.has_value())
        return Optional<String> {};
    auto decoded = TRY(TabModelSnapshot::decode(snapshot->bytes_as_string_view()));
    if (decoded.window_id != window_id)
        return Error::from_string_literal("Stored tab model snapshot belongs to another window");
    return snapshot;
}

static ErrorOr<Vector<SessionTabId>> flattened_snapshot_tab_order(TabModelSnapshot const& snapshot)
{
    HashMap<i64, Vector<ModelItemId> const*> children_by_stack;
    for (auto const& stack : snapshot.stacks)
        children_by_stack.set(stack.stack.id.value, &stack.children);

    Vector<ModelItemId> pending;
    for (size_t i = snapshot.root_children.size(); i > 0; --i)
        pending.append(snapshot.root_children[i - 1]);

    Vector<SessionTabId> ordered_tabs;
    while (!pending.is_empty()) {
        auto item = pending.take_last();
        if (item.kind == ModelItemId::Kind::Tab) {
            ordered_tabs.append(item.value);
            continue;
        }
        if (item.kind != ModelItemId::Kind::Stack)
            return Error::from_string_literal("Invalid item in tab model snapshot");
        auto children = children_by_stack.get(item.value);
        if (!children.has_value())
            return Error::from_string_literal("Missing stack in tab model snapshot");
        for (size_t i = (*children)->size(); i > 0; --i)
            pending.append((**children)[i - 1]);
    }
    return ordered_tabs;
}

ErrorOr<Vector<SessionTabId>> SessionStore::append_tabs_with_model_snapshot(SessionWindowId window_id, Vector<URL::URL> initial_urls, TabModelSnapshotBuilder snapshot_builder)
{
    TypedTabModelSnapshotBuilder typed_builder;
    if (snapshot_builder) {
        typed_builder = [&](ReadonlySpan<SessionTabId> new_ids, Optional<TabModelSnapshot const&>) -> ErrorOr<TabModelSnapshot> {
            auto serialized = TRY(snapshot_builder(new_ids));
            return TabModelSnapshot::decode(serialized.bytes_as_string_view());
        };
    }
    return append_tabs_with_typed_model_snapshot_internal(window_id, move(initial_urls), move(typed_builder));
}

ErrorOr<Vector<SessionTabId>> SessionStore::append_tabs_with_typed_model_snapshot(SessionWindowId window_id, Vector<URL::URL> initial_urls, TypedTabModelSnapshotBuilder snapshot_builder)
{
    return append_tabs_with_typed_model_snapshot_internal(window_id, move(initial_urls), move(snapshot_builder));
}

ErrorOr<Vector<SessionTabId>> SessionStore::append_tabs_with_typed_model_snapshot_internal(SessionWindowId window_id, Vector<URL::URL> initial_urls, TypedTabModelSnapshotBuilder snapshot_builder)
{
    bool profile = bookmark_scale_profile_enabled() && should_emit_bookmark_scale_profile(initial_urls.size());
    auto total_start = profile ? MonotonicTime::now() : MonotonicTime {};
    i64 guards_metadata_microseconds = 0;
    i64 raw_snapshot_read_microseconds = 0;
    i64 decode_microseconds = 0;
    i64 prior_snapshot_validation_microseconds = 0;
    i64 url_canonicalization_ids_microseconds = 0;
    i64 builder_microseconds = 0;
    i64 proposed_snapshot_validation_microseconds = 0;
    i64 write_assembly_microseconds = 0;
    i64 persisted_transaction_microseconds = 0;
    i64 transient_inserts_microseconds = 0;
    bool previous_snapshot_cache_hit = false;

    auto guards_metadata_start = profile ? MonotonicTime::now() : MonotonicTime {};
    if (reject_mutation_during_snapshot_builder())
        return Error::from_string_literal("SessionStore cannot be mutated from a tab model snapshot builder");
    if (!snapshot_builder || window_id <= 0)
        return Error::from_string_literal("Invalid tab batch request");
    if (TRY(has_hibernation_candidate_for_window(window_id)))
        return Error::from_string_literal("Cannot append tabs to a window with an unresolved pending release");

    TRY(drain_window_metadata());
    if (window_has_pending_tab_closes(window_id))
        return Error::from_string_literal("Cannot append tabs while a closed tab remains pending persistence in this window");
    auto const* current_window = m_transient_storage.find_window(window_id);
    if (!current_window)
        return Error::from_string_literal("Session window is not open");
    if (current_window->tabs.size() > TabModelSnapshot::maximum_nodes || initial_urls.size() > TabModelSnapshot::maximum_nodes - current_window->tabs.size())
        return Error::from_string_literal("Tab batch exceeds the snapshot node limit");

    auto window_snapshot = *current_window;
    if (window_snapshot.active_tab != 0 && !window_snapshot.tabs.contains_slow(window_snapshot.active_tab))
        return Error::from_string_literal("Session window has an invalid active tab");

    HashMap<SessionTabId, bool> existing_pins;
    for (auto tab_id : window_snapshot.tabs) {
        auto const* tab = m_transient_storage.find_tab(tab_id);
        if (!tab || tab->window_id != window_id)
            return Error::from_string_literal("Session window contains an invalid tab membership");
        existing_pins.set(tab_id, tab->pinned);
    }
    guards_metadata_microseconds = elapsed_microseconds(guards_metadata_start, profile);

    Optional<TabModelSnapshot> decoded_previous_snapshot;
    TabModelSnapshot const* previous_snapshot = nullptr;
    Optional<String> stored_snapshot;
    auto raw_snapshot_read_start = profile ? MonotonicTime::now() : MonotonicTime {};
    if (m_persisted_storage.has_value()) {
        stored_snapshot = TRY(m_persisted_storage->load_tab_model_snapshot(window_id));
    } else if (auto it = m_transient_tab_model_snapshots.find(window_id); it != m_transient_tab_model_snapshots.end()) {
        stored_snapshot = it->value;
    }
    raw_snapshot_read_microseconds = elapsed_microseconds(raw_snapshot_read_start, profile);

    auto decode_start = profile ? MonotonicTime::now() : MonotonicTime {};
    if (stored_snapshot.has_value()) {
        if (m_cached_append_snapshot.has_value()
            && m_cached_append_snapshot->window_id == window_id
            && m_cached_append_snapshot->serialized.bytes_as_string_view() == stored_snapshot->bytes_as_string_view()) {
            previous_snapshot = &m_cached_append_snapshot->snapshot;
            previous_snapshot_cache_hit = true;
        } else {
            decoded_previous_snapshot = TRY(TabModelSnapshot::decode(stored_snapshot->bytes_as_string_view()));
            previous_snapshot = &decoded_previous_snapshot.value();
        }
    }
    decode_microseconds = elapsed_microseconds(decode_start, profile);

    auto prior_snapshot_validation_start = profile ? MonotonicTime::now() : MonotonicTime {};
    if (stored_snapshot.has_value()) {
        VERIFY(previous_snapshot);
        if (previous_snapshot->window_id != window_id)
            return Error::from_string_literal("Stored tab model snapshot belongs to another window");
        if (previous_snapshot->tabs.size() != window_snapshot.tabs.size())
            return Error::from_string_literal("Stored tab topology is stale; synchronize it before appending tabs");

        HashTable<SessionTabId> previous_ids;
        for (auto const& row : previous_snapshot->tabs)
            previous_ids.set(row.record.id);
        if (previous_ids.size() != window_snapshot.tabs.size())
            return Error::from_string_literal("Stored tab topology is stale; synchronize it before appending tabs");
        for (auto tab_id : window_snapshot.tabs) {
            if (!previous_ids.remove(tab_id))
                return Error::from_string_literal("Stored tab topology is stale; synchronize it before appending tabs");
        }
        if (!previous_ids.is_empty() || TRY(flattened_snapshot_tab_order(*previous_snapshot)) != window_snapshot.tabs)
            return Error::from_string_literal("Stored tab topology order is stale; synchronize it before appending tabs");
    }
    prior_snapshot_validation_microseconds = elapsed_microseconds(prior_snapshot_validation_start, profile);

    auto url_canonicalization_start = profile ? MonotonicTime::now() : MonotonicTime {};
    Vector<URL::URL> parsed_urls;
    parsed_urls.ensure_capacity(initial_urls.size());
    size_t total_url_bytes = 0;
    for (auto const& url : initial_urls) {
        auto const& serialized = url.serialize();
        if (serialized.is_empty() || serialized.byte_count() > MAX_ACTIVE_URL_BYTES || serialized.byte_count() > TabModelSnapshot::maximum_serialized_bytes - total_url_bytes)
            return Error::from_string_literal("Tab batch contains an invalid or oversized URL");
        auto parsed = URL::Parser::basic_parse(serialized.bytes_as_string_view());
        if (!parsed.has_value() || parsed->serialize() != serialized)
            return Error::from_string_literal("Tab batch contains an invalid or noncanonical URL");
        auto scheme = parsed->scheme();
        if (scheme != "http"sv && scheme != "https"sv && scheme != "file"sv && serialized != "about:blank"sv)
            return Error::from_string_literal("Tab batch contains a disallowed URL scheme");
        total_url_bytes += serialized.byte_count();
        parsed_urls.append(parsed.release_value());
    }

    Vector<SessionTabId> new_ids;
    new_ids.ensure_capacity(parsed_urls.size());
    for (size_t i = 0; i < parsed_urls.size(); ++i)
        new_ids.append(TRY(m_tab_id_allocator.allocate()));
    url_canonicalization_ids_microseconds = elapsed_microseconds(url_canonicalization_start, profile);

    m_building_tab_model_snapshot = true;
    m_snapshot_builder_reentry_detected = false;
    auto builder_guard = ScopeGuard([&] {
        m_building_tab_model_snapshot = false;
        m_snapshot_builder_reentry_detected = false;
    });
    Optional<TabModelSnapshot const&> previous_snapshot_for_builder;
    if (previous_snapshot)
        previous_snapshot_for_builder = *previous_snapshot;
    auto builder_start = profile ? MonotonicTime::now() : MonotonicTime {};
    auto builder_result = snapshot_builder(new_ids.span(), previous_snapshot_for_builder);
    builder_microseconds = elapsed_microseconds(builder_start, profile);
    if (builder_result.is_error())
        return builder_result.release_error();
    if (m_snapshot_builder_reentry_detected)
        return Error::from_string_literal("Tab model snapshot builder attempted to mutate SessionStore");

    auto proposed_snapshot_validation_start = profile ? MonotonicTime::now() : MonotonicTime {};
    auto proposed_snapshot = builder_result.release_value();
    if (proposed_snapshot.window_id != window_id || proposed_snapshot.tabs.size() + proposed_snapshot.stacks.size() > TabModelSnapshot::maximum_nodes)
        return Error::from_string_literal("Tab model snapshot does not match the requested batch window or limits");
    auto canonical_snapshot = TRY(proposed_snapshot.encode());

    HashTable<SessionTabId> expected_ids;
    for (auto tab_id : window_snapshot.tabs)
        expected_ids.set(tab_id);
    for (auto tab_id : new_ids)
        expected_ids.set(tab_id);
    if (expected_ids.size() != window_snapshot.tabs.size() + new_ids.size() || proposed_snapshot.tabs.size() != expected_ids.size())
        return Error::from_string_literal("Tab model snapshot membership does not match the batch");

    HashMap<SessionTabId, size_t> proposed_record_indexes;
    for (size_t i = 0; i < proposed_snapshot.tabs.size(); ++i) {
        auto const& row = proposed_snapshot.tabs[i];
        if (!expected_ids.remove(row.record.id))
            return Error::from_string_literal("Tab model snapshot membership does not match the batch");
        proposed_record_indexes.set(row.record.id, i);
    }
    if (!expected_ids.is_empty())
        return Error::from_string_literal("Tab model snapshot membership does not match the batch");

    for (auto tab_id : window_snapshot.tabs) {
        auto record_index = proposed_record_indexes.find(tab_id);
        if (record_index == proposed_record_indexes.end() || proposed_snapshot.tabs[record_index->value].record.pinned != existing_pins.get(tab_id).value_or(false))
            return Error::from_string_literal("Tab model snapshot changed an existing tab's pin state");
    }
    for (size_t i = 0; i < new_ids.size(); ++i) {
        auto record_index = proposed_record_indexes.find(new_ids[i]);
        if (record_index == proposed_record_indexes.end())
            return Error::from_string_literal("New tab snapshot record is missing");
        auto const& record = proposed_snapshot.tabs[record_index->value].record;
        if (record.url != parsed_urls[i] || record.lifecycle != TabLifecycle::Dormant || record.pinned || record.keep_awake || record.generation != 0)
            return Error::from_string_literal("New tab snapshot records must match their safe dormant initial state");
    }

    Optional<SessionTabId> expected_active;
    if (window_snapshot.active_tab != 0)
        expected_active = window_snapshot.active_tab;
    Optional<SessionTabId> expected_selected = previous_snapshot ? previous_snapshot->selected_tab : expected_active;
    if (proposed_snapshot.active_tab != expected_active || proposed_snapshot.selected_tab != expected_selected)
        return Error::from_string_literal("Tab model snapshot changed the existing selected or active tab");

    Vector<SessionTabId> expected_order = window_snapshot.tabs;
    for (auto tab_id : new_ids)
        expected_order.append(tab_id);
    if (TRY(flattened_snapshot_tab_order(proposed_snapshot)) != expected_order)
        return Error::from_string_literal("Tab model snapshot changed the existing order or batch append order");

    // The reentrancy guard blocks all SessionStore mutation entry points during the callback. Verify the captured
    // membership and active state again before committing, so future mutator additions fail closed.
    current_window = m_transient_storage.find_window(window_id);
    if (!current_window || current_window->tabs != window_snapshot.tabs || current_window->active_tab != window_snapshot.active_tab)
        return Error::from_string_literal("Session window changed while building the tab snapshot");
    for (auto tab_id : window_snapshot.tabs) {
        auto const* tab = m_transient_storage.find_tab(tab_id);
        if (!tab || tab->pinned != existing_pins.get(tab_id).value_or(false))
            return Error::from_string_literal("Session tab state changed while building the tab snapshot");
    }
    proposed_snapshot_validation_microseconds = elapsed_microseconds(proposed_snapshot_validation_start, profile);

    auto write_assembly_start = profile ? MonotonicTime::now() : MonotonicTime {};
    auto metadata = window_metadata_write(window_id, window_snapshot);
    auto first_new_ordinal = metadata.tabs_in_order.size();
    Vector<TabWrite> tab_writes;
    tab_writes.ensure_capacity(new_ids.size());
    for (size_t i = 0; i < new_ids.size(); ++i) {
        metadata.tabs_in_order.append(new_ids[i]);
        tab_writes.append({
            .id = new_ids[i],
            .window_id = window_id,
            .tab_ordinal = index_as_i64(first_new_ordinal + i),
            .url = parsed_urls[i],
            .current_used_step_index = 0,
            .snapshot_disposition = SnapshotDisposition::Preserve,
            .snapshot = nullptr,
            .pinned = false,
        });
    }
    auto canonical_snapshot_bytes = canonical_snapshot.bytes_as_string_view().length();
    auto cached_serialized_snapshot = canonical_snapshot;
    write_assembly_microseconds = elapsed_microseconds(write_assembly_start, profile);

    auto persisted_transaction_start = profile ? MonotonicTime::now() : MonotonicTime {};
    if (m_persisted_storage.has_value())
        TRY(m_persisted_storage->append_tabs_with_model_snapshot(tab_writes, metadata, canonical_snapshot));
    persisted_transaction_microseconds = elapsed_microseconds(persisted_transaction_start, profile);

    auto transient_inserts_start = profile ? MonotonicTime::now() : MonotonicTime {};
    for (size_t i = 0; i < new_ids.size(); ++i) {
        auto inserted = m_transient_storage.open_tab(window_id, new_ids[i], OpenTab { .window_id = window_id, .url = parsed_urls[i], .current_used_step_index = 0, .history = {}, .dirty = false, .pinned = false });
        VERIFY(inserted.has_value());
    }
    if (!m_persisted_storage.has_value())
        m_transient_tab_model_snapshots.set(window_id, move(canonical_snapshot));
    transient_inserts_microseconds = elapsed_microseconds(transient_inserts_start, profile);
    m_cached_append_snapshot = CachedAppendSnapshot { window_id, move(cached_serialized_snapshot), move(proposed_snapshot) };
    if (profile) {
        warnln("BOOKMARK_SCALE_PROFILE append tabs_before={} tabs_added={} url_bytes={} snapshot_bytes={} previous_snapshot_cache_hit={} guards_metadata_us={} raw_snapshot_read_us={} decode_us={} prior_validation_us={} url_canon_ids_us={} builder_us={} proposed_validation_us={} write_assembly_us={} persisted_transaction_us={} transient_inserts_us={} total_us={}",
            window_snapshot.tabs.size(), new_ids.size(), total_url_bytes, canonical_snapshot_bytes, previous_snapshot_cache_hit, guards_metadata_microseconds,
            raw_snapshot_read_microseconds, decode_microseconds, prior_snapshot_validation_microseconds, url_canonicalization_ids_microseconds,
            builder_microseconds, proposed_snapshot_validation_microseconds, write_assembly_microseconds, persisted_transaction_microseconds,
            transient_inserts_microseconds, elapsed_microseconds(total_start, profile));
    }
    return new_ids;
}

void SessionStore::tab_order_changed(TabOrderChanged changed)
{
    if (reject_mutation_during_snapshot_builder())
        return;
    auto pending_release = has_hibernation_candidate_for_window(changed.window_id);
    if (pending_release.is_error() || pending_release.value())
        return;
    m_transient_storage.set_tab_order(changed.window_id, changed.ordered_tabs);
}

ErrorOr<void> SessionStore::tab_pinned_changed(SessionTabId tab_id, bool pinned)
{
    if (reject_mutation_during_snapshot_builder())
        return Error::from_string_literal("SessionStore cannot be mutated from a tab model snapshot builder");
    auto const* tab = m_transient_storage.find_tab(tab_id);
    if (tab && TRY(has_hibernation_candidate_for_window(tab->window_id)))
        return Error::from_string_literal("Cannot change tab pin state while a release operation is unresolved");
    if (!m_transient_storage.set_tab_pinned(tab_id, pinned))
        return {};
    return drain_window_metadata();
}

void SessionStore::tab_moved(TabMoved moved)
{
    if (reject_mutation_during_snapshot_builder())
        return;
    auto const* tab = m_transient_storage.find_tab(moved.tab_id);
    if (!tab)
        return;
    auto source_pending = has_hibernation_candidate_for_window(tab->window_id);
    auto target_pending = has_hibernation_candidate_for_window(moved.new_window_id);
    if (source_pending.is_error() || target_pending.is_error() || source_pending.value() || target_pending.value())
        return;
    auto ordinal = index_as_size(moved.ordinal);
    if (!ordinal.has_value())
        return;

    auto old_window_id = m_transient_storage.move_tab(moved.tab_id, moved.new_window_id, *ordinal);
    if (!old_window_id.has_value())
        return;

    // On failure the next barrier drain rewrites every dirty window atomically.
    (void)drain_window_metadata();
}

ErrorOr<void> SessionStore::transfer_tabs_and_commit_topology(Vector<SessionTabId> const& moved_tabs, WindowTopologyCommit const& source, WindowTopologyCommit const& target)
{
    if (reject_mutation_during_snapshot_builder())
        return Error::from_string_literal("SessionStore cannot be mutated from a tab model snapshot builder");
    if (moved_tabs.is_empty() || source.id <= 0 || target.id <= 0 || source.id == target.id)
        return Error::from_string_literal("Invalid session window transfer");

    auto const* source_window = m_transient_storage.find_window(source.id);
    auto const* target_window = m_transient_storage.find_window(target.id);
    if (!source_window || !target_window)
        return Error::from_string_literal("Session window transfer target is no longer open");
    if (window_has_pending_tab_closes(source.id) || window_has_pending_tab_closes(target.id))
        return Error::from_string_literal("Cannot transfer tabs while a window has pending closes");
    if (TRY(has_hibernation_candidate_for_window(source.id)) || TRY(has_hibernation_candidate_for_window(target.id)))
        return Error::from_string_literal("Cannot transfer tabs while a release operation is unresolved");

    HashTable<SessionTabId> moving;
    for (auto id : moved_tabs) {
        if (id <= 0 || moving.contains(id))
            return Error::from_string_literal("Window transfer contains duplicate or invalid tab IDs");
        auto const* tab = m_transient_storage.find_tab(id);
        if (!tab || tab->window_id != source.id)
            return Error::from_string_literal("Window transfer source membership is stale");
        if (TRY(has_hibernation_candidate_for_tab(id)))
            return Error::from_string_literal("Cannot transfer a tab with an unresolved release operation");
        moving.set(id);
    }

    Vector<String> snapshots;
    snapshots.ensure_capacity(2);
    auto validate_membership = [&](WindowTopologyCommit const& commit) -> ErrorOr<void> {
        HashTable<SessionTabId> seen;
        for (auto id : commit.ordered_tabs) {
            if (id <= 0 || seen.contains(id))
                return Error::from_string_literal("Window transfer topology has duplicate or invalid tab IDs");
            auto const* tab = m_transient_storage.find_tab(id);
            if (!tab)
                return Error::from_string_literal("Window transfer topology contains an unknown tab");
            bool expected_window = commit.id == source.id ? (tab->window_id == source.id && !moving.contains(id)) : ((tab->window_id == target.id) || moving.contains(id));
            if (!expected_window)
                return Error::from_string_literal("Window transfer topology does not match current membership");
            seen.set(id);
        }
        if (commit.active_tab.has_value() && !seen.contains(*commit.active_tab))
            return Error::from_string_literal("Window transfer active tab is outside its window");
        for (auto id : commit.id == source.id ? source_window->tabs : target_window->tabs) {
            bool should_remain = commit.id == source.id ? !moving.contains(id) : true;
            if (should_remain && !seen.contains(id))
                return Error::from_string_literal("Window transfer omitted an existing tab");
        }
        if (commit.id == target.id) {
            for (auto id : moved_tabs) {
                if (!seen.contains(id))
                    return Error::from_string_literal("Window transfer omitted a moved tab");
            }
        }
        if (commit.snapshot.window_id != commit.id || commit.snapshot.active_tab != commit.active_tab)
            return Error::from_string_literal("Window transfer snapshot does not match its topology");
        auto serialized_snapshot = TRY(commit.snapshot.encode());
        if (TRY(flattened_snapshot_tab_order(commit.snapshot)) != commit.ordered_tabs)
            return Error::from_string_literal("Window transfer snapshot does not match its topology");
        snapshots.append(move(serialized_snapshot));
        return {};
    };
    TRY(validate_membership(source));
    TRY(validate_membership(target));

    auto metadata_for = [&](WindowTopologyCommit const& commit, OpenWindow const& current) {
        auto write = window_metadata_write(commit.id, current);
        write.tabs_in_order = commit.ordered_tabs;
        write.pinned_tabs.clear();
        for (auto id : commit.ordered_tabs) {
            auto const* tab = m_transient_storage.find_tab(id);
            if (tab && tab->pinned)
                write.pinned_tabs.set(id);
        }
        write.active_tab_index = commit.active_tab.has_value() ? index_as_i64(commit.ordered_tabs.find_first_index(*commit.active_tab).value_or(0)) : 0;
        return write;
    };
    Vector<WindowMetadataWrite> writes;
    writes.append(metadata_for(source, *source_window));
    writes.append(metadata_for(target, *target_window));
    if (m_persisted_storage.has_value())
        TRY(m_persisted_storage->transfer_tabs_and_save_snapshots(writes, snapshots));

    for (size_t target_index = 0; target_index < target.ordered_tabs.size(); ++target_index) {
        auto id = target.ordered_tabs[target_index];
        if (!moving.contains(id))
            continue;
        auto old_window = m_transient_storage.move_tab(id, target.id, target_index);
        VERIFY(old_window.has_value() && *old_window == source.id);
    }
    m_transient_storage.set_tab_order(source.id, source.ordered_tabs);
    m_transient_storage.set_tab_order(target.id, target.ordered_tabs);
    if (source.active_tab.has_value())
        m_transient_storage.set_active_tab(*source.active_tab);
    else
        m_transient_storage.clear_active_tab(source.id);
    if (target.active_tab.has_value())
        m_transient_storage.set_active_tab(*target.active_tab);
    else
        m_transient_storage.clear_active_tab(target.id);
    m_transient_storage.mark_window_metadata_clean(source.id);
    m_transient_storage.mark_window_metadata_clean(target.id);
    if (!m_persisted_storage.has_value()) {
        m_transient_tab_model_snapshots.set(source.id, snapshots[0]);
        m_transient_tab_model_snapshots.set(target.id, snapshots[1]);
    }
    return {};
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
        .history = m_persisted_storage.has_value() ? Optional<SessionHistorySnapshot> {} : pending.tab.history,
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
            .history = m_persisted_storage.has_value() ? Optional<SessionHistorySnapshot> {} : member.tab.history,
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
    prune_transient_tab_model_snapshots();
    return {};
}

ErrorOr<void> SessionStore::finish_window_close(PendingWindowClose const& pending)
{
    bool any_tab_worth_keeping = false;
    for (auto const& member : pending.members) {
        any_tab_worth_keeping |= is_tab_worth_keeping(member.tab.url);
        if (m_persisted_storage.has_value())
            any_tab_worth_keeping |= TRY(m_persisted_storage->has_stable_hibernation_candidate_for_tab(member.tab_id));
    }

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
    prune_transient_tab_model_snapshots();
    return {};
}

ErrorOr<void> SessionStore::tab_closed(TabClosed closed)
{
    if (reject_mutation_during_snapshot_builder())
        return Error::from_string_literal("SessionStore cannot be mutated from a tab model snapshot builder");
    auto const* tab = m_transient_storage.find_tab(closed.tab_id);
    if (!tab)
        return {};
    if (TRY(has_hibernation_candidate_for_tab(closed.tab_id)))
        return Error::from_string_literal("Cannot close a tab while a release operation is unresolved");

    if (m_quitting) {
        ErrorOr<void> result;
        if (m_persisted_storage.has_value() && tab->dirty)
            result = flush_tab(closed.tab_id, *tab);
        m_transient_storage.remove_tab(closed.tab_id);
        return result;
    }

    Optional<i64> source_tab_index;
    if (auto index = m_transient_storage.tab_index(closed.tab_id); index.has_value()) {
        source_tab_index = index_as_i64(*index);
    }

    auto discard_without_undo = [&]() -> ErrorOr<void> {
        if (!m_persisted_storage.has_value()) {
            m_transient_storage.remove_tab(closed.tab_id);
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
        if (history_debug_enabled())
            dbgln("[History] Tab closed without undo: {}", close_sequence.error());
        return result;
    }

    // Closes must retire the transient tab even when no unit id is allocatable for the demotion, and
    // the closed tab's rows must be discarded so startup recovery cannot resurrect it.
    auto unit_id = m_session_id_allocator.allocate();
    if (unit_id.is_error()) {
        auto result = discard_without_undo();
        if (history_debug_enabled())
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
    if (!result.is_error() && m_persisted_storage.has_value())
        m_transient_storage.mark_window_metadata_clean(window_id);
    return result;
}

void SessionStore::tab_detached(SessionTabId tab_id)
{
    if (reject_mutation_during_snapshot_builder())
        return;
    auto const* tab = m_transient_storage.find_tab(tab_id);
    if (!tab)
        return;
    auto pending_release = has_hibernation_candidate_for_tab(tab_id);
    if (pending_release.is_error() || pending_release.value())
        return;

    if (!m_persisted_storage.has_value()) {
        m_transient_storage.remove_tab(tab_id);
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
    if (reject_mutation_during_snapshot_builder())
        return Error::from_string_literal("SessionStore cannot be mutated from a tab model snapshot builder");
    auto const* window = m_transient_storage.find_window(closing.window_id);
    if (!window)
        return {};
    if (TRY(has_hibernation_candidate_for_window(closing.window_id)))
        return Error::from_string_literal("Cannot close a window while a release operation is unresolved");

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
        prune_transient_tab_model_snapshots();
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
        prune_transient_tab_model_snapshots();
        if (history_debug_enabled())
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
    prune_transient_tab_model_snapshots();
    return result;
}

void SessionStore::application_quitting()
{
    if (reject_mutation_during_snapshot_builder())
        return;
    m_quitting = true;
    flush_dirty_state();
}

void SessionStore::application_quit_aborted()
{
    if (reject_mutation_during_snapshot_builder())
        return;
    m_quitting = false;
}

void SessionStore::mark_clean_exit()
{
    if (reject_mutation_during_snapshot_builder())
        return;
    m_consecutive_unclean_exits = 0;
    if (!m_persisted_storage.has_value())
        return;
    if (auto result = m_persisted_storage->write_lifecycle(true, 0); result.is_error())
        dbgln("Unable to record a clean exit in the session store: {}", result.error());
}

bool SessionStore::has_closed_units() const
{
    return m_transient_storage.has_closed_units();
}

Vector<RestoredSessionWindow> SessionStore::take_launch_plan()
{
    if (reject_mutation_during_snapshot_builder())
        return {};
    return move(m_launch_plan);
}

Optional<SessionHistorySnapshot> SessionStore::load_tab_history(SessionTabId tab_id)
{
    auto const* tab = m_transient_storage.find_tab(tab_id);
    if (!tab)
        return {};
    if (tab->dirty || !m_persisted_storage.has_value())
        return tab->history;

    auto snapshot = m_persisted_storage->load_tab_snapshot(tab_id, tab->current_used_step_index);
    if (snapshot.is_error()) {
        if (history_debug_enabled())
            dbgln("[History] Failed to load tab {} history: {}", tab_id, snapshot.error());
        return {};
    }
    return snapshot.release_value();
}

ErrorOr<Optional<ClosedSessionUnit>> SessionStore::take_most_recently_closed()
{
    if (reject_mutation_during_snapshot_builder())
        return Error::from_string_literal("SessionStore cannot be mutated from a tab model snapshot builder");
    auto const& closed_units = m_transient_storage.closed_units();
    if (closed_units.is_empty())
        return Optional<ClosedSessionUnit> {};
    return take_closed_unit(closed_units.last().session_id);
}

Vector<RecentlyClosedSessionUnit> SessionStore::recently_closed_units(size_t limit) const
{
    Vector<RecentlyClosedSessionUnit> units;
    auto const& closed_units = m_transient_storage.closed_units();
    for (size_t i = closed_units.size(); i > 0 && units.size() < limit; --i) {
        auto const& unit = closed_units[i - 1];
        if (unit.tabs.is_empty())
            continue;
        auto active_tab_index = clamp(unit.active_tab_index, 0, index_as_i64(unit.tabs.size() - 1));
        units.append({
            .id = unit.session_id,
            .active_url = unit.tabs[active_tab_index].active_url,
            .tab_count = unit.tabs.size(),
            .was_window = unit.kind == UnitKind::ClosedWindow,
            .from_startup_recovery = unit.origin == ClosedSessionUnit::Origin::StartupRecovery,
            .closed_at = unit.closed_time,
        });
    }
    return units;
}

ErrorOr<Optional<ClosedSessionUnit>> SessionStore::take_closed_unit(SessionWindowId unit_id)
{
    if (reject_mutation_during_snapshot_builder())
        return Error::from_string_literal("SessionStore cannot be mutated from a tab model snapshot builder");
    auto unit = m_transient_storage.closed_units().first_matching([&](auto const& unit) { return unit.session_id == unit_id; });
    if (!unit.has_value())
        return Optional<ClosedSessionUnit> {};

    ClosedSessionUnit result {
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
        (void)m_transient_storage.take_closed_unit(unit_id);
    } else {
        auto taken = m_transient_storage.take_closed_unit(unit_id).release_value();
        for (auto& tab : taken.tabs)
            result.tabs.append({ .active_url = move(tab.active_url), .history = move(tab.history), .pinned = tab.pinned });
    }

    m_transient_tab_model_snapshots.remove(unit_id);

    if (result.tabs.is_empty())
        return Optional<ClosedSessionUnit> {};
    result.active_tab_index = min(result.active_tab_index, index_as_i64(result.tabs.size() - 1));
    return Optional<ClosedSessionUnit> { move(result) };
}

Optional<SessionStore::TabStateUpdate> SessionStore::cached_tab_state_for_testing(SessionTabId tab_id) const
{
    auto const* tab = m_transient_storage.find_tab(tab_id);
    if (!tab)
        return {};
    return TabStateUpdate { .tab_id = tab_id, .history = tab->history, .url = tab->url };
}

ErrorOr<void> SessionStore::remove_entries_accessed_since(UnixDateTime since)
{
    if (reject_mutation_during_snapshot_builder())
        return Error::from_string_literal("SessionStore cannot be mutated from a tab model snapshot builder");
    auto closed_units = m_transient_storage.remove_closed_units_since(since);

    if (!m_persisted_storage.has_value()) {
        m_pending_tab_closes.remove_all_matching([&](auto const& pending) { return pending.closed_at >= since; });
        m_pending_window_closes.remove_all_matching([&](auto const& pending) { return pending.closed_at >= since; });
        prune_transient_tab_model_snapshots();
        return {};
    }

    if (!m_pending_clear_closed_units.has_value())
        m_pending_clear_closed_units = PendingClearClosedUnits {};
    auto& pending_clear = *m_pending_clear_closed_units;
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
    if (reject_mutation_during_snapshot_builder())
        return;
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
