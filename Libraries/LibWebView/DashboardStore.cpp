/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonArray.h>
#include <AK/JsonParser.h>
#include <LibDatabase/ResultRow.h>
#include <LibWebView/DashboardStore.h>

namespace WebView {

static constexpr size_t MAX_DASHBOARD_JSON_BYTES = 64 * 1024;
static constexpr size_t MAX_DASHBOARD_NOTES_BYTES = 16 * 1024;
static constexpr size_t MAX_FAVORITES_FOLDER_ID_BYTES = 128;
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
    });
    return database.migrate("Dashboard"sv, migrations, mode);
}

ErrorOr<NonnullOwnPtr<DashboardStore>> DashboardStore::create(NonnullRefPtr<Database::Database> database)
{
    TRY(database->set_busy_timeout(250));
    auto select_settings = TRY(database->prepare_statement("SELECT settings_json FROM DashboardSettings WHERE id = 1;"sv));
    auto upsert_settings = TRY(database->prepare_statement("INSERT INTO DashboardSettings (id, settings_json) VALUES (1, :settings) ON CONFLICT(id) DO UPDATE SET settings_json = excluded.settings_json;"sv));
    auto delete_settings = TRY(database->prepare_statement("DELETE FROM DashboardSettings WHERE id = 1;"sv));
    return adopt_own(*new DashboardStore { move(database), select_settings, upsert_settings, delete_settings });
}

DashboardStore::DashboardStore(NonnullRefPtr<Database::Database> database, Database::StatementID select_settings, Database::StatementID upsert_settings, Database::StatementID delete_settings)
    : m_database(move(database))
    , m_select_settings(select_settings)
    , m_upsert_settings(upsert_settings)
    , m_delete_settings(delete_settings)
{
}

ErrorOr<JsonObject> DashboardStore::load()
{
    Optional<String> serialized;
    TRY(m_database->try_execute_bound_statement(m_select_settings, [&](auto&) -> ErrorOr<void> { return {}; }, [&](Database::ResultRow& row) -> ErrorOr<void> {
        if (serialized.has_value())
            return Error::from_string_literal("Dashboard settings row is not unique");
        serialized = TRY(row.read_text("settings_json"sv, MAX_DASHBOARD_JSON_BYTES));
        return {};
    }));
    if (!serialized.has_value())
        return defaults();

    auto value = TRY(JsonParser::parse(*serialized));
    TRY(validate_dashboard(value));
    return value.as_object();
}

ErrorOr<void> DashboardStore::save(JsonValue const& value)
{
    TRY(validate_dashboard(value));
    auto serialized = value.serialized();
    if (serialized.bytes().size() > MAX_DASHBOARD_JSON_BYTES)
        return invalid_dashboard();

    return m_database->transaction([&] {
        return m_database->try_execute_bound_statement(m_upsert_settings, [&](auto& bind) -> ErrorOr<void> {
            return bind("settings"sv, serialized);
        });
    });
}

ErrorOr<void> DashboardStore::reset()
{
    return m_database->transaction([&] {
        return m_database->try_execute_bound_statement(m_delete_settings, [](auto&) -> ErrorOr<void> { return {}; });
    });
}

}
