/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonArray.h>
#include <AK/JsonParser.h>
#include <AK/NumericLimits.h>
#include <AK/StdLibExtras.h>
#include <LibDatabase/ResultRow.h>
#include <LibWebCommon/Appearance/DashboardSettings.h>
#include <LibWebCommon/Appearance/EmojiPack.h>
#include <LibWebView/DashboardStore.h>

namespace WebView {

static constexpr size_t MAX_DASHBOARD_JSON_BYTES = 64 * 1024;
static constexpr size_t MAX_DASHBOARD_REVISION_BYTES = 20;
static constexpr u32 DASHBOARD_SCHEMA_VERSION = 3;
static constexpr u32 VERSION_TWO_DASHBOARD_SCHEMA_VERSION = 2;
static constexpr u32 LEGACY_DASHBOARD_SCHEMA_VERSION = 1;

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
    add_widget("weather"sv, true, 1);

    JsonObject weather;
    weather.set("location"sv, JsonValue {});
    weather.set("temperatureUnit"sv, "celsius"sv);
    JsonObject effects;
    effects.set("enabled"sv, true);
    effects.set("pattern"sv, Web::Appearance::bundled_emoji_pack_image(0).is_empty() ? "clanker-kene-weave"sv : "clanker-emoji-drift"sv);
    effects.set("color"sv, ""sv);
    effects.set("intensity"sv, 0.65);
    effects.set("size"sv, 2.3);

    JsonObject settings;
    settings.set("version"sv, DASHBOARD_SCHEMA_VERSION);
    settings.set("notes"sv, ""sv);
    settings.set("favoritesFolderId"sv, JsonValue {});
    settings.set("favoritesSource"sv, "favorites"sv);
    settings.set("favorites"sv, JsonArray {});
    settings.set("widgets"sv, move(widgets));
    settings.set("weather"sv, move(weather));
    settings.set("effects"sv, move(effects));
    return settings;
}

static ErrorOr<void> validate_dashboard(String const& serialized)
{
    if (!Web::Appearance::dashboard_settings_valid(serialized.bytes()))
        return invalid_dashboard();
    return {};
}

static ErrorOr<JsonObject> normalize_dashboard(JsonValue const& value)
{
    if (!value.is_object())
        return invalid_dashboard();
    auto const& object = value.as_object();
    auto version = object.get_integer<u32>("version"sv).value_or(0);
    if (version == DASHBOARD_SCHEMA_VERSION) {
        TRY(validate_dashboard(value.serialized()));
        return object;
    }

    JsonObject upgraded = object;
    if (version == LEGACY_DASHBOARD_SCHEMA_VERSION) {
        if (object.size() != 4)
            return invalid_dashboard();
        auto widgets = upgraded.get_array("widgets"sv);
        if (!widgets.has_value())
            return invalid_dashboard();
        bool has_weather = false;
        for (auto const& item : widgets->values()) {
            if (item.is_object() && item.as_object().get_string("kind"sv) == "weather"sv) {
                has_weather = true;
                break;
            }
        }
        if (!has_weather) {
            JsonObject weather_widget;
            weather_widget.set("kind"sv, "weather"sv);
            weather_widget.set("enabled"sv, false);
            weather_widget.set("width"sv, 1);
            widgets->must_append(move(weather_widget));
            upgraded.set("widgets"sv, move(*widgets));
        }

        JsonObject weather;
        weather.set("location"sv, JsonValue {});
        weather.set("temperatureUnit"sv, "celsius"sv);
        JsonObject effects;
        effects.set("enabled"sv, false);
        effects.set("pattern"sv, "none"sv);
        effects.set("color"sv, ""sv);
        effects.set("intensity"sv, 0.65);
        effects.set("size"sv, 1.0);
        upgraded.set("version"sv, VERSION_TWO_DASHBOARD_SCHEMA_VERSION);
        upgraded.set("weather"sv, move(weather));
        upgraded.set("effects"sv, move(effects));
    } else if (version != VERSION_TWO_DASHBOARD_SCHEMA_VERSION || object.size() != 6) {
        return invalid_dashboard();
    }

    auto folder = upgraded.get("favoritesFolderId"sv);
    upgraded.set("favoritesSource"sv, folder.has_value() && !folder->is_null() ? "bookmarks"sv : "favorites"sv);
    upgraded.set("favorites"sv, JsonArray {});
    upgraded.set("version"sv, DASHBOARD_SCHEMA_VERSION);
    TRY(validate_dashboard(JsonValue(upgraded).serialized()));
    return upgraded;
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
    auto normalized = TRY(normalize_dashboard(value));
    VERIFY(revision.has_value());
    return State { move(normalized), revision.value() };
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
    auto serialized = value.serialized();
    TRY(validate_dashboard(serialized));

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
