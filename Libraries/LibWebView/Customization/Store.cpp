/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonArray.h>
#include <AK/JsonParser.h>
#include <AK/JsonValue.h>
#include <AK/NumericLimits.h>
#include <LibDatabase/Database.h>
#include <LibDatabase/ResultRow.h>
#include <LibWebView/Customization/Store.h>

namespace WebView::Customization {

static constexpr u32 SCHEMA_VERSION = 3;
static constexpr size_t MAX_INSTALLATIONS = 10'000;
static constexpr size_t MAX_PAGE_SIZE = 500;
static constexpr size_t MAX_ID_BYTES = 128;
static constexpr size_t MAX_NAME_BYTES = 512;
static constexpr size_t MAX_VERSION_BYTES = 128;
static constexpr size_t MAX_SOURCE_BYTES = 2 * 1024 * 1024;
static constexpr size_t MAX_METADATA_BYTES = 64 * 1024;
static constexpr size_t MAX_VALUE_KEY_BYTES = 1024;
static constexpr size_t MAX_VALUE_BYTES = 1024 * 1024;
static constexpr size_t MAX_VALUES_PER_INSTALLATION = 10'000;
static constexpr size_t MAX_VALUE_BYTES_PER_INSTALLATION = 16 * 1024 * 1024;
static constexpr i64 MAX_VALUE_REVISION = NumericLimits<i64>::max();
static constexpr i64 MAX_INSTALLATION_REVISION = NumericLimits<u32>::max();

static Error invalid_input()
{
    return Error::from_string_literal("Invalid customization store input");
}

static bool valid_id(StringView id)
{
    if (id.is_empty() || id.length() > MAX_ID_BYTES)
        return false;
    for (auto ch : id.bytes()) {
        if (!((ch >= 'a' && ch <= 'z') || (ch >= 'A' && ch <= 'Z') || (ch >= '0' && ch <= '9') || ch == '-' || ch == '_'))
            return false;
    }
    return true;
}

static ErrorOr<String> serialize_string_list(Vector<String> const& values)
{
    if (values.size() > 256)
        return invalid_input();
    JsonArray array;
    for (auto const& value : values) {
        if (value.is_empty() || value.bytes().size() > 2048)
            return invalid_input();
        TRY(array.append(JsonValue(value)));
    }
    auto serialized = array.serialized();
    if (serialized.bytes().size() > MAX_METADATA_BYTES)
        return invalid_input();
    return serialized;
}

static ErrorOr<Vector<String>> parse_string_list(StringView source)
{
    auto parsed = TRY(JsonParser::parse(source));
    if (!parsed.is_array())
        return invalid_input();
    Vector<String> result;
    parsed.as_array().for_each([&](auto const& item) {
        if (!item.is_string())
            return;
        result.append(item.as_string());
    });
    if (result.size() != parsed.as_array().size() || result.size() > 256)
        return invalid_input();
    return result;
}

static ErrorOr<void> validate_provenance_json(StringView source)
{
    if (source.is_empty() || source.bytes().size() > MAX_METADATA_BYTES)
        return invalid_input();
    auto parsed = TRY(JsonParser::parse(source));
    if (!parsed.is_object())
        return invalid_input();
    return {};
}

static ErrorOr<void> validate(Installation const& installation)
{
    if (!valid_id(installation.id) || installation.name.is_empty() || installation.name.bytes().size() > MAX_NAME_BYTES || installation.version.bytes().size() > MAX_VERSION_BYTES || installation.source.bytes().size() > MAX_SOURCE_BYTES)
        return invalid_input();
    if (installation.kind != Kind::Script && installation.kind != Kind::Style)
        return invalid_input();
    (void)TRY(serialize_string_list(installation.grants));
    (void)TRY(serialize_string_list(installation.dependencies));
    TRY(validate_provenance_json(installation.provenance_json));
    return {};
}

ErrorOr<Database::MigrationOutcome> Store::migrate_schema(Database::Database& database, Database::MigrationMode mode)
{
    auto migrations = to_array<Database::Migration>({
        {
            .version = 1,
            .sql = R"#(
                CREATE TABLE IF NOT EXISTS CustomizationInstallations (
                    id TEXT PRIMARY KEY,
                    active_revision INTEGER NOT NULL DEFAULT 0
                );
                CREATE TABLE IF NOT EXISTS CustomizationRevisions (
                    id TEXT NOT NULL,
                    revision INTEGER NOT NULL,
                    kind INTEGER NOT NULL,
                    name TEXT NOT NULL,
                    version TEXT NOT NULL,
                    source TEXT NOT NULL,
                    grants_json TEXT NOT NULL,
                    dependencies_json TEXT NOT NULL,
                    item_order INTEGER NOT NULL,
                    enabled INTEGER NOT NULL,
                    local_edits INTEGER NOT NULL,
                    staged INTEGER NOT NULL,
                    PRIMARY KEY (id, revision),
                    FOREIGN KEY (id) REFERENCES CustomizationInstallations(id) ON DELETE CASCADE
                );
                CREATE TABLE IF NOT EXISTS CustomizationValues (
                    id TEXT NOT NULL,
                    key TEXT NOT NULL,
                    data TEXT NOT NULL,
                    revision INTEGER NOT NULL,
                    PRIMARY KEY (id, key),
                    FOREIGN KEY (id) REFERENCES CustomizationInstallations(id) ON DELETE CASCADE
                );
                CREATE INDEX IF NOT EXISTS CustomizationRevisionStage ON CustomizationRevisions(id, staged, revision);
            )#"sv,
        },
        {
            .version = 2,
            .sql = "ALTER TABLE CustomizationRevisions ADD COLUMN provenance_json TEXT NOT NULL DEFAULT '{}'"sv,
        },
        {
            .version = 3,
            .sql = R"#(
                ALTER TABLE CustomizationInstallations ADD COLUMN next_revision INTEGER NOT NULL DEFAULT 1;
                UPDATE CustomizationInstallations
                SET next_revision = COALESCE((
                    SELECT CASE
                        WHEN MAX(revision) >= 4294967295 THEN 4294967296
                        ELSE COALESCE(MAX(revision), 0) + 1
                    END
                    FROM CustomizationRevisions
                    WHERE CustomizationRevisions.id = CustomizationInstallations.id
                ), 1);
            )#"sv,
        },
    });
    return database.migrate("Customization"sv, migrations, mode);
}

ErrorOr<NonnullOwnPtr<Store>> Store::create(NonnullRefPtr<Database::Database> database)
{
    TRY(database->set_busy_timeout(250));
    return adopt_own(*new Store { move(database) });
}

Store::Store(NonnullRefPtr<Database::Database> database)
    : m_database(move(database))
{
}

static ErrorOr<u32> stage_install_in_transaction(Database::Database& database, Installation const& installation)
{
    auto grants = TRY(serialize_string_list(installation.grants));
    auto dependencies = TRY(serialize_string_list(installation.dependencies));
    auto exists = TRY(database.prepare_statement("SELECT COUNT(*) AS count FROM CustomizationInstallations;"sv));
    auto count = TRY(database.try_execute_bound_statement_one<u32>(exists, [](auto&) -> ErrorOr<void> { return {}; }, [](Database::ResultRow& row) { return row.read_integer<u32>("count"sv); }));
    if (count >= MAX_INSTALLATIONS) {
        auto exists_statement = TRY(database.prepare_statement("SELECT 1 AS found FROM CustomizationInstallations WHERE id = :id;"sv));
        bool already_exists = false;
        TRY(database.try_execute_bound_statement(exists_statement, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, installation.id); }, [&](Database::ResultRow&) -> ErrorOr<void> { already_exists = true; return {}; }));
        if (!already_exists)
            return invalid_input();
    }
    auto ensure = TRY(database.prepare_statement("INSERT INTO CustomizationInstallations (id) VALUES (:id) ON CONFLICT(id) DO NOTHING;"sv));
    TRY(database.try_execute_bound_statement(ensure, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, installation.id); }));
    auto active_kind_query = TRY(database.prepare_statement(R"#(
        SELECT r.kind FROM CustomizationInstallations AS i
        JOIN CustomizationRevisions AS r ON r.id = i.id AND r.revision = i.active_revision
        WHERE i.id = :id AND i.active_revision > 0;
    )#"sv));
    Optional<i64> active_kind;
    TRY(database.try_execute_bound_statement(active_kind_query, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, installation.id); }, [&](Database::ResultRow& row) -> ErrorOr<void> {
        active_kind = TRY(row.read_integer<i64>("kind"sv));
        return {}; }));
    if (active_kind.has_value() && *active_kind != static_cast<i64>(installation.kind))
        return Error::from_string_literal("Installation kind cannot change");
    auto next_revision = TRY(database.prepare_statement("SELECT next_revision FROM CustomizationInstallations WHERE id = :id;"sv));
    auto revision = TRY(database.try_execute_bound_statement_one<i64>(next_revision, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, installation.id); }, [](Database::ResultRow& row) { return row.read_integer<i64>("next_revision"sv); }));
    if (revision <= 0 || revision > MAX_INSTALLATION_REVISION)
        return Error::from_string_literal("Customization installation revision limit reached");
    auto reserve_revision = TRY(database.prepare_statement("UPDATE CustomizationInstallations SET next_revision = :next_revision WHERE id = :id;"sv));
    TRY(database.try_execute_bound_statement(reserve_revision, [&](auto& bind) -> ErrorOr<void> { TRY(bind("next_revision"sv, revision + 1)); return bind("id"sv, installation.id); }));
    auto delete_pending = TRY(database.prepare_statement("DELETE FROM CustomizationRevisions WHERE id = :id AND staged = 1;"sv));
    TRY(database.try_execute_bound_statement(delete_pending, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, installation.id); }));
    auto insert = TRY(database.prepare_statement(R"#(
            INSERT INTO CustomizationRevisions (id, revision, kind, name, version, source, grants_json, dependencies_json, item_order, enabled, local_edits, staged, provenance_json)
            VALUES (:id, :revision, :kind, :name, :version, :source, :grants, :dependencies, :item_order, :enabled, :local_edits, 1, :provenance);
        )#"sv));
    TRY(database.try_execute_bound_statement(insert, [&](auto& bind) -> ErrorOr<void> {
        TRY(bind("id"sv, installation.id));
        TRY(bind("revision"sv, revision));
        TRY(bind("kind"sv, static_cast<i64>(installation.kind)));
        TRY(bind("name"sv, installation.name));
        TRY(bind("version"sv, installation.version));
        TRY(bind("source"sv, installation.source));
        TRY(bind("provenance"sv, installation.provenance_json));
        TRY(bind("grants"sv, grants));
        TRY(bind("dependencies"sv, dependencies));
        TRY(bind("item_order"sv, installation.order));
        TRY(bind("enabled"sv, installation.enabled));
        TRY(bind("local_edits"sv, installation.has_local_edits));
        return {};
    }));
    return static_cast<u32>(revision);
}

ErrorOr<u32> Store::stage_install(Installation const& installation)
{
    TRY(validate(installation));
    u32 staged_revision = 0;
    TRY(m_database->transaction([&]() -> ErrorOr<void> {
        staged_revision = TRY(stage_install_in_transaction(*m_database, installation));
        return {};
    }));
    return staged_revision;
}

ErrorOr<void> Store::promote_staged(StringView id, u32 expected_staged_revision, Optional<u32> expected_active_revision, bool allow_overwrite_local_edits)
{
    if (!valid_id(id) || expected_staged_revision == 0 || (expected_active_revision.has_value() && *expected_active_revision == 0))
        return invalid_input();
    auto id_string = TRY(String::from_utf8(id));
    return m_database->transaction([&]() -> ErrorOr<void> {
        auto statement = TRY(m_database->prepare_statement(R"#(
            SELECT active_revision, local_edits FROM CustomizationInstallations AS i
            LEFT JOIN CustomizationRevisions AS r ON r.id = i.id AND r.revision = i.active_revision
            WHERE i.id = :id;
        )#"sv));
        struct State {
            i64 active;
            bool local_edits;
        };
        auto state = TRY(m_database->try_execute_bound_statement_one<State>(statement, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, id_string); }, [](Database::ResultRow& row) -> ErrorOr<State> { return State { TRY(row.read_integer<i64>("active_revision"sv)), TRY(row.read_optional_integer<i64>("local_edits"sv)).value_or(0) != 0 }; }));
        auto staged_query = TRY(m_database->prepare_statement("SELECT revision FROM CustomizationRevisions WHERE id = :id AND staged = 1 ORDER BY revision DESC LIMIT 1;"sv));
        auto staged_revision = TRY(m_database->try_execute_bound_statement_one<i64>(staged_query, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, id_string); }, [](Database::ResultRow& row) { return row.read_integer<i64>("revision"sv); }));
        auto expected_active = expected_active_revision.value_or(0);
        if (state.active != expected_active)
            return Error::from_string_literal("Active customization revision changed during review");
        if (staged_revision != static_cast<i64>(expected_staged_revision))
            return Error::from_string_literal("Staged customization revision changed during review");
        if (state.active > 0 && state.local_edits && !allow_overwrite_local_edits)
            return Error::from_string_literal("Promotion would overwrite local edits");
        auto update_installation = TRY(m_database->prepare_statement("UPDATE CustomizationInstallations SET active_revision = :revision WHERE id = :id;"sv));
        TRY(m_database->try_execute_bound_statement(update_installation, [&](auto& bind) -> ErrorOr<void> { TRY(bind("revision"sv, staged_revision)); return bind("id"sv, id_string); }));
        auto update_revision = TRY(m_database->prepare_statement("UPDATE CustomizationRevisions SET staged = 0 WHERE id = :id AND revision = :revision;"sv));
        TRY(m_database->try_execute_bound_statement(update_revision, [&](auto& bind) -> ErrorOr<void> { TRY(bind("id"sv, id_string)); return bind("revision"sv, staged_revision); }));
        return {};
    });
}

ErrorOr<void> Store::remove_installation(StringView id)
{
    if (!valid_id(id))
        return invalid_input();
    auto id_string = TRY(String::from_utf8(id));
    return m_database->transaction([&]() -> ErrorOr<void> {
        auto exists = TRY(m_database->prepare_statement("SELECT 1 AS found FROM CustomizationInstallations WHERE id = :id;"sv));
        auto found = TRY(m_database->try_execute_bound_statement_one<bool>(exists, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, id_string); }, [](Database::ResultRow&) -> ErrorOr<bool> { return true; }));
        if (!found)
            return Error::from_string_literal("Customization installation does not exist");

        auto delete_rows = [&](StringView sql) -> ErrorOr<void> {
            auto remove = TRY(m_database->prepare_statement(sql));
            return m_database->try_execute_bound_statement(remove, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, id_string); });
        };
        TRY(delete_rows("DELETE FROM CustomizationValues WHERE id = :id;"sv));
        TRY(delete_rows("DELETE FROM CustomizationRevisions WHERE id = :id;"sv));
        TRY(delete_rows("DELETE FROM CustomizationInstallations WHERE id = :id;"sv));
        return {};
    });
}

ErrorOr<void> Store::rollback(StringView id)
{
    if (!valid_id(id))
        return invalid_input();
    auto id_string = TRY(String::from_utf8(id));
    return m_database->transaction([&]() -> ErrorOr<void> {
        auto query = TRY(m_database->prepare_statement(R"#(
            SELECT MAX(revision) AS revision FROM CustomizationRevisions
            WHERE id = :id AND revision < (SELECT active_revision FROM CustomizationInstallations WHERE id = :id) AND staged = 0;
        )#"sv));
        auto previous = TRY(m_database->try_execute_bound_statement_one<Optional<i64>>(query, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, id_string); }, [](Database::ResultRow& row) { return row.read_optional_integer<i64>("revision"sv); }));
        if (!previous.has_value())
            return Error::from_string_literal("No previous customization revision");
        auto update = TRY(m_database->prepare_statement("UPDATE CustomizationInstallations SET active_revision = :revision WHERE id = :id;"sv));
        TRY(m_database->try_execute_bound_statement(update, [&](auto& bind) -> ErrorOr<void> { TRY(bind("revision"sv, *previous)); return bind("id"sv, id_string); }));
        return {};
    });
}

ErrorOr<void> Store::set_enabled(StringView id, bool enabled)
{
    if (!valid_id(id))
        return invalid_input();
    auto id_string = TRY(String::from_utf8(id));
    return m_database->transaction([&]() -> ErrorOr<void> {
        auto exists = TRY(m_database->prepare_statement(R"#(
            SELECT 1 AS found FROM CustomizationInstallations WHERE id = :id AND active_revision > 0;
        )#"sv));
        bool found = false;
        TRY(m_database->try_execute_bound_statement(exists, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, id_string); }, [&](Database::ResultRow&) -> ErrorOr<void> { found = true; return {}; }));
        if (!found)
            return Error::from_string_literal("Customization installation is not active");
        auto statement = TRY(m_database->prepare_statement(R"#(
            UPDATE CustomizationRevisions SET enabled = :enabled
            WHERE id = :id AND revision = (SELECT active_revision FROM CustomizationInstallations WHERE id = :id);
        )#"sv));
        return m_database->try_execute_bound_statement(statement, [&](auto& bind) -> ErrorOr<void> { TRY(bind("enabled"sv, enabled)); return bind("id"sv, id_string); });
    });
}

ErrorOr<Vector<Summary>> Store::list_installations(size_t offset, size_t limit)
{
    if (limit == 0 || limit > MAX_PAGE_SIZE || offset > MAX_INSTALLATIONS)
        return invalid_input();
    auto statement = TRY(m_database->prepare_statement(R"#(
        SELECT i.id, r.kind, r.name, r.version, r.item_order, r.enabled, r.local_edits, i.active_revision
        FROM CustomizationInstallations AS i JOIN CustomizationRevisions AS r ON r.id = i.id AND r.revision = i.active_revision
        ORDER BY r.item_order, i.id LIMIT :limit OFFSET :offset;
    )#"sv));
    return m_database->try_collect_bound_statement<Summary>(statement, limit, [&](auto& bind) -> ErrorOr<void> { TRY(bind("limit"sv, static_cast<i64>(limit))); return bind("offset"sv, static_cast<i64>(offset)); }, [](Database::ResultRow& row) -> ErrorOr<Summary> {
        auto kind = TRY(row.read_integer<i64>("kind"sv));
        if (kind < 0 || kind > 1) return invalid_input();
        return Summary { TRY(row.read_text("id"sv, MAX_ID_BYTES)), static_cast<Kind>(kind), TRY(row.read_text("name"sv, MAX_NAME_BYTES)), TRY(row.read_text("version"sv, MAX_VERSION_BYTES)), TRY(row.read_integer<i64>("item_order"sv)), TRY(row.read_bool("enabled"sv)), TRY(row.read_bool("local_edits"sv)), TRY(row.read_integer<u32>("active_revision"sv)) }; });
}

ErrorOr<Optional<RevisionedInstallation>> Store::revisioned_installation(StringView id, bool pending)
{
    if (!valid_id(id))
        return invalid_input();
    auto id_string = TRY(String::from_utf8(id));
    auto statement = TRY(m_database->prepare_statement(R"#(
        SELECT r.revision, i.active_revision, r.kind, r.name, r.version, r.source, r.provenance_json, r.grants_json, r.dependencies_json, r.item_order, r.enabled, r.local_edits
        FROM CustomizationInstallations AS i JOIN CustomizationRevisions AS r ON r.id = i.id
        WHERE i.id = :id
            AND ((:pending = 1 AND r.staged = 1) OR (:pending = 0 AND r.staged = 0 AND r.revision = i.active_revision))
        ORDER BY r.revision DESC LIMIT 1;
    )#"sv));
    Optional<RevisionedInstallation> result;
    TRY(m_database->try_execute_bound_statement(statement, [&](auto& bind) -> ErrorOr<void> { TRY(bind("id"sv, id_string)); return bind("pending"sv, pending); }, [&](Database::ResultRow& row) -> ErrorOr<void> {
        auto kind = TRY(row.read_integer<i64>("kind"sv));
        if (kind < 0 || kind > 1) return invalid_input();
        auto provenance_json = TRY(row.read_text("provenance_json"sv, MAX_METADATA_BYTES));
        TRY(validate_provenance_json(provenance_json));
        auto revision = TRY(row.read_integer<u32>("revision"sv));
        auto active_revision = TRY(row.read_integer<u32>("active_revision"sv));
        Installation installation { id_string, static_cast<Kind>(kind), TRY(row.read_text("name"sv, MAX_NAME_BYTES)), TRY(row.read_text("version"sv, MAX_VERSION_BYTES)), TRY(row.read_text("source"sv, MAX_SOURCE_BYTES)), move(provenance_json), TRY(parse_string_list(TRY(row.read_text("grants_json"sv, MAX_METADATA_BYTES)))), TRY(parse_string_list(TRY(row.read_text("dependencies_json"sv, MAX_METADATA_BYTES)))), TRY(row.read_integer<i64>("item_order"sv)), TRY(row.read_bool("enabled"sv)), TRY(row.read_bool("local_edits"sv)) };
        result = RevisionedInstallation { move(installation), revision, !pending && revision == active_revision };
        return {}; }));
    return result;
}

ErrorOr<Optional<RevisionedInstallation>> Store::active_revisioned_installation(StringView id)
{
    return revisioned_installation(id, false);
}

ErrorOr<Optional<RevisionedInstallation>> Store::pending_installation(StringView id)
{
    return revisioned_installation(id, true);
}

ErrorOr<Optional<Installation>> Store::active_installation(StringView id)
{
    auto revisioned = TRY(active_revisioned_installation(id));
    if (!revisioned.has_value())
        return Optional<Installation> {};
    return move(revisioned->installation);
}

ErrorOr<Optional<Installation>> Store::export_installation(StringView id)
{
    // Export is a structured snapshot. Callers choose their own serialization and destination.
    return active_installation(id);
}

ErrorOr<void> Store::set_value(StringView id, StringView key, StringView data)
{
    if (!valid_id(id) || key.is_empty() || key.bytes().size() > MAX_VALUE_KEY_BYTES || data.bytes().size() > MAX_VALUE_BYTES)
        return invalid_input();
    auto id_string = TRY(String::from_utf8(id));
    auto key_string = TRY(String::from_utf8(key));
    auto data_string = TRY(String::from_utf8(data));
    return m_database->transaction([&]() -> ErrorOr<void> {
        auto exists = TRY(m_database->prepare_statement("SELECT 1 AS found FROM CustomizationInstallations WHERE id = :id;"sv));
        auto found = TRY(m_database->try_execute_bound_statement_one<bool>(exists, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, id_string); }, [](Database::ResultRow&) -> ErrorOr<bool> { return true; }));
        if (!found)
            return invalid_input();
        auto quota_stmt = TRY(m_database->prepare_statement(R"#(
            SELECT COUNT(*) AS count, COALESCE(SUM(length(CAST(data AS BLOB))), 0) AS total_bytes
            FROM CustomizationValues WHERE id = :id;
        )#"sv));
        struct Quota {
            u32 count;
            i64 total_bytes;
        };
        auto quota = TRY(m_database->try_execute_bound_statement_one<Quota>(quota_stmt, [&](auto& bind) -> ErrorOr<void> { return bind("id"sv, id_string); }, [](Database::ResultRow& row) -> ErrorOr<Quota> { return Quota { TRY(row.read_integer<u32>("count"sv)), TRY(row.read_integer<i64>("total_bytes"sv)) }; }));
        auto existing_stmt = TRY(m_database->prepare_statement("SELECT length(CAST(data AS BLOB)) AS data_bytes, revision FROM CustomizationValues WHERE id = :id AND key = :key;"sv));
        Optional<i64> old_bytes;
        Optional<i64> old_revision;
        TRY(m_database->try_execute_bound_statement(existing_stmt, [&](auto& bind) -> ErrorOr<void> { TRY(bind("id"sv, id_string)); return bind("key"sv, key_string); }, [&](Database::ResultRow& row) -> ErrorOr<void> { old_bytes = TRY(row.read_integer<i64>("data_bytes"sv)); old_revision = TRY(row.read_integer<i64>("revision"sv)); return {}; }));
        auto adjusted_bytes = quota.total_bytes - old_bytes.value_or(0) + static_cast<i64>(data_string.bytes().size());
        if (adjusted_bytes > static_cast<i64>(MAX_VALUE_BYTES_PER_INSTALLATION))
            return Error::from_string_literal("Customization value storage limit exceeded");
        if (old_revision.has_value() && *old_revision >= MAX_VALUE_REVISION)
            return Error::from_string_literal("Customization value revision limit reached");
        if (quota.count >= MAX_VALUES_PER_INSTALLATION && !old_bytes.has_value())
            return Error::from_string_literal("Customization value count limit exceeded");
        auto upsert = TRY(m_database->prepare_statement(R"#(
            INSERT INTO CustomizationValues (id, key, data, revision) VALUES (:id, :key, :data, 1)
            ON CONFLICT(id, key) DO UPDATE SET data = excluded.data, revision = CustomizationValues.revision + 1;
        )#"sv));
        return m_database->try_execute_bound_statement(upsert, [&](auto& bind) -> ErrorOr<void> { TRY(bind("id"sv, id_string)); TRY(bind("key"sv, key_string)); return bind("data"sv, data_string); });
    });
}

ErrorOr<Optional<Value>> Store::get_value(StringView id, StringView key)
{
    if (!valid_id(id) || key.is_empty() || key.bytes().size() > MAX_VALUE_KEY_BYTES)
        return invalid_input();
    auto id_string = TRY(String::from_utf8(id));
    auto key_string = TRY(String::from_utf8(key));
    auto statement = TRY(m_database->prepare_statement("SELECT data, revision FROM CustomizationValues WHERE id = :id AND key = :key;"sv));
    Optional<Value> result;
    TRY(m_database->try_execute_bound_statement(statement, [&](auto& bind) -> ErrorOr<void> { TRY(bind("id"sv, id_string)); return bind("key"sv, key_string); }, [&](Database::ResultRow& row) -> ErrorOr<void> {
        result = Value { key_string, TRY(row.read_text("data"sv, MAX_VALUE_BYTES)), TRY(row.read_integer<u64>("revision"sv)) };
        return {}; }));
    return result;
}

ErrorOr<ValueKeyPage> Store::list_value_keys(StringView id, size_t offset, size_t limit)
{
    if (!valid_id(id) || limit == 0 || limit > maximum_value_page_size || offset > MAX_VALUES_PER_INSTALLATION)
        return invalid_input();
    auto id_string = TRY(String::from_utf8(id));
    auto statement = TRY(m_database->prepare_statement(R"#(
        SELECT key FROM CustomizationValues
        WHERE id = :id ORDER BY key LIMIT :limit OFFSET :offset;
    )#"sv));
    auto page = TRY(m_database->try_collect_bound_statement<String>(statement, limit + 1, [&](auto& bind) -> ErrorOr<void> {
        TRY(bind("id"sv, id_string));
        TRY(bind("limit"sv, static_cast<i64>(limit + 1)));
        return bind("offset"sv, static_cast<i64>(offset));
    }, [](Database::ResultRow& row) -> ErrorOr<String> {
        return row.read_text("key"sv, MAX_VALUE_KEY_BYTES);
    }));
    ValueKeyPage result;
    result.has_more = page.size() > limit;
    if (result.has_more)
        page.take_last();
    result.keys = move(page);
    return result;
}

ErrorOr<void> Store::remove_value(StringView id, StringView key)
{
    if (!valid_id(id) || key.is_empty() || key.bytes().size() > MAX_VALUE_KEY_BYTES)
        return invalid_input();
    auto id_string = TRY(String::from_utf8(id));
    auto key_string = TRY(String::from_utf8(key));
    auto statement = TRY(m_database->prepare_statement("DELETE FROM CustomizationValues WHERE id = :id AND key = :key;"sv));
    return m_database->try_execute_bound_statement(statement, [&](auto& bind) -> ErrorOr<void> {
        TRY(bind("id"sv, id_string));
        return bind("key"sv, key_string);
    });
}

ErrorOr<void> Store::stage_import(Vector<Installation> const& installations)
{
    if (installations.is_empty() || installations.size() > MAX_INSTALLATIONS)
        return invalid_input();
    HashTable<String> ids;
    for (auto const& installation : installations) {
        TRY(validate(installation));
        if (ids.contains(installation.id))
            return Error::from_string_literal("Duplicate customization installation ID");
        ids.set(installation.id);
    }
    return m_database->transaction([&]() -> ErrorOr<void> {
        for (auto const& installation : installations) {
            TRY(validate(installation));
            (void)TRY(stage_install_in_transaction(*m_database, installation));
        }
        return {};
    });
}

}
