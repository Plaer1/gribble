/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonArray.h>
#include <AK/JsonParser.h>
#include <AK/NumericLimits.h>
#include <LibDatabase/ResultRow.h>
#include <LibWebView/DashboardStore.h>

namespace WebView {

static constexpr size_t MAX_DASHBOARD_JSON_BYTES = 64 * 1024;
static constexpr size_t MAX_DASHBOARD_NOTES_BYTES = 16 * 1024;
static constexpr size_t MAX_FAVORITES_FOLDER_ID_BYTES = 128;
static constexpr size_t MAX_DASHBOARD_REVISION_BYTES = 20;
static constexpr u32 DASHBOARD_SCHEMA_VERSION = 1;
static constexpr Array<StringView, 6> DASHBOARD_WIDGET_KINDS {
    "favorites"sv,
    "resources"sv,
    "clock"sv,
    "notes"sv,
    "blocking"sv,
    "stacks"sv,
};

static Error invalid_dashboard()
{
    return Error::from_string_literal("Invalid dashboard settings");
}

JsonObject DashboardStore::defaults()
{
    JsonArray widgets;
    auto add_widget = [&](StringView kind, bool enabled, u8 width) {
        JsonObject widget;
        widget.set("kind"sv, kind);
        widget.set("enabled"sv, enabled);
        widget.set("width"sv, width);
        widgets.must_append(move(widget));
    };
    add_widget("favorites"sv, true, 2);
    add_widget("resources"sv, true, 1);
    add_widget("clock"sv, true, 1);
    add_widget("notes"sv, true, 2);
    add_widget("blocking"sv, true, 1);
    add_widget("stacks"sv, true, 1);

    JsonObject settings;
    settings.set("version"sv, DASHBOARD_SCHEMA_VERSION);
    settings.set("notes"sv, ""sv);
    settings.set("favoritesFolderId"sv, JsonValue {});
    settings.set("widgets"sv, move(widgets));
    return settings;
}

static ErrorOr<void> validate_dashboard(JsonValue const& value)
{
    if (!value.is_object())
        return invalid_dashboard();
    auto const& object = value.as_object();
    if (object.size() != 4 || object.get_integer<u32>("version"sv).value_or(0) != DASHBOARD_SCHEMA_VERSION)
        return invalid_dashboard();

    auto notes = object.get_string("notes"sv);
    if (!notes.has_value() || notes->bytes().size() > MAX_DASHBOARD_NOTES_BYTES)
        return invalid_dashboard();

    auto folder = object.get("favoritesFolderId"sv);
    if (!folder.has_value())
        return invalid_dashboard();
    if (!folder->is_null()) {
        if (!folder->is_string() || folder->as_string().is_empty() || folder->as_string().bytes().size() > MAX_FAVORITES_FOLDER_ID_BYTES)
            return invalid_dashboard();
    }

    auto widgets = object.get_array("widgets"sv);
    if (!widgets.has_value() || widgets->size() != DASHBOARD_WIDGET_KINDS.size())
        return invalid_dashboard();

    HashTable<String> kinds;
    for (auto const& item : widgets->values()) {
        if (!item.is_object())
            return invalid_dashboard();
        auto const& widget = item.as_object();
        if (widget.size() != 3)
            return invalid_dashboard();
        auto kind = widget.get_string("kind"sv);
        auto enabled = widget.get_bool("enabled"sv);
        auto width = widget.get_integer<u8>("width"sv);
        if (!kind.has_value() || !enabled.has_value() || !width.has_value() || (*width != 1 && *width != 2))
            return invalid_dashboard();
        bool known_kind = false;
        for (auto known : DASHBOARD_WIDGET_KINDS) {
            if (*kind == known) {
                known_kind = true;
                break;
            }
        }
        if (!known_kind || kinds.set(*kind) != HashSetResult::InsertedNewEntry)
            return invalid_dashboard();
    }
    if (kinds.size() != DASHBOARD_WIDGET_KINDS.size())
        return invalid_dashboard();

    auto serialized = value.serialized();
    if (serialized.bytes().size() > MAX_DASHBOARD_JSON_BYTES)
        return invalid_dashboard();
    return {};
}

ErrorOr<Database::MigrationOutcome> DashboardStore::migrate_schema(Database::Database& database, Database::MigrationMode mode)
{
    auto migrations = to_array<Database::Migration>({
        {
            .version = 1,
            .sql = R"#(
                CREATE TABLE IF NOT EXISTS DashboardSettings (
                    id INTEGER PRIMARY KEY CHECK (id = 1),
                    settings_json TEXT NOT NULL
                );
            )#"sv,
        },
        {
            .version = 2,
            .sql = R"#(
                ALTER TABLE DashboardSettings ADD COLUMN revision TEXT NOT NULL DEFAULT '0';
            )#"sv,
        },
    });
    return database.migrate("Dashboard"sv, migrations, mode);
}

ErrorOr<NonnullOwnPtr<DashboardStore>> DashboardStore::create(NonnullRefPtr<Database::Database> database)
{
    TRY(database->set_busy_timeout(250));
    auto select_settings = TRY(database->prepare_statement("SELECT settings_json, revision FROM DashboardSettings WHERE id = 1;"sv));
    auto select_revision = TRY(database->prepare_statement("SELECT revision FROM DashboardSettings WHERE id = 1;"sv));
    auto upsert_settings = TRY(database->prepare_statement(R"#(
        INSERT INTO DashboardSettings (id, settings_json, revision)
        SELECT 1, :settings, :next_revision
        WHERE EXISTS (SELECT 1 FROM DashboardSettings WHERE id = 1 AND revision = :expected_revision)
            OR (NOT EXISTS (SELECT 1 FROM DashboardSettings WHERE id = 1) AND :expected_revision = '0')
        ON CONFLICT(id) DO UPDATE SET
            settings_json = excluded.settings_json,
            revision = excluded.revision
        WHERE DashboardSettings.revision = :expected_revision
        RETURNING revision;
    )#"sv));
    return adopt_own(*new DashboardStore { move(database), select_settings, select_revision, upsert_settings });
}

DashboardStore::DashboardStore(NonnullRefPtr<Database::Database> database, Database::StatementID select_settings, Database::StatementID select_revision, Database::StatementID upsert_settings)
    : m_database(move(database))
    , m_select_settings(select_settings)
    , m_select_revision(select_revision)
    , m_upsert_settings(upsert_settings)
{
}

ErrorOr<JsonObject> DashboardStore::load()
{
    auto state = TRY(load_state());
    return move(state.settings);
}

static ErrorOr<u64> parse_revision(StringView value)
{
    if (value.is_empty() || value.bytes().size() > MAX_DASHBOARD_REVISION_BYTES)
        return Error::from_string_literal("Invalid dashboard revision");
    auto revision = value.to_number<u64>();
    if (!revision.has_value())
        return Error::from_string_literal("Invalid dashboard revision");
    auto canonical = TRY(String::formatted("{}", revision.value()));
    if (canonical != value)
        return Error::from_string_literal("Invalid dashboard revision");
    return revision.value();
}

ErrorOr<DashboardStore::State> DashboardStore::load_state()
{
    Optional<String> serialized;
    Optional<u64> revision;
    TRY(m_database->try_execute_bound_statement(m_select_settings, [&](auto&) -> ErrorOr<void> { return {}; }, [&](Database::ResultRow& row) -> ErrorOr<void> {
        if (serialized.has_value() || revision.has_value())
            return Error::from_string_literal("Dashboard settings row is not unique");
        serialized = TRY(row.read_text("settings_json"sv, MAX_DASHBOARD_JSON_BYTES));
        auto revision_text = TRY(row.read_text("revision"sv, MAX_DASHBOARD_REVISION_BYTES));
        revision = TRY(parse_revision(revision_text.bytes_as_string_view()));
        return {}; }));
    if (!serialized.has_value())
        return State { defaults(), 0 };

    auto value = TRY(JsonParser::parse(*serialized));
    TRY(validate_dashboard(value));
    VERIFY(revision.has_value());
    return State { value.as_object(), revision.value() };
}

ErrorOr<u64> DashboardStore::current_revision()
{
    Optional<u64> revision;
    TRY(m_database->try_execute_bound_statement(m_select_revision, [&](auto&) -> ErrorOr<void> { return {}; }, [&](Database::ResultRow& row) -> ErrorOr<void> {
        if (revision.has_value())
            return Error::from_string_literal("Dashboard settings row is not unique");
        auto text = TRY(row.read_text("revision"sv, MAX_DASHBOARD_REVISION_BYTES));
        revision = TRY(parse_revision(text.bytes_as_string_view()));
        return {}; }));
    return revision.value_or(0);
}

static ErrorOr<DashboardStore::UpdateResult> update_dashboard(DashboardStore& store, Database::Database& database, Database::StatementID statement_id, JsonValue const& value, u64 expected_revision)
{
    TRY(validate_dashboard(value));
    auto serialized = value.serialized();
    if (serialized.bytes().size() > MAX_DASHBOARD_JSON_BYTES)
        return invalid_dashboard();

    if (expected_revision == NumericLimits<u64>::max())
        return Error::from_string_literal("Dashboard revision limit reached");
    auto expected_text = TRY(String::formatted("{}", expected_revision));
    auto next_text = TRY(String::formatted("{}", expected_revision + 1));
    Optional<u64> updated_revision;
    TRY(database.transaction([&] {
        return database.try_execute_bound_statement(statement_id, [&](auto& bind) -> ErrorOr<void> {
            TRY(bind("settings"sv, serialized));
            TRY(bind("expected_revision"sv, expected_text));
            return bind("next_revision"sv, next_text); }, [&](Database::ResultRow& row) -> ErrorOr<void> {
            if (updated_revision.has_value())
                return Error::from_string_literal("Dashboard update returned more than one row");
            auto revision = TRY(row.read_text("revision"sv, MAX_DASHBOARD_REVISION_BYTES));
            updated_revision = TRY(parse_revision(revision.bytes_as_string_view()));
            return {}; });
    }));
    if (updated_revision.has_value())
        return DashboardStore::UpdateResult { true, updated_revision.value() };
    auto state = TRY(store.load_state());
    return DashboardStore::UpdateResult { false, state.revision };
}

ErrorOr<DashboardStore::UpdateResult> DashboardStore::save(JsonValue const& value, u64 expected_revision)
{
    return update_dashboard(*this, *m_database, m_upsert_settings, value, expected_revision);
}

ErrorOr<DashboardStore::UpdateResult> DashboardStore::reset(u64 expected_revision)
{
    auto default_settings = defaults();
    return update_dashboard(*this, *m_database, m_upsert_settings, default_settings, expected_revision);
}

}
