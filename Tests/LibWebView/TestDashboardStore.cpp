/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Random.h>
#include <AK/ScopeGuard.h>
#include <AK/StringBuilder.h>
#include <LibCore/Directory.h>
#include <LibCore/StandardPaths.h>
#include <LibDatabase/Database.h>
#include <LibFileSystem/FileSystem.h>
#include <LibTest/TestCase.h>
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

TEST_CASE(defaults_are_versioned_with_favorites_first)
{
    auto defaults = DashboardStore::defaults();
    EXPECT_EQ(defaults.get_integer<u32>("version"sv).value_or(0), 1u);
    EXPECT_EQ(defaults.get_string("notes"sv).value_or(String {}), ""_string);
    auto widgets = defaults.get_array("widgets"sv);
    EXPECT(widgets.has_value());
    EXPECT_EQ(widgets->size(), 6u);
    EXPECT_EQ(widgets->at(0).as_object().get_string("kind"sv).value(), "favorites"_string);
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
        MUST(store->save(saved));
    }

    {
        auto database = MUST(Database::Database::create(directory, "Dashboard"sv));
        MUST(DashboardStore::migrate_schema(*database));
        auto store = MUST(DashboardStore::create(database));
        auto loaded = MUST(store->load());
        EXPECT_EQ(loaded.get_string("notes"sv).value(), "persisted notes"_string);
        EXPECT_EQ(loaded.get_string("favoritesFolderId"sv).value(), "folder-123"_string);
    }
}

TEST_CASE(rejects_duplicate_unknown_and_invalid_widget_values_without_clobbering)
{
    auto store = create_store(create_memory_database());
    auto valid = settings_value();
    valid.as_object().set("notes"sv, "last good"sv);
    MUST(store->save(valid));

    auto duplicate = settings_value();
    auto& widgets = duplicate.as_object().get_array("widgets"sv).value();
    auto second = widgets.at(1).as_object();
    second.set("kind"sv, "favorites"sv);
    widgets.set(1, move(second));
    EXPECT(store->save(duplicate).is_error());

    auto unknown = settings_value();
    unknown.as_object().set("unexpected"sv, true);
    EXPECT(store->save(unknown).is_error());

    auto bad_width = settings_value();
    auto& bad_widgets = bad_width.as_object().get_array("widgets"sv).value();
    auto first = bad_widgets.at(0).as_object();
    first.set("width"sv, 3);
    bad_widgets.set(0, move(first));
    EXPECT(store->save(bad_width).is_error());
    EXPECT_EQ(MUST(store->load()).get_string("notes"sv).value(), "last good"_string);
}

TEST_CASE(enforces_note_folder_and_document_size_limits)
{
    auto store = create_store(create_memory_database());
    auto at_note_limit = settings_value();
    at_note_limit.as_object().set("notes"sv, repeated_string('n', 16 * 1024));
    MUST(store->save(at_note_limit));

    auto too_many_notes = settings_value();
    too_many_notes.as_object().set("notes"sv, repeated_string('n', 16 * 1024 + 1));
    EXPECT(store->save(too_many_notes).is_error());

    auto too_long_folder = settings_value();
    too_long_folder.as_object().set("favoritesFolderId"sv, repeated_string('f', 129));
    EXPECT(store->save(too_long_folder).is_error());
}

TEST_CASE(failed_database_write_retains_previous_row)
{
    auto database = create_memory_database();
    auto store = create_store(database);
    auto original = settings_value();
    original.as_object().set("notes"sv, "old"sv);
    MUST(store->save(original));
    MUST(database->execute_raw(R"#(
        CREATE TRIGGER fail_dashboard_update BEFORE UPDATE ON DashboardSettings
        BEGIN SELECT RAISE(ABORT, 'test write failure'); END;
    )#"sv));

    auto replacement = settings_value();
    replacement.as_object().set("notes"sv, "new"sv);
    EXPECT(store->save(replacement).is_error());
    EXPECT_EQ(MUST(store->load()).get_string("notes"sv).value(), "old"_string);
}

TEST_CASE(corrupt_stored_state_requires_explicit_reset)
{
    auto database = create_memory_database();
    auto store = create_store(database);
    MUST(database->execute_raw("INSERT INTO DashboardSettings (id, settings_json) VALUES (1, 'not-json');"sv));
    EXPECT(store->load().is_error());
    MUST(store->reset());
    EXPECT_EQ(MUST(store->load()).get_string("notes"sv).value(), ""_string);
}

TEST_CASE(explicit_reset_clears_saved_notes_and_layout)
{
    auto store = create_store(create_memory_database());
    auto saved = settings_value();
    saved.as_object().set("notes"sv, "must be cleared only by reset"sv);
    MUST(store->save(saved));

    MUST(store->reset());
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
    MUST(first->save(private_settings));
    EXPECT_EQ(MUST(first->load()).get_string("notes"sv).value(), "private note"_string);
    EXPECT_EQ(MUST(second->load()).get_string("notes"sv).value(), ""_string);
}
