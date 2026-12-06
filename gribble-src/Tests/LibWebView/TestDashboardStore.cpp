/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/NumericLimits.h>
#include <AK/Random.h>
#include <AK/JsonParser.h>
#include <AK/ScopeGuard.h>
#include <AK/StringBuilder.h>
#include <LibCore/Directory.h>
#include <LibCore/StandardPaths.h>
#include <LibDatabase/Database.h>
#include <LibDatabase/ResultRow.h>
#include <LibFileSystem/FileSystem.h>
#include <LibTest/TestCase.h>
#include <LibWebCommon/Appearance/EmojiPack.h>
#include <LibWebView/DashboardStore.h>

using namespace WebView;

static NonnullRefPtr<Database::Database> create_memory_database()
{
    auto database = MUST(Database::Database::create_memory_backed());
    MUST(DashboardStore::migrate_schema(*database));
    return database;
}

static NonnullOwnPtr<DashboardStore> create_store(NonnullRefPtr<Database::Database> database)
{
    return MUST(DashboardStore::create(move(database)));
}

static JsonValue settings_value()
{
    return JsonValue(DashboardStore::defaults());
}

static String repeated_string(char ch, size_t length)
{
    StringBuilder builder;
    builder.append_repeated(ch, length);
    return MUST(builder.to_string());
}

TEST_CASE(defaults_are_versioned_with_favorites_clock_weather_and_pack_aware_effect)
{
    auto defaults = DashboardStore::defaults();
    EXPECT_EQ(defaults.get_integer<u32>("version"sv).value_or(0), 3u);
    EXPECT_EQ(defaults.get_string("notes"sv).value_or(String {}), ""_string);
    EXPECT_EQ(defaults.get_string("favoritesSource"sv).value_or(String {}), "favorites"_string);
    EXPECT_EQ(defaults.get_array("favorites"sv)->size(), 0u);
    auto widgets = defaults.get_array("widgets"sv);
    EXPECT(widgets.has_value());
    EXPECT_EQ(widgets->size(), 7u);
    EXPECT_EQ(widgets->at(0).as_object().get_string("kind"sv).value(), "favorites"_string);
    EXPECT_EQ(widgets->at(6).as_object().get_string("kind"sv).value(), "weather"_string);
    EXPECT(widgets->at(6).as_object().get_bool("enabled"sv).value_or(false));
    auto effects = defaults.get_object("effects"sv);
    ASSERT(effects.has_value());
    EXPECT(effects->get_bool("enabled"sv).value_or(false));
    EXPECT_EQ(effects->get_string("pattern"sv).value_or(String {}), Web::Appearance::bundled_emoji_pack_image(0).is_empty() ? "clanker-kene-weave"sv : "clanker-emoji-drift"sv);
}

TEST_CASE(weather_and_effect_settings_reject_out_of_range_values)
{
    auto invalid_location = settings_value();
    JsonObject place;
    place.set("name"sv, "Test"sv);
    place.set("latitude"sv, 91.0);
    place.set("longitude"sv, 0.0);
    JsonObject weather;
    weather.set("location"sv, move(place));
    weather.set("temperatureUnit"sv, "celsius"sv);
    invalid_location.as_object().set("weather"sv, move(weather));
    EXPECT(create_store(create_memory_database())->save(invalid_location, 0).is_error());

    auto invalid_effect = settings_value();
    auto effect = invalid_effect.as_object().get_object("effects"sv).value();
    effect.set("pattern"sv, "future-unbounded-pattern"sv);
    invalid_effect.as_object().set("effects"sv, move(effect));
    EXPECT(create_store(create_memory_database())->save(invalid_effect, 0).is_error());
}

TEST_CASE(persists_settings_across_file_backed_reopen)
{
    auto directory = ByteString::formatted("{}/ladybird-dashboard-test-{}", Core::StandardPaths::tempfile_directory(), generate_random_uuid());
    MUST(Core::Directory::create(directory, Core::Directory::CreateDirectories::Yes));
    auto cleanup = ScopeGuard([&] { MUST(FileSystem::remove(directory, FileSystem::RecursionMode::Allowed)); });

    {
        auto database = MUST(Database::Database::create(directory, "Dashboard"sv));
        MUST(DashboardStore::migrate_schema(*database));
        auto store = MUST(DashboardStore::create(database));
        auto saved = settings_value();
        auto& object = saved.as_object();
        object.set("notes"sv, "persisted notes"sv);
        object.set("favoritesFolderId"sv, "folder-123"sv);
        MUST(store->save(saved, 0));
    }

    {
        auto database = MUST(Database::Database::create(directory, "Dashboard"sv));
        MUST(DashboardStore::migrate_schema(*database));
        auto store = MUST(DashboardStore::create(database));
        auto loaded = MUST(store->load());
        EXPECT_EQ(loaded.get_string("notes"sv).value(), "persisted notes"_string);
        EXPECT_EQ(loaded.get_string("favoritesFolderId"sv).value(), "folder-123"_string);
        EXPECT_EQ(MUST(store->load_state()).revision, 1u);
    }
}

TEST_CASE(v1_migration_preserves_settings_and_initializes_revision)
{
    auto database = MUST(Database::Database::create_memory_backed());
    auto v1_migrations = to_array<Database::Migration>({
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
    MUST(database->migrate("Dashboard"sv, v1_migrations));
    auto old_settings = JsonObject {};
    old_settings.set("version"sv, 1);
    old_settings.set("notes"sv, "saved before revision migration"sv);
    old_settings.set("favoritesFolderId"sv, "folder-before-migration"sv);
    auto old_widgets = JsonArray {};
    for (auto kind : { "favorites"sv, "resources"sv, "clock"sv, "notes"sv, "blocking"sv, "stacks"sv }) {
        JsonObject widget;
        widget.set("kind"sv, kind);
        widget.set("enabled"sv, true);
        widget.set("width"sv, 1);
        old_widgets.must_append(move(widget));
    }
    old_settings.set("widgets"sv, move(old_widgets));
    auto statement = MUST(database->prepare_statement("INSERT INTO DashboardSettings (id, settings_json) VALUES (1, :settings);"sv));
    auto serialized = old_settings.serialized();
    MUST(database->try_execute_bound_statement(statement, [&](auto& bind) -> ErrorOr<void> {
        return bind("settings"sv, serialized);
    }));

    MUST(DashboardStore::migrate_schema(*database));
    auto store = create_store(database);
    auto migrated = MUST(store->load_state());
    EXPECT_EQ(migrated.revision, 0u);
    EXPECT_EQ(migrated.settings.get_string("notes"sv).value(), "saved before revision migration"_string);
    EXPECT_EQ(migrated.settings.get_string("favoritesFolderId"sv).value(), "folder-before-migration"_string);
    EXPECT_EQ(migrated.settings.get_string("favoritesSource"sv).value(), "bookmarks"_string);
    EXPECT_EQ(migrated.settings.get_integer<u32>("version"sv).value_or(0), 3u);
    auto migrated_widgets = migrated.settings.get_array("widgets"sv);
    EXPECT_EQ(migrated_widgets->size(), 7u);
    EXPECT_EQ(migrated_widgets->at(0).as_object().get_string("kind"sv).value(), "favorites"_string);
    EXPECT_EQ(migrated_widgets->at(5).as_object().get_string("kind"sv).value(), "stacks"_string);
    EXPECT_EQ(migrated_widgets->at(6).as_object().get_string("kind"sv).value(), "weather"_string);

}

TEST_CASE(dashboard_v1_settings_normalize_without_rewriting_nonzero_revision)
{
    auto database = create_memory_database();
    JsonObject legacy;
    legacy.set("version"sv, 1);
    legacy.set("notes"sv, "nonzero revision"sv);
    legacy.set("favoritesFolderId"sv, JsonValue {});
    JsonArray widgets;
    for (auto kind : { "favorites"sv, "resources"sv, "clock"sv, "notes"sv, "blocking"sv, "stacks"sv }) {
        JsonObject widget;
        widget.set("kind"sv, kind);
        widget.set("enabled"sv, true);
        widget.set("width"sv, 1);
        widgets.must_append(move(widget));
    }
    legacy.set("widgets"sv, move(widgets));
    auto statement = MUST(database->prepare_statement("INSERT INTO DashboardSettings (id, settings_json, revision) VALUES (1, :settings, '9');"sv));
    auto serialized = legacy.serialized();
    MUST(database->try_execute_bound_statement(statement, [&](auto& bind) -> ErrorOr<void> { return bind("settings"sv, serialized); }));

    auto store = create_store(database);
    auto loaded = MUST(store->load_state());
    EXPECT_EQ(loaded.revision, 9u);
    EXPECT_EQ(loaded.settings.get_integer<u32>("version"sv).value_or(0), 3u);
    EXPECT_EQ(loaded.settings.get_string("favoritesSource"sv).value(), "favorites"_string);
    auto raw = MUST(database->prepare_statement("SELECT settings_json FROM DashboardSettings WHERE id = 1;"sv));
    Optional<String> stored;
    MUST(database->try_execute_bound_statement(raw, [&](auto&) -> ErrorOr<void> { return {}; }, [&](Database::ResultRow& row) -> ErrorOr<void> { stored = TRY(row.read_text("settings_json"sv, 64 * 1024)); return {}; }));
    VERIFY(stored.has_value());
    auto persisted = MUST(JsonParser::parse(*stored));
    EXPECT_EQ(persisted.as_object().get_integer<u32>("version"sv).value_or(0), 1u);
    EXPECT_EQ(MUST(store->current_revision()), 9u);
}

TEST_CASE(rejects_duplicate_unknown_and_invalid_widget_values_without_clobbering)
{
    auto store = create_store(create_memory_database());
    auto valid = settings_value();
    valid.as_object().set("notes"sv, "last good"sv);
    MUST(store->save(valid, 0));

    auto duplicate = settings_value();
    auto& widgets = duplicate.as_object().get_array("widgets"sv).value();
    auto second = widgets.at(1).as_object();
    second.set("kind"sv, "favorites"sv);
    widgets.set(1, move(second));
    EXPECT(store->save(duplicate, 1).is_error());

    auto unknown = settings_value();
    unknown.as_object().set("unexpected"sv, true);
    EXPECT(store->save(unknown, 1).is_error());

    auto bad_width = settings_value();
    auto& bad_widgets = bad_width.as_object().get_array("widgets"sv).value();
    auto first = bad_widgets.at(0).as_object();
    first.set("width"sv, 3);
    bad_widgets.set(0, move(first));
    EXPECT(store->save(bad_width, 1).is_error());
    EXPECT_EQ(MUST(store->load()).get_string("notes"sv).value(), "last good"_string);
}

TEST_CASE(enforces_note_folder_and_document_size_limits)
{
    auto store = create_store(create_memory_database());
    auto at_note_limit = settings_value();
    at_note_limit.as_object().set("notes"sv, repeated_string('n', 16 * 1024));
    MUST(store->save(at_note_limit, 0));

    auto too_many_notes = settings_value();
    too_many_notes.as_object().set("notes"sv, repeated_string('n', 16 * 1024 + 1));
    EXPECT(store->save(too_many_notes, 1).is_error());

    auto too_long_folder = settings_value();
    too_long_folder.as_object().set("favoritesFolderId"sv, repeated_string('f', 129));
    EXPECT(store->save(too_long_folder, 1).is_error());
}

TEST_CASE(version_two_migration_keeps_bookmark_folder_and_revision_until_next_save)
{
    auto database = create_memory_database();
    auto legacy = DashboardStore::defaults();
    legacy.remove("favoritesSource"sv);
    legacy.remove("favorites"sv);
    legacy.set("version"sv, 2);
    legacy.set("favoritesFolderId"sv, "folder-v2"sv);
    auto statement = MUST(database->prepare_statement("INSERT INTO DashboardSettings (id, settings_json, revision) VALUES (1, :settings, '7');"sv));
    auto serialized = legacy.serialized();
    MUST(database->try_execute_bound_statement(statement, [&](auto& bind) -> ErrorOr<void> { return bind("settings"sv, serialized); }));

    auto store = create_store(database);
    auto loaded = MUST(store->load_state());
    EXPECT_EQ(loaded.revision, 7u);
    EXPECT_EQ(loaded.settings.get_integer<u32>("version"sv).value_or(0), 3u);
    EXPECT_EQ(loaded.settings.get_string("favoritesSource"sv).value(), "bookmarks"_string);
    EXPECT_EQ(loaded.settings.get_string("favoritesFolderId"sv).value(), "folder-v2"_string);
    EXPECT_EQ(loaded.settings.get_array("favorites"sv)->size(), 0u);

    auto raw = MUST(database->prepare_statement("SELECT settings_json FROM DashboardSettings WHERE id = 1;"sv));
    Optional<String> stored;
    MUST(database->try_execute_bound_statement(raw, [&](auto&) -> ErrorOr<void> { return {}; }, [&](Database::ResultRow& row) -> ErrorOr<void> { stored = TRY(row.read_text("settings_json"sv, 64 * 1024)); return {}; }));
    VERIFY(stored.has_value());
    EXPECT_EQ(MUST(JsonParser::parse(*stored)).as_object().get_integer<u32>("version"sv).value_or(0), 2u);

    auto saved = MUST(store->save(JsonValue(loaded.settings), loaded.revision));
    EXPECT(saved.updated);
    EXPECT_EQ(saved.revision, 8u);
    EXPECT_EQ(MUST(store->load()).get_integer<u32>("version"sv).value_or(0), 3u);
}

TEST_CASE(independent_favorites_round_trip_and_rejects_unsafe_or_duplicate_cards)
{
    auto store = create_store(create_memory_database());
    auto independent = settings_value();
    JsonArray favorites;
    JsonObject first;
    first.set("id"sv, "favorite-1"sv);
    first.set("title"sv, "Example"sv);
    first.set("url"sv, "https://example.com/path"sv);
    favorites.must_append(move(first));
    JsonObject second;
    second.set("id"sv, "favorite-2"sv);
    second.set("title"sv, "Local dashboard"sv);
    second.set("url"sv, "about:blank"sv);
    favorites.must_append(move(second));
    independent.as_object().set("favorites"sv, move(favorites));
    auto saved = MUST(store->save(independent, 0));
    EXPECT(saved.updated);

    auto loaded = MUST(store->load_state());
    EXPECT_EQ(loaded.revision, 1u);
    EXPECT_EQ(loaded.settings.get_string("favoritesSource"sv).value(), "favorites"_string);
    auto stored_favorites = loaded.settings.get_array("favorites"sv);
    EXPECT_EQ(stored_favorites->size(), 2u);
    EXPECT_EQ(stored_favorites->at(0).as_object().get_string("url"sv).value(), "https://example.com/path"_string);
    EXPECT_EQ(stored_favorites->at(1).as_object().get_string("url"sv).value(), "about:blank"_string);

    auto duplicate_ids = settings_value();
    JsonArray duplicate_favorites;
    for (auto url : { "https://one.example/"sv, "https://two.example/"sv }) {
        JsonObject favorite;
        favorite.set("id"sv, "same-id"sv);
        favorite.set("title"sv, "Example"sv);
        favorite.set("url"sv, url);
        duplicate_favorites.must_append(move(favorite));
    }
    duplicate_ids.as_object().set("favorites"sv, move(duplicate_favorites));
    EXPECT(store->save(duplicate_ids, 1).is_error());

    auto unsafe_url = settings_value();
    JsonArray unsafe_favorites;
    JsonObject unsafe;
    unsafe.set("id"sv, "unsafe"sv);
    unsafe.set("title"sv, "Unsafe"sv);
    unsafe.set("url"sv, "file:///tmp/private"sv);
    unsafe_favorites.must_append(move(unsafe));
    unsafe_url.as_object().set("favorites"sv, move(unsafe_favorites));
    EXPECT(store->save(unsafe_url, 1).is_error());

    auto too_many = settings_value();
    JsonArray overflow;
    for (size_t i = 0; i < 513; ++i) {
        JsonObject favorite;
        favorite.set("id"sv, MUST(String::formatted("id-{}", i)));
        favorite.set("title"sv, "Example"sv);
        favorite.set("url"sv, "https://example.com/"sv);
        overflow.must_append(move(favorite));
    }
    too_many.as_object().set("favorites"sv, move(overflow));
    EXPECT(store->save(too_many, 1).is_error());
    EXPECT_EQ(MUST(store->load_state()).revision, 1u);
}

TEST_CASE(failed_database_write_retains_previous_row)
{
    auto database = create_memory_database();
    auto store = create_store(database);
    auto original = settings_value();
    original.as_object().set("notes"sv, "old"sv);
    auto original_update = MUST(store->save(original, 0));
    EXPECT(original_update.updated);
    MUST(database->execute_raw(R"#(
        CREATE TRIGGER fail_dashboard_update BEFORE UPDATE ON DashboardSettings
        BEGIN SELECT RAISE(ABORT, 'test write failure'); END;
    )#"sv));

    auto replacement = settings_value();
    replacement.as_object().set("notes"sv, "new"sv);
    EXPECT(store->save(replacement, original_update.revision).is_error());
    EXPECT(store->reset(original_update.revision).is_error());
    auto after_failure = MUST(store->load_state());
    EXPECT_EQ(after_failure.settings.get_string("notes"sv).value(), "old"_string);
    EXPECT_EQ(after_failure.revision, original_update.revision);
    MUST(database->execute_raw("DROP TRIGGER fail_dashboard_update;"sv));
    auto retry = MUST(store->save(replacement, after_failure.revision));
    EXPECT(retry.updated);
    EXPECT_EQ(retry.revision, after_failure.revision + 1);
}

TEST_CASE(independent_connections_reject_stale_compare_and_save)
{
    auto directory = ByteString::formatted("{}/ladybird-dashboard-cas-{}", Core::StandardPaths::tempfile_directory(), generate_random_uuid());
    MUST(Core::Directory::create(directory, Core::Directory::CreateDirectories::Yes));
    auto cleanup = ScopeGuard([&] { MUST(FileSystem::remove(directory, FileSystem::RecursionMode::Allowed)); });

    auto first_database = MUST(Database::Database::create(directory, "Dashboard"sv));
    MUST(DashboardStore::migrate_schema(*first_database));
    auto second_database = MUST(Database::Database::create(directory, "Dashboard"sv));
    MUST(DashboardStore::migrate_schema(*second_database));
    auto first = create_store(first_database);
    auto second = create_store(second_database);
    auto first_loaded = MUST(first->load_state());
    auto second_loaded = MUST(second->load_state());
    EXPECT_EQ(first_loaded.revision, 0u);
    EXPECT_EQ(second_loaded.revision, 0u);

    auto first_settings = settings_value();
    first_settings.as_object().set("notes"sv, "first page"sv);
    auto first_saved = MUST(first->save(first_settings, first_loaded.revision));
    EXPECT(first_saved.updated);
    EXPECT_EQ(first_saved.revision, 1u);

    auto stale_settings = settings_value();
    stale_settings.as_object().set("notes"sv, "stale page must not overwrite"sv);
    auto stale_saved = MUST(second->save(stale_settings, second_loaded.revision));
    EXPECT(!stale_saved.updated);
    EXPECT_EQ(stale_saved.revision, first_saved.revision);
    EXPECT_EQ(MUST(second->load()).get_string("notes"sv).value(), "first page"_string);
    auto stale_reset = MUST(second->reset(second_loaded.revision));
    EXPECT(!stale_reset.updated);
    EXPECT_EQ(stale_reset.revision, first_saved.revision);
    EXPECT_EQ(MUST(second->load()).get_string("notes"sv).value(), "first page"_string);

    auto retry_settings = settings_value();
    retry_settings.as_object().set("notes"sv, "reviewed latest state"sv);
    auto retry = MUST(second->save(retry_settings, stale_saved.revision));
    EXPECT(retry.updated);
    EXPECT_EQ(retry.revision, 2u);
    auto reset = MUST(first->reset(retry.revision));
    EXPECT(reset.updated);
    EXPECT_EQ(reset.revision, 3u);
    EXPECT_EQ(MUST(second->load()).get_string("notes"sv).value(), ""_string);
}

TEST_CASE(revisions_are_canonical_u64_text_and_stop_at_maximum)
{
    auto database = create_memory_database();
    auto store = create_store(database);
    auto original = settings_value();
    original.as_object().set("notes"sv, "before"sv);
    MUST(store->save(original, 0));

    MUST(database->execute_raw("UPDATE DashboardSettings SET revision = '9007199254740992' WHERE id = 1;"sv));
    auto large_revision = MUST(store->load_state());
    EXPECT_EQ(large_revision.revision, 9'007'199'254'740'992ull);
    auto replacement = settings_value();
    replacement.as_object().set("notes"sv, "after adjacent large revision"sv);
    auto updated = MUST(store->save(replacement, large_revision.revision));
    EXPECT(updated.updated);
    EXPECT_EQ(updated.revision, 9'007'199'254'740'993ull);

    MUST(database->execute_raw("UPDATE DashboardSettings SET revision = '18446744073709551615' WHERE id = 1;"sv));
    auto max_state = MUST(store->load_state());
    EXPECT_EQ(max_state.revision, NumericLimits<u64>::max());
    auto overflow = store->save(original, max_state.revision);
    EXPECT(overflow.is_error());
    auto unchanged = MUST(store->load_state());
    EXPECT_EQ(unchanged.revision, max_state.revision);
    EXPECT_EQ(unchanged.settings.get_string("notes"sv).value(), max_state.settings.get_string("notes"sv).value());
    MUST(database->execute_raw("UPDATE DashboardSettings SET revision = '01' WHERE id = 1;"sv));
    EXPECT(store->load_state().is_error());
    EXPECT(store->current_revision().is_error());
}

TEST_CASE(corrupt_stored_state_requires_explicit_reset)
{
    auto database = create_memory_database();
    auto store = create_store(database);
    MUST(database->execute_raw("INSERT INTO DashboardSettings (id, settings_json, revision) VALUES (1, 'not-json', '7');"sv));
    EXPECT(store->load().is_error());
    EXPECT_EQ(MUST(store->current_revision()), 7u);
    auto reset = MUST(store->reset(7));
    EXPECT(reset.updated);
    EXPECT_EQ(MUST(store->load()).get_string("notes"sv).value(), ""_string);
    EXPECT_EQ(MUST(store->load_state()).revision, 8u);
}

TEST_CASE(explicit_reset_clears_saved_notes_and_layout)
{
    auto store = create_store(create_memory_database());
    auto saved = settings_value();
    saved.as_object().set("notes"sv, "must be cleared only by reset"sv);
    auto saved_update = MUST(store->save(saved, 0));
    EXPECT(saved_update.updated);

    auto reset = MUST(store->reset(saved_update.revision));
    EXPECT(reset.updated);
    auto restored = MUST(store->load());
    EXPECT_EQ(restored.get_string("notes"sv).value(), ""_string);
    EXPECT_EQ(restored.get_array("widgets"sv)->at(0).as_object().get_string("kind"sv).value(), "favorites"_string);
}

TEST_CASE(independent_memory_backed_sessions_do_not_share_notes)
{
    auto first = create_store(create_memory_database());
    auto second = create_store(create_memory_database());
    auto private_settings = settings_value();
    private_settings.as_object().set("notes"sv, "private note"sv);
    auto saved = MUST(first->save(private_settings, 0));
    EXPECT(saved.updated);
    EXPECT_EQ(MUST(first->load()).get_string("notes"sv).value(), "private note"_string);
    EXPECT_EQ(MUST(second->load()).get_string("notes"sv).value(), ""_string);
    EXPECT_EQ(MUST(first->load_state()).revision, 1u);
    EXPECT_EQ(MUST(second->load_state()).revision, 0u);
}
