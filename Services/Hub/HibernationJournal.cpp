/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Hex.h>
#include <AK/NumericLimits.h>
#include <Hub/HibernationJournal.h>
#include <LibDatabase/ResultRow.h>
#include <LibWebView/StorageJar.h>

namespace Hub {

static ErrorOr<void> validate_process_identity(WebView::HibernationVerifiedProcessIdentity const& identity)
{
    auto const& birth = identity.birth;
    auto boot_id = birth.boot_id.bytes_as_string_view();
    if (boot_id.length() != 36 || birth.pid <= 0 || birth.start_time_ticks == 0 || birth.child_id == 0 || identity.pidfs_inode == 0)
        return Error::from_string_literal("Invalid verified hibernation process identity");
    for (size_t index = 0; index < boot_id.length(); ++index) {
        auto ch = boot_id[index];
        if (index == 8 || index == 13 || index == 18 || index == 23) {
            if (ch != '-')
                return Error::from_string_literal("Invalid verified hibernation boot identity");
        } else if (!((ch >= '0' && ch <= '9') || (ch >= 'a' && ch <= 'f'))) {
            return Error::from_string_literal("Invalid verified hibernation boot identity");
        }
    }
    if (!AK::is_within_range<i64>(birth.start_time_ticks) || !AK::is_within_range<i64>(birth.child_id))
        return Error::from_string_literal("Hibernation process identity is out of range");
    return {};
}

static ErrorOr<String> encode_pidfs_inode(u64 inode)
{
    if (!inode)
        return Error::from_string_literal("Invalid zero pidfs inode");
    constexpr StringView digits = "0123456789abcdef"sv;
    char output[16];
    for (size_t i = 0; i < 16; ++i) {
        output[15 - i] = digits[inode & 0xf];
        inode >>= 4;
    }
    return String::from_utf8({ output, sizeof(output) });
}

static ErrorOr<u64> decode_pidfs_inode(StringView text)
{
    if (text.length() != 16)
        return Error::from_string_literal("Malformed persisted pidfs inode");
    u64 value = 0;
    for (auto ch : text) {
        u8 digit;
        if (ch >= '0' && ch <= '9')
            digit = static_cast<u8>(ch - '0');
        else if (ch >= 'a' && ch <= 'f')
            digit = static_cast<u8>(ch - 'a' + 10);
        else
            return Error::from_string_literal("Malformed persisted pidfs inode");
        value = (value << 4) | digit;
    }
    if (!value)
        return Error::from_string_literal("Malformed persisted zero pidfs inode");
    return value;
}

static ErrorOr<void> validate_ticket(HibernationCandidateTicket const& ticket)
{
    if (!ticket.logical_tab.is_valid() || !ticket.source_generation
        || ticket.source_generation >= static_cast<u64>(NumericLimits<i64>::max() - 1)
        || ticket.target_generation != ticket.source_generation + 1
        || !ticket.operation_nonce || !AK::is_within_range<i64>(ticket.operation_nonce)
        || ticket.source_page_id <= 0 || validate_process_identity(ticket.source_process).is_error())
        return Error::from_string_literal("Invalid Hub hibernation candidate ticket");
    return {};
}

static ErrorOr<void> bind_ticket(auto& bind, HibernationCandidateTicket const& ticket)
{
    TRY(validate_ticket(ticket));
    TRY(bind("tab_id"sv, ticket.logical_tab.tab_id));
    TRY(bind("incarnation"sv, ticket.logical_tab.incarnation));
    TRY(bind("source_generation"sv, static_cast<i64>(ticket.source_generation)));
    TRY(bind("target_generation"sv, static_cast<i64>(ticket.target_generation)));
    TRY(bind("operation_nonce"sv, static_cast<i64>(ticket.operation_nonce)));
    TRY(bind("source_boot_id"sv, ticket.source_process.birth.boot_id));
    TRY(bind("source_pid"sv, ticket.source_process.birth.pid));
    TRY(bind("source_start_time_ticks"sv, static_cast<i64>(ticket.source_process.birth.start_time_ticks)));
    TRY(bind("source_child_id"sv, static_cast<i64>(ticket.source_process.birth.child_id)));
    TRY(bind("source_pidfs_inode"sv, TRY(encode_pidfs_inode(ticket.source_process.pidfs_inode))));
    return bind("source_page_id"sv, ticket.source_page_id);
}

static ErrorOr<void> validate_same_site_status(HTTP::Cookie::SameSiteStatus status)
{
    if (status != HTTP::Cookie::SameSiteStatus::CrossSite && status != HTTP::Cookie::SameSiteStatus::SameSite)
        return Error::from_string_literal("Invalid persisted SameSite status");
    return {};
}

ErrorOr<void> HibernationJournal::migrate_schema(Database::Database& database)
{
    auto migrations = to_array<Database::Migration>({
        {
            .version = 1,
            .sql = R"SQL(
                -- This anchor exists only to satisfy the unchanged history snapshot codec's FK. It is not a UI tab row.
                CREATE TABLE SessionTabs (id INTEGER PRIMARY KEY);
                CREATE TABLE SessionUsedSteps (
                    tab_id INTEGER NOT NULL REFERENCES SessionTabs(id) ON DELETE CASCADE,
                    step_ordinal INTEGER NOT NULL,
                    step INTEGER NOT NULL
                );
                CREATE TABLE SessionHistories (
                    id INTEGER PRIMARY KEY,
                    tab_id INTEGER NOT NULL REFERENCES SessionTabs(id) ON DELETE CASCADE
                );
                CREATE TABLE SessionNestedHistories (
                    parent_history_id INTEGER NOT NULL,
                    parent_entry_ordinal INTEGER NOT NULL,
                    nested_ordinal INTEGER NOT NULL,
                    nested_history_namespace_id INTEGER NOT NULL,
                    nested_history_local_id INTEGER NOT NULL,
                    child_history_id INTEGER NOT NULL UNIQUE REFERENCES SessionHistories(id) ON DELETE CASCADE,
                    FOREIGN KEY (parent_history_id, parent_entry_ordinal) REFERENCES SessionEntries(history_id, entry_ordinal) ON DELETE CASCADE
                );
                CREATE TABLE SessionEntries (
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
                    reload_pending INTEGER NOT NULL,
                    user_agent_initiated INTEGER NOT NULL DEFAULT 0,
                    directive_state_namespace_id INTEGER NOT NULL DEFAULT 0,
                    directive_state_local_id INTEGER NOT NULL DEFAULT 0,
                    directive_state_value TEXT
                );
                CREATE TABLE SessionPolicyContainers (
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
                    FOREIGN KEY (history_id, entry_ordinal) REFERENCES SessionEntries(history_id, entry_ordinal) ON DELETE CASCADE
                );
                CREATE TABLE SessionCspPolicies (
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
                CREATE TABLE SessionCspDirectives (
                    id INTEGER PRIMARY KEY,
                    policy_id INTEGER NOT NULL REFERENCES SessionCspPolicies(id) ON DELETE CASCADE,
                    directive_ordinal INTEGER NOT NULL,
                    name TEXT NOT NULL
                );
                CREATE TABLE SessionCspDirectiveValues (
                    directive_id INTEGER NOT NULL REFERENCES SessionCspDirectives(id) ON DELETE CASCADE,
                    value_ordinal INTEGER NOT NULL,
                    value TEXT NOT NULL
                );
                CREATE TABLE SessionUpgradeInsecureNavigations (
                    container_id INTEGER NOT NULL REFERENCES SessionPolicyContainers(id) ON DELETE CASCADE,
                    tuple_ordinal INTEGER NOT NULL,
                    host TEXT NOT NULL,
                    port INTEGER
                );
                CREATE UNIQUE INDEX SessionUsedStepsByTabIndex ON SessionUsedSteps(tab_id, step_ordinal);
                CREATE INDEX SessionHistoriesByTabIndex ON SessionHistories(tab_id);
                CREATE UNIQUE INDEX SessionNestedHistoriesByParentIndex ON SessionNestedHistories(parent_history_id, parent_entry_ordinal, nested_ordinal);
                CREATE UNIQUE INDEX SessionEntriesByHistoryIndex ON SessionEntries(history_id, entry_ordinal);
                CREATE UNIQUE INDEX SessionPolicyContainersByHistoryIndex ON SessionPolicyContainers(history_id, entry_ordinal);
                CREATE UNIQUE INDEX SessionCspPoliciesByContainerIndex ON SessionCspPolicies(container_id, policy_ordinal);
                CREATE UNIQUE INDEX SessionCspDirectivesByPolicyIndex ON SessionCspDirectives(policy_id, directive_ordinal);
                CREATE UNIQUE INDEX SessionCspDirectiveValuesByDirectiveIndex ON SessionCspDirectiveValues(directive_id, value_ordinal);
                CREATE UNIQUE INDEX SessionUpgradeInsecureNavigationsByContainerIndex ON SessionUpgradeInsecureNavigations(container_id, tuple_ordinal);

                CREATE TABLE HibernationCandidates (
                    tab_id INTEGER PRIMARY KEY REFERENCES SessionTabs(id) ON DELETE CASCADE,
                    incarnation TEXT NOT NULL CHECK (length(incarnation) = 32 AND incarnation = lower(incarnation) AND incarnation NOT GLOB '*[^0-9a-f]*'),
                    source_generation INTEGER NOT NULL CHECK (source_generation > 0),
                    target_generation INTEGER NOT NULL CHECK (target_generation = source_generation + 1),
                    operation_nonce INTEGER NOT NULL CHECK (operation_nonce > 0),
                    source_boot_id TEXT NOT NULL,
                    source_pid INTEGER NOT NULL CHECK (source_pid > 0),
                    source_start_time_ticks INTEGER NOT NULL CHECK (source_start_time_ticks > 0),
                    source_child_id INTEGER NOT NULL CHECK (source_child_id > 0),
                    source_pidfs_inode TEXT NOT NULL CHECK (length(source_pidfs_inode) = 16 AND source_pidfs_inode NOT GLOB '*[^0-9a-f]*'),
                    source_page_id INTEGER NOT NULL CHECK (source_page_id > 0),
                    phase INTEGER NOT NULL CHECK (phase BETWEEN 0 AND 2),
                    storage_revision INTEGER NOT NULL CHECK (storage_revision > 0),
                    storage_payload BLOB NOT NULL CHECK (typeof(storage_payload) = 'blob' AND length(storage_payload) > 0 AND length(storage_payload) <= 16777216),
                    storage_digest TEXT NOT NULL CHECK (length(storage_digest) = 64 AND storage_digest NOT GLOB '*[^0-9a-f]*'),
                    history_current_used_step_index INTEGER NOT NULL CHECK (history_current_used_step_index >= 0),
                    current_same_site_status INTEGER NOT NULL CHECK (current_same_site_status IN (0, 1)),
                    wake_nonce INTEGER,
                    wake_target_generation INTEGER,
                    wake_boot_id TEXT,
                    wake_pid INTEGER,
                    wake_start_time_ticks INTEGER,
                    wake_child_id INTEGER,
                    wake_pidfs_inode TEXT,
                    wake_page_id INTEGER,
                    CHECK ((phase IN (0, 1) AND wake_nonce IS NULL AND wake_target_generation IS NULL AND wake_boot_id IS NULL AND wake_pid IS NULL AND wake_start_time_ticks IS NULL AND wake_child_id IS NULL AND wake_pidfs_inode IS NULL AND wake_page_id IS NULL) OR
                           (phase = 2 AND wake_nonce > 0 AND wake_target_generation = target_generation + 1 AND
                            ((wake_pid IS NULL AND wake_boot_id IS NULL AND wake_start_time_ticks IS NULL AND wake_child_id IS NULL AND wake_pidfs_inode IS NULL AND wake_page_id IS NULL) OR
                             (wake_pid > 0 AND wake_boot_id IS NOT NULL AND wake_start_time_ticks > 0 AND wake_child_id > 0 AND length(wake_pidfs_inode) = 16 AND wake_page_id > 0))))
                );
            )SQL"sv,
        },
        {
            .version = 2,
            .sql = R"SQL(
                -- The journal uses the same history codec as the browser's session store.
                ALTER TABLE SessionEntries ADD COLUMN local_file_root_path TEXT;
                ALTER TABLE SessionEntries ADD COLUMN local_file_root_scope INTEGER;
            )SQL"sv,
        },
        {
            .version = 3,
            .sql = R"SQL(
                ALTER TABLE SessionEntries ADD COLUMN held_local_file_content INTEGER NOT NULL DEFAULT 0;
                UPDATE SessionEntries SET held_local_file_content = 1 WHERE local_file_root_path IS NOT NULL;
                ALTER TABLE SessionEntries DROP COLUMN local_file_root_scope;
                ALTER TABLE SessionEntries DROP COLUMN local_file_root_path;
            )SQL"sv,
        },
    });
    auto outcome = TRY(database.migrate("HibernationJournal"sv, migrations));
    if (outcome != Database::MigrationOutcome::Success)
        return Error::from_string_literal("Hub hibernation journal schema is unsupported");
    return {};
}

HibernationJournal::HibernationJournal(NonnullRefPtr<Database::Database> database, Ladybird::SessionHistorySnapshotStatements snapshot_statements, Statements statements)
    : m_database(move(database))
    , m_snapshot_statements(move(snapshot_statements))
    , m_statements(statements)
{
}

ErrorOr<NonnullRefPtr<HibernationJournal>> HibernationJournal::create(ByteString const& profile_data_directory, bool is_private)
{
    auto database = is_private
        ? TRY(Database::Database::create_memory_backed({ .foreign_keys = Database::Database::ForeignKeys::Yes }))
        : TRY(Database::Database::create(profile_data_directory, "HibernationJournal"sv, { .foreign_keys = Database::Database::ForeignKeys::Yes }));
    TRY(migrate_schema(*database));
    auto snapshot_statements = TRY(Ladybird::prepare_session_history_snapshot_statements(*database));
    Statements statements {
        .insert_anchor = TRY(database->prepare_statement("INSERT INTO SessionTabs(id) VALUES (:tab_id) ON CONFLICT(id) DO NOTHING;"sv)),
        .insert_candidate = TRY(database->prepare_statement("INSERT INTO HibernationCandidates (tab_id, incarnation, source_generation, target_generation, operation_nonce, source_boot_id, source_pid, source_start_time_ticks, source_child_id, source_pidfs_inode, source_page_id, phase, storage_revision, storage_payload, storage_digest, history_current_used_step_index, current_same_site_status) VALUES (:tab_id, :incarnation, :source_generation, :target_generation, :operation_nonce, :source_boot_id, :source_pid, :source_start_time_ticks, :source_child_id, :source_pidfs_inode, :source_page_id, 0, 1, :storage_payload, :storage_digest, :history_index, :same_site_status);"sv)),
        .select_candidate = TRY(database->prepare_statement("SELECT tab_id, incarnation, source_generation, target_generation, operation_nonce, source_boot_id, source_pid, source_start_time_ticks, source_child_id, source_pidfs_inode, source_page_id, phase, storage_revision, storage_payload, storage_digest, history_current_used_step_index, current_same_site_status, wake_nonce, wake_target_generation, wake_boot_id, wake_pid, wake_start_time_ticks, wake_child_id, wake_pidfs_inode, wake_page_id FROM HibernationCandidates WHERE tab_id = :tab_id;"sv)),
        .update_phase = TRY(database->prepare_statement("UPDATE HibernationCandidates SET phase = :phase WHERE tab_id = :tab_id AND incarnation = :incarnation AND source_generation = :source_generation AND target_generation = :target_generation AND operation_nonce = :operation_nonce AND source_boot_id = :source_boot_id AND source_pid = :source_pid AND source_start_time_ticks = :source_start_time_ticks AND source_child_id = :source_child_id AND source_pidfs_inode = :source_pidfs_inode AND source_page_id = :source_page_id AND phase = :expected_phase RETURNING tab_id;"sv)),
        .begin_wake = TRY(database->prepare_statement("UPDATE HibernationCandidates SET phase = 2, wake_nonce = :wake_nonce, wake_target_generation = :wake_target_generation WHERE tab_id = :tab_id AND incarnation = :incarnation AND source_generation = :source_generation AND target_generation = :target_generation AND operation_nonce = :operation_nonce AND source_boot_id = :source_boot_id AND source_pid = :source_pid AND source_start_time_ticks = :source_start_time_ticks AND source_child_id = :source_child_id AND source_pidfs_inode = :source_pidfs_inode AND source_page_id = :source_page_id AND phase = 1 AND storage_revision = :storage_revision AND storage_digest = :storage_digest RETURNING tab_id;"sv)),
        .bind_wake_process = TRY(database->prepare_statement("UPDATE HibernationCandidates SET wake_boot_id = :wake_boot_id, wake_pid = :wake_pid, wake_start_time_ticks = :wake_start_time_ticks, wake_child_id = :wake_child_id, wake_pidfs_inode = :wake_pidfs_inode, wake_page_id = :wake_page_id WHERE tab_id = :tab_id AND incarnation = :incarnation AND source_generation = :source_generation AND target_generation = :target_generation AND operation_nonce = :operation_nonce AND source_boot_id = :source_boot_id AND source_pid = :source_pid AND source_start_time_ticks = :source_start_time_ticks AND source_child_id = :source_child_id AND source_pidfs_inode = :source_pidfs_inode AND source_page_id = :source_page_id AND wake_nonce = :wake_nonce AND wake_target_generation = :wake_target_generation AND storage_revision = :storage_revision AND storage_digest = :storage_digest AND phase = 2 AND wake_pid IS NULL RETURNING tab_id;"sv)),
        .clear_wake = TRY(database->prepare_statement("UPDATE HibernationCandidates SET phase = 1, wake_nonce = NULL, wake_target_generation = NULL, wake_boot_id = NULL, wake_pid = NULL, wake_start_time_ticks = NULL, wake_child_id = NULL, wake_pidfs_inode = NULL, wake_page_id = NULL WHERE tab_id = :tab_id AND incarnation = :incarnation AND source_generation = :source_generation AND target_generation = :target_generation AND operation_nonce = :operation_nonce AND source_boot_id = :source_boot_id AND source_pid = :source_pid AND source_start_time_ticks = :source_start_time_ticks AND source_child_id = :source_child_id AND source_pidfs_inode = :source_pidfs_inode AND source_page_id = :source_page_id AND wake_nonce = :wake_nonce AND wake_target_generation = :wake_target_generation AND storage_revision = :storage_revision AND storage_digest = :storage_digest AND phase = 2 AND wake_pid IS NULL RETURNING tab_id;"sv)),
        .recover_bound_wake = TRY(database->prepare_statement("UPDATE HibernationCandidates SET phase = 1, wake_nonce = NULL, wake_target_generation = NULL, wake_boot_id = NULL, wake_pid = NULL, wake_start_time_ticks = NULL, wake_child_id = NULL, wake_pidfs_inode = NULL, wake_page_id = NULL WHERE tab_id = :tab_id AND incarnation = :incarnation AND source_generation = :source_generation AND target_generation = :target_generation AND operation_nonce = :operation_nonce AND source_boot_id = :source_boot_id AND source_pid = :source_pid AND source_start_time_ticks = :source_start_time_ticks AND source_child_id = :source_child_id AND source_pidfs_inode = :source_pidfs_inode AND source_page_id = :source_page_id AND wake_nonce = :wake_nonce AND wake_target_generation = :wake_target_generation AND wake_boot_id = :wake_boot_id AND wake_pid = :wake_pid AND wake_start_time_ticks = :wake_start_time_ticks AND wake_child_id = :wake_child_id AND wake_pidfs_inode = :wake_pidfs_inode AND wake_page_id = :wake_page_id AND storage_revision = :storage_revision AND storage_digest = :storage_digest AND phase = 2 RETURNING tab_id;"sv)),
        .complete_wake = TRY(database->prepare_statement("DELETE FROM HibernationCandidates WHERE tab_id = :tab_id AND incarnation = :incarnation AND source_generation = :source_generation AND target_generation = :target_generation AND operation_nonce = :operation_nonce AND source_boot_id = :source_boot_id AND source_pid = :source_pid AND source_start_time_ticks = :source_start_time_ticks AND source_child_id = :source_child_id AND source_pidfs_inode = :source_pidfs_inode AND source_page_id = :source_page_id AND wake_nonce = :wake_nonce AND wake_target_generation = :wake_target_generation AND wake_boot_id = :wake_boot_id AND wake_pid = :wake_pid AND wake_start_time_ticks = :wake_start_time_ticks AND wake_child_id = :wake_child_id AND wake_pidfs_inode = :wake_pidfs_inode AND wake_page_id = :wake_page_id AND storage_revision = :storage_revision AND storage_digest = :storage_digest AND phase = 2 RETURNING tab_id;"sv)),
        .delete_candidate = TRY(database->prepare_statement("DELETE FROM HibernationCandidates WHERE tab_id = :tab_id AND incarnation = :incarnation RETURNING tab_id;"sv)),
        .select_any = TRY(database->prepare_statement("SELECT 1 FROM HibernationCandidates LIMIT 1;"sv)),
        .select_candidate_page = TRY(database->prepare_statement("SELECT tab_id, incarnation FROM HibernationCandidates WHERE :initial_page = 1 OR tab_id > :after_tab_id ORDER BY tab_id LIMIT :limit;"sv)),
        .update_candidate_storage = TRY(database->prepare_statement("UPDATE HibernationCandidates SET storage_revision = :new_storage_revision, storage_payload = :new_storage_payload, storage_digest = :new_storage_digest WHERE tab_id = :tab_id AND incarnation = :incarnation AND source_generation = :source_generation AND target_generation = :target_generation AND operation_nonce = :operation_nonce AND source_boot_id = :source_boot_id AND source_pid = :source_pid AND source_start_time_ticks = :source_start_time_ticks AND source_child_id = :source_child_id AND source_pidfs_inode = :source_pidfs_inode AND source_page_id = :source_page_id AND phase = :phase AND storage_revision = :storage_revision AND storage_digest = :storage_digest RETURNING tab_id;"sv)),
    };
    return adopt_nonnull_ref_or_enomem(new (nothrow) HibernationJournal(move(database), move(snapshot_statements), statements));
}

ErrorOr<void> HibernationJournal::validate_ticket(HibernationCandidateTicket const& ticket) const
{
    return Hub::validate_ticket(ticket);
}

ErrorOr<void> HibernationJournal::begin_release(Badge<HibernationCoordinator>, HibernationCandidateTicket const& ticket, WebView::SessionStorageSnapshot const& storage, WebView::SessionHistorySnapshot const& history, HTTP::Cookie::SameSiteStatus same_site_status)
{
    TRY(validate_ticket(ticket));
    TRY(validate_same_site_status(same_site_status));
    if (storage.payload.is_empty() || storage.payload.size() > WebView::SessionStorageSnapshot::maximum_serialized_bytes || storage.digest.is_empty())
        return Error::from_string_literal("Invalid hibernation sessionStorage snapshot");
    (void)TRY(WebView::StorageJar::create_from_session_storage_snapshot(storage));
    TRY(Ladybird::validate_session_history_snapshot_storable(history));
    if (history.current_used_step_index >= history.used_steps.size())
        return Error::from_string_literal("Hibernation history has no current used step");

    return m_database->transaction([&]() -> ErrorOr<void> {
        TRY(m_database->try_execute_bound_statement(m_statements.insert_anchor, [&](auto& bind) -> ErrorOr<void> { return bind("tab_id"sv, ticket.logical_tab.tab_id); }));
        TRY(m_database->try_execute_bound_statement(m_statements.insert_candidate, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind_ticket(bind, ticket));
            TRY(bind("storage_payload"sv, storage.payload.bytes()));
            TRY(bind("storage_digest"sv, storage.digest));
            TRY(bind("history_index"sv, static_cast<i64>(history.current_used_step_index)));
            return bind("same_site_status"sv, to_underlying(same_site_status));
        }));
        return Ladybird::store_session_history_snapshot(*m_database, m_snapshot_statements, ticket.logical_tab.tab_id, history);
    });
}

ErrorOr<void> HibernationJournal::finish_release(Badge<HibernationCoordinator>, HibernationCandidateTicket const& ticket)
{
    TRY(validate_ticket(ticket));
    return m_database->transaction([&]() -> ErrorOr<void> {
        size_t changed = 0;
        TRY(m_database->try_execute_bound_statement(m_statements.update_phase, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind("phase"sv, to_underlying(HibernationCandidatePhase::Hibernated)));
            TRY(bind_ticket(bind, ticket));
            return bind("expected_phase"sv, to_underlying(HibernationCandidatePhase::AwaitingRelease));
        }, [&](Database::ResultRow&) -> ErrorOr<void> { ++changed; return {}; }));
        if (changed != 1)
            return Error::from_string_literal("Hibernation release ticket is stale");
        return {};
    });
}

ErrorOr<Optional<HibernationCandidate>> HibernationJournal::load(WebView::LogicalTabIdentity const& identity) const
{
    if (!identity.is_valid())
        return Error::from_string_literal("Invalid logical tab identity for candidate lookup");
    Optional<HibernationCandidate> candidate;
    TRY(m_database->transaction([&]() -> ErrorOr<void> {
        TRY(m_database->try_execute_bound_statement(m_statements.select_candidate, [&](auto& bind) -> ErrorOr<void> { return bind("tab_id"sv, identity.tab_id); }, [&](Database::ResultRow& row) -> ErrorOr<void> {
            auto stored_incarnation = TRY(row.read_text("incarnation"sv, 32));
            if (stored_incarnation != identity.incarnation)
                return Error::from_string_literal("Hibernation candidate incarnation does not match the native tab");
            HibernationCandidate value;
            value.ticket.logical_tab = identity;
            value.ticket.source_generation = static_cast<u64>(TRY(row.read_integer<i64>("source_generation"sv)));
            value.ticket.target_generation = static_cast<u64>(TRY(row.read_integer<i64>("target_generation"sv)));
            value.ticket.operation_nonce = static_cast<u64>(TRY(row.read_integer<i64>("operation_nonce"sv)));
            value.ticket.source_process.birth.boot_id = TRY(row.read_text("source_boot_id"sv, 36));
            value.ticket.source_process.birth.pid = TRY(row.read_integer<i64>("source_pid"sv));
            value.ticket.source_process.birth.start_time_ticks = static_cast<u64>(TRY(row.read_integer<i64>("source_start_time_ticks"sv)));
            value.ticket.source_process.birth.child_id = static_cast<u64>(TRY(row.read_integer<i64>("source_child_id"sv)));
            value.ticket.source_process.pidfs_inode = TRY(decode_pidfs_inode(TRY(row.read_text("source_pidfs_inode"sv, 16))));
            value.ticket.source_page_id = TRY(row.read_integer<i64>("source_page_id"sv));
            auto phase = TRY(row.read_integer<i64>("phase"sv));
            if (phase < 0 || phase > to_underlying(HibernationCandidatePhase::PendingWake))
                return Error::from_string_literal("Unknown hibernation candidate phase");
            value.phase = static_cast<HibernationCandidatePhase>(phase);
            auto storage_revision = TRY(row.read_integer<i64>("storage_revision"sv));
            if (storage_revision <= 0)
                return Error::from_string_literal("Invalid persisted hibernation storage revision");
            value.storage_revision = static_cast<u64>(storage_revision);
            value.session_storage.payload = TRY(row.read_blob("storage_payload"sv, WebView::SessionStorageSnapshot::maximum_serialized_bytes));
            value.session_storage.digest = TRY(row.read_text("storage_digest"sv, 64));
            auto history_index = TRY(row.read_integer<i64>("history_current_used_step_index"sv));
            if (history_index < 0)
                return Error::from_string_literal("Invalid persisted hibernation history index");
            value.history.current_used_step_index = static_cast<size_t>(history_index);
            auto same_site_status = TRY(row.read_integer<i64>("current_same_site_status"sv));
            if (same_site_status < 0 || same_site_status > 1)
                return Error::from_string_literal("Unknown persisted SameSite status");
            value.current_navigation_same_site_status = static_cast<HTTP::Cookie::SameSiteStatus>(same_site_status);
            auto wake_nonce = TRY(row.read_optional_integer<i64>("wake_nonce"sv));
            auto wake_target_generation = TRY(row.read_optional_integer<i64>("wake_target_generation"sv));
            if (wake_nonce.has_value()) {
                if (*wake_nonce <= 0)
                    return Error::from_string_literal("Invalid persisted wake nonce");
                value.wake_nonce = static_cast<u64>(*wake_nonce);
            }
            if (wake_target_generation.has_value()) {
                if (*wake_target_generation <= 0)
                    return Error::from_string_literal("Invalid persisted wake generation");
                value.wake_target_generation = static_cast<u64>(*wake_target_generation);
            }
            value.wake_page_id = TRY(row.read_optional_integer<i64>("wake_page_id"sv));
            auto wake_pid = TRY(row.read_optional_integer<i64>("wake_pid"sv));
            auto wake_start_ticks = TRY(row.read_optional_integer<i64>("wake_start_time_ticks"sv));
            auto wake_child_id = TRY(row.read_optional_integer<i64>("wake_child_id"sv));
            auto wake_boot = TRY(row.read_optional_text("wake_boot_id"sv, 36));
            auto wake_inode = TRY(row.read_optional_text("wake_pidfs_inode"sv, 16));
            if (value.wake_page_id.has_value() && *value.wake_page_id <= 0)
                return Error::from_string_literal("Invalid persisted wake page identity");
            if (wake_pid.has_value() || wake_start_ticks.has_value() || wake_child_id.has_value() || wake_boot.has_value() || wake_inode.has_value()) {
                if (!wake_pid.has_value() || !wake_start_ticks.has_value() || !wake_child_id.has_value() || !wake_boot.has_value() || !wake_inode.has_value() || !value.wake_page_id.has_value())
                    return Error::from_string_literal("Incomplete persisted wake process identity");
                if (*wake_pid <= 0 || *wake_start_ticks <= 0 || *wake_child_id <= 0)
                    return Error::from_string_literal("Invalid persisted wake process identity");
                value.wake_process = WebView::HibernationVerifiedProcessIdentity {
                    .birth = { .boot_id = wake_boot.release_value(), .pid = *wake_pid, .start_time_ticks = static_cast<u64>(*wake_start_ticks), .child_id = static_cast<u64>(*wake_child_id) },
                    .pidfs_inode = TRY(decode_pidfs_inode(*wake_inode)),
                };
                TRY(validate_process_identity(*value.wake_process));
            }
            if (value.phase == HibernationCandidatePhase::PendingWake) {
                if (!value.wake_nonce.has_value() || !value.wake_target_generation.has_value()
                    || value.ticket.target_generation >= static_cast<u64>(NumericLimits<i64>::max() - 1)
                    || *value.wake_target_generation != value.ticket.target_generation + 1)
                    return Error::from_string_literal("Persisted pending wake has an invalid nonce or target generation");
                if (value.wake_process.has_value() != value.wake_page_id.has_value())
                    return Error::from_string_literal("Persisted pending wake process and page bindings disagree");
            } else if (value.wake_nonce.has_value() || value.wake_target_generation.has_value() || value.wake_process.has_value() || value.wake_page_id.has_value()) {
                return Error::from_string_literal("Non-pending hibernation candidate contains wake state");
            }
            TRY(validate_ticket(value.ticket));
            (void)TRY(WebView::StorageJar::create_from_session_storage_snapshot(value.session_storage));
            value.history = TRY(Ladybird::load_session_history_snapshot(*m_database, m_snapshot_statements, identity.tab_id, value.history.current_used_step_index));
            if (value.history.current_used_step_index >= value.history.used_steps.size())
                return Error::from_string_literal("Persisted hibernation history index is out of range");
            auto current_step = value.history.used_steps[value.history.current_used_step_index];
            auto current_entry = value.history.entries.find_if([&](auto const& entry) { return entry.step == current_step; });
            if (current_entry == value.history.entries.end())
                return Error::from_string_literal("Persisted hibernation history has no current entry");
            current_entry->document_state.navigation_same_site_status = value.current_navigation_same_site_status;
            candidate = move(value);
            return {};
        }));
        return {};
    }));
    return candidate;
}

ErrorOr<HibernationWakeTicket> HibernationJournal::begin_wake(Badge<HibernationCoordinator>, WebView::LogicalTabIdentity const& identity, u64 wake_nonce)
{
    if (!identity.is_valid() || !wake_nonce || !AK::is_within_range<i64>(wake_nonce))
        return Error::from_string_literal("Invalid hibernation wake identity");
    auto candidate_or_absent = TRY(load(identity));
    if (!candidate_or_absent.has_value())
        return Error::from_string_literal("No hibernation candidate exists for this logical tab");
    auto candidate = candidate_or_absent.release_value();
    if (candidate.phase != HibernationCandidatePhase::Hibernated || candidate.ticket.target_generation >= static_cast<u64>(NumericLimits<i64>::max() - 1))
        return Error::from_string_literal("Candidate is not available for wake");
    auto target_generation = candidate.ticket.target_generation + 1;
    TRY(m_database->transaction([&]() -> ErrorOr<void> {
        size_t changed = 0;
        TRY(m_database->try_execute_bound_statement(m_statements.begin_wake, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind("wake_nonce"sv, static_cast<i64>(wake_nonce)));
            TRY(bind("wake_target_generation"sv, static_cast<i64>(target_generation)));
            TRY(bind_ticket(bind, candidate.ticket));
            TRY(bind("storage_revision"sv, static_cast<i64>(candidate.storage_revision)));
            return bind("storage_digest"sv, candidate.session_storage.digest);
        }, [&](Database::ResultRow&) -> ErrorOr<void> { ++changed; return {}; }));
        if (changed != 1)
            return Error::from_string_literal("Hibernation candidate changed before wake");
        return {};
    }));
    return HibernationWakeTicket {
        .candidate = candidate.ticket,
        .wake_nonce = wake_nonce,
        .target_generation = target_generation,
        .storage_revision = candidate.storage_revision,
        .storage_digest = candidate.session_storage.digest,
    };
}

ErrorOr<void> HibernationJournal::bind_wake_process(Badge<HibernationCoordinator>, HibernationWakeTicket const& wake, WebView::HibernationVerifiedProcessIdentity const& process, i64 page_id)
{
    TRY(validate_ticket(wake.candidate));
    TRY(validate_process_identity(process));
    if (page_id <= 0 || !wake.wake_nonce || !wake.target_generation || !wake.storage_revision || wake.storage_digest.is_empty())
        return Error::from_string_literal("Invalid bound hibernation wake process");
    auto inode = TRY(encode_pidfs_inode(process.pidfs_inode));
    size_t changed = 0;
    TRY(m_database->try_execute_bound_statement(m_statements.bind_wake_process, [&](auto& bind) -> ErrorOr<void> {
        TRY(bind("wake_boot_id"sv, process.birth.boot_id));
        TRY(bind("wake_pid"sv, process.birth.pid));
        TRY(bind("wake_start_time_ticks"sv, static_cast<i64>(process.birth.start_time_ticks)));
        TRY(bind("wake_child_id"sv, static_cast<i64>(process.birth.child_id)));
        TRY(bind("wake_pidfs_inode"sv, inode));
        TRY(bind("wake_page_id"sv, page_id));
        TRY(bind_ticket(bind, wake.candidate));
        TRY(bind("wake_nonce"sv, static_cast<i64>(wake.wake_nonce)));
        TRY(bind("wake_target_generation"sv, static_cast<i64>(wake.target_generation)));
        TRY(bind("storage_revision"sv, static_cast<i64>(wake.storage_revision)));
        return bind("storage_digest"sv, wake.storage_digest);
    }, [&](Database::ResultRow&) -> ErrorOr<void> { ++changed; return {}; }));
    if (changed != 1)
        return Error::from_string_literal("Hibernation wake ticket changed before process binding");
    return {};
}

ErrorOr<void> HibernationJournal::abort_wake(Badge<HibernationCoordinator>, HibernationWakeTicket const& wake)
{
    size_t changed = 0;
    TRY(m_database->transaction([&]() -> ErrorOr<void> {
        TRY(m_database->try_execute_bound_statement(m_statements.clear_wake, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind_ticket(bind, wake.candidate));
            TRY(bind("wake_nonce"sv, static_cast<i64>(wake.wake_nonce)));
            TRY(bind("wake_target_generation"sv, static_cast<i64>(wake.target_generation)));
            TRY(bind("storage_revision"sv, static_cast<i64>(wake.storage_revision)));
            return bind("storage_digest"sv, wake.storage_digest);
        }, [&](Database::ResultRow&) -> ErrorOr<void> { ++changed; return {}; }));
        if (changed != 1)
            return Error::from_string_literal("Only an unbound exact pending wake can be aborted directly");
        return {};
    }));
    return {};
}


ErrorOr<void> HibernationJournal::recover_bound_wake_after_terminal(Badge<HibernationCoordinator>, HibernationCandidate const& candidate)
{
    TRY(validate_ticket(candidate.ticket));
    if (candidate.phase != HibernationCandidatePhase::PendingWake || !candidate.wake_nonce.has_value()
        || !candidate.wake_target_generation.has_value() || !candidate.wake_process.has_value() || !candidate.wake_page_id.has_value())
        return Error::from_string_literal("Only an exact bound pending wake can be recovered after terminal proof");
    TRY(validate_process_identity(*candidate.wake_process));
    auto inode = TRY(encode_pidfs_inode(candidate.wake_process->pidfs_inode));
    size_t changed = 0;
    TRY(m_database->transaction([&]() -> ErrorOr<void> {
        TRY(m_database->try_execute_bound_statement(m_statements.recover_bound_wake, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind_ticket(bind, candidate.ticket));
            TRY(bind("wake_nonce"sv, static_cast<i64>(*candidate.wake_nonce)));
            TRY(bind("wake_target_generation"sv, static_cast<i64>(*candidate.wake_target_generation)));
            TRY(bind("wake_boot_id"sv, candidate.wake_process->birth.boot_id));
            TRY(bind("wake_pid"sv, candidate.wake_process->birth.pid));
            TRY(bind("wake_start_time_ticks"sv, static_cast<i64>(candidate.wake_process->birth.start_time_ticks)));
            TRY(bind("wake_child_id"sv, static_cast<i64>(candidate.wake_process->birth.child_id)));
            TRY(bind("wake_pidfs_inode"sv, inode));
            TRY(bind("wake_page_id"sv, *candidate.wake_page_id));
            TRY(bind("storage_revision"sv, static_cast<i64>(candidate.storage_revision)));
            return bind("storage_digest"sv, candidate.session_storage.digest);
        }, [&](Database::ResultRow&) -> ErrorOr<void> { ++changed; return {}; }));
        if (changed != 1)
            return Error::from_string_literal("The bound wake changed before terminal recovery");
        return {};
    }));
    return {};
}

ErrorOr<void> HibernationJournal::complete_wake(Badge<HibernationCoordinator>, HibernationWakeTicket const& wake, WebView::HibernationVerifiedProcessIdentity const& process, i64 page_id)
{
    TRY(validate_ticket(wake.candidate));
    TRY(validate_process_identity(process));
    if (page_id <= 0 || !wake.wake_nonce || !wake.target_generation)
        return Error::from_string_literal("Invalid exact completed wake identity");
    auto inode = TRY(encode_pidfs_inode(process.pidfs_inode));
    return m_database->transaction([&]() -> ErrorOr<void> {
        size_t changed = 0;
        TRY(m_database->try_execute_bound_statement(m_statements.complete_wake, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind_ticket(bind, wake.candidate));
            TRY(bind("wake_nonce"sv, static_cast<i64>(wake.wake_nonce)));
            TRY(bind("wake_target_generation"sv, static_cast<i64>(wake.target_generation)));
            TRY(bind("wake_boot_id"sv, process.birth.boot_id));
            TRY(bind("wake_pid"sv, process.birth.pid));
            TRY(bind("wake_start_time_ticks"sv, static_cast<i64>(process.birth.start_time_ticks)));
            TRY(bind("wake_child_id"sv, static_cast<i64>(process.birth.child_id)));
            TRY(bind("wake_pidfs_inode"sv, inode));
            TRY(bind("wake_page_id"sv, page_id));
            TRY(bind("storage_revision"sv, static_cast<i64>(wake.storage_revision)));
            return bind("storage_digest"sv, wake.storage_digest);
        }, [&](Database::ResultRow&) -> ErrorOr<void> { ++changed; return {}; }));
        if (changed != 1)
            return Error::from_string_literal("The exact bound wake is stale or its candidate changed");
        TRY(Ladybird::delete_session_history_snapshot(*m_database, m_snapshot_statements, wake.candidate.logical_tab.tab_id));
        return {};
    });
}

ErrorOr<void> HibernationJournal::forget(Badge<HibernationCoordinator>, WebView::LogicalTabIdentity const& identity)
{
    return forget_impl(identity);
}

ErrorOr<void> HibernationJournal::forget(Badge<Application>, WebView::LogicalTabIdentity const& identity)
{
    return forget_impl(identity);
}

ErrorOr<void> HibernationJournal::clear_session_storage_accessed_since(Badge<Application>, UnixDateTime since)
{
    // Page candidate identities so a large profile never requires hydrating every history/storage snapshot at
    // once. Each page is collected before its rows are updated, keeping the query cursor independent of writes.
    constexpr i64 page_size = 32;
    i64 after_tab_id = NumericLimits<i64>::min();
    for (;;) {
        Vector<WebView::LogicalTabIdentity> identities;
        TRY(m_database->transaction([&]() -> ErrorOr<void> {
            TRY(m_database->try_execute_bound_statement(m_statements.select_candidate_page, [&](auto& bind) -> ErrorOr<void> {
                TRY(bind("initial_page"sv, after_tab_id == NumericLimits<i64>::min() ? 1 : 0));
                TRY(bind("after_tab_id"sv, after_tab_id));
                return bind("limit"sv, page_size);
            }, [&](Database::ResultRow& row) -> ErrorOr<void> {
                auto tab_id = TRY(row.read_integer<i64>("tab_id"sv));
                if (tab_id <= after_tab_id)
                    return Error::from_string_literal("Hibernation candidate page is not strictly ordered");
                auto incarnation = TRY(row.read_text("incarnation"sv, 32));
                WebView::LogicalTabIdentity identity { tab_id, move(incarnation) };
                if (!identity.is_valid())
                    return Error::from_string_literal("Hibernation candidate has an invalid logical identity");
                identities.append(move(identity));
                return {};
            }));
            return {};
        }));
        if (identities.is_empty())
            return {};

        for (auto const& identity : identities) {
            auto candidate = TRY(load(identity));
            // A concurrent explicit close may have removed the candidate since the page was read.
            if (!candidate.has_value())
                continue;

            auto jar = TRY(WebView::StorageJar::create_from_session_storage_snapshot(candidate->session_storage));
            jar->remove_items_accessed_since(since);
            auto updated_snapshot = TRY(jar->snapshot_session_storage());
            if (updated_snapshot.digest == candidate->session_storage.digest
                && updated_snapshot.payload.bytes() == candidate->session_storage.payload.bytes())
                continue;
            if (candidate->storage_revision >= static_cast<u64>(NumericLimits<i64>::max()))
                return Error::from_string_literal("Hibernation session storage revision is exhausted");

            TRY(m_database->transaction([&]() -> ErrorOr<void> {
                size_t changed = 0;
                TRY(m_database->try_execute_bound_statement(m_statements.update_candidate_storage, [&](auto& bind) -> ErrorOr<void> {
                    TRY(bind_ticket(bind, candidate->ticket));
                    TRY(bind("phase"sv, to_underlying(candidate->phase)));
                    TRY(bind("storage_revision"sv, static_cast<i64>(candidate->storage_revision)));
                    TRY(bind("storage_digest"sv, candidate->session_storage.digest));
                    TRY(bind("new_storage_revision"sv, static_cast<i64>(candidate->storage_revision + 1)));
                    TRY(bind("new_storage_payload"sv, updated_snapshot.payload.bytes()));
                    return bind("new_storage_digest"sv, updated_snapshot.digest);
                }, [&](Database::ResultRow&) -> ErrorOr<void> { ++changed; return {}; }));
                if (changed != 1)
                    return Error::from_string_literal("Hibernation session storage changed during data clearing");
                return {};
            }));
        }
        after_tab_id = identities.last().tab_id;
        if (identities.size() < static_cast<size_t>(page_size))
            return {};
    }
}

ErrorOr<void> HibernationJournal::forget_impl(WebView::LogicalTabIdentity const& identity)
{
    if (!identity.is_valid())
        return Error::from_string_literal("Invalid logical tab identity for hibernation forget");
    return m_database->transaction([&]() -> ErrorOr<void> {
        size_t deleted = 0;
        TRY(m_database->try_execute_bound_statement(m_statements.delete_candidate, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind("tab_id"sv, identity.tab_id));
            return bind("incarnation"sv, identity.incarnation);
        }, [&](Database::ResultRow&) -> ErrorOr<void> { ++deleted; return {}; }));
        if (deleted != 1)
            return {};
        auto statement = TRY(m_database->prepare_statement("DELETE FROM SessionTabs WHERE id = :tab_id;"sv));
        TRY(m_database->try_execute_bound_statement(statement, [&](auto& bind) -> ErrorOr<void> { return bind("tab_id"sv, identity.tab_id); }));
        return {};
    });
}

ErrorOr<bool> HibernationJournal::has_candidates() const
{
    bool found = false;
    TRY(m_database->try_execute_bound_statement(m_statements.select_any, [](auto&) -> ErrorOr<void> { return {}; }, [&](Database::ResultRow&) -> ErrorOr<void> { found = true; return {}; }));
    return found;
}

}
