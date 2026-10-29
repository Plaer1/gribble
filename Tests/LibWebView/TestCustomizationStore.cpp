/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/NumericLimits.h>
#include <AK/Random.h>
#include <AK/ScopeGuard.h>
#include <LibCore/Directory.h>
#include <LibCore/StandardPaths.h>
#include <LibDatabase/Database.h>
#include <LibFileSystem/FileSystem.h>
#include <LibTest/TestCase.h>
#include <LibWebView/Customization/Store.h>

using namespace WebView::Customization;

static NonnullRefPtr<Database::Database> create_database()
{
    return MUST(Database::Database::create_memory_backed({ .foreign_keys = Database::Database::ForeignKeys::Yes }));
}

static NonnullOwnPtr<Store> create_store(Database::Database& database)
{
    MUST(Store::migrate_schema(database));
    return MUST(Store::create(database));
}

static Installation make_installation(StringView version, StringView source)
{
    return Installation {
        .id = "demo-installation"_string,
        .kind = Kind::Script,
        .name = "Demo script"_string,
        .version = MUST(String::from_utf8(version)),
        .source = MUST(String::from_utf8(source)),
        .grants = { "GM.getValue"_string },
        .dependencies = { "https://example.test/lib.js"_string },
        .order = 5,
        .enabled = true,
    };
}

static void promote_current_staged(Store& store, StringView id, bool allow_overwrite_local_edits = false)
{
    auto pending = MUST(store.pending_installation(id));
    VERIFY(pending.has_value());
    auto active = MUST(store.active_revisioned_installation(id));
    Optional<u32> expected_active_revision;
    if (active.has_value())
        expected_active_revision = active->revision;
    MUST(store.promote_staged(id, pending->revision, expected_active_revision, allow_overwrite_local_edits));
}

TEST_CASE(staged_revision_promotes_and_rolls_back_without_losing_values)
{
    auto database = create_database();
    auto store = create_store(*database);
    auto first_revision = MUST(store->stage_install(make_installation("1"sv, "first"sv)));
    auto staged_first = MUST(store->pending_installation("demo-installation"sv));
    EXPECT(staged_first.has_value());
    EXPECT_EQ(staged_first->revision, first_revision);
    EXPECT(!staged_first->is_active);
    EXPECT(!MUST(store->active_revisioned_installation("demo-installation"sv)).has_value());
    promote_current_staged(*store, "demo-installation"sv);
    MUST(store->set_value("demo-installation"sv, "counter"sv, "42"sv));

    MUST(store->stage_install(make_installation("2"sv, "second"sv)));
    MUST(store->stage_install(make_installation("3"sv, "third"sv)));
    promote_current_staged(*store, "demo-installation"sv);
    EXPECT_EQ(MUST(store->active_installation("demo-installation"sv))->source, "third"_string);
    EXPECT(store->promote_staged("demo-installation"sv, 2, 3).is_error());
    MUST(store->rollback("demo-installation"sv));
    EXPECT_EQ(MUST(store->active_installation("demo-installation"sv))->source, "first"_string);
    EXPECT_EQ(MUST(store->get_value("demo-installation"sv, "counter"sv))->data, "42"_string);
    auto revision_after_rollback = MUST(store->stage_install(make_installation("4"sv, "after rollback"sv)));
    EXPECT(revision_after_rollback > 3);
}

TEST_CASE(exact_revision_review_rejects_superseded_candidate_and_stale_active_revision)
{
    auto database = create_database();
    auto store = create_store(*database);
    auto initial_revision = MUST(store->stage_install(make_installation("1"sv, "initial"sv)));
    promote_current_staged(*store, "demo-installation"sv);

    auto superseded_revision = MUST(store->stage_install(make_installation("2"sv, "superseded"sv)));
    auto current_candidate_revision = MUST(store->stage_install(make_installation("3"sv, "current candidate"sv)));
    EXPECT(current_candidate_revision > superseded_revision);
    EXPECT(store->promote_staged("demo-installation"sv, superseded_revision, initial_revision).is_error());
    auto still_pending = MUST(store->pending_installation("demo-installation"sv));
    EXPECT(still_pending.has_value());
    EXPECT_EQ(still_pending->revision, current_candidate_revision);
    EXPECT_EQ(MUST(store->active_installation("demo-installation"sv))->source, "initial"_string);

    MUST(store->promote_staged("demo-installation"sv, current_candidate_revision, initial_revision));
    auto newer_candidate_revision = MUST(store->stage_install(make_installation("4"sv, "newer candidate"sv)));
    EXPECT(store->promote_staged("demo-installation"sv, newer_candidate_revision, initial_revision).is_error());
    auto current_active = MUST(store->active_revisioned_installation("demo-installation"sv));
    EXPECT(current_active.has_value());
    EXPECT_EQ(current_active->revision, current_candidate_revision);
    MUST(store->promote_staged("demo-installation"sv, newer_candidate_revision, current_active->revision));
}

TEST_CASE(local_edits_require_explicit_promotion_permission)
{
    auto database = create_database();
    auto store = create_store(*database);
    auto original = make_installation("1"sv, "edited locally"sv);
    original.has_local_edits = true;
    MUST(store->stage_install(original));
    promote_current_staged(*store, "demo-installation"sv);
    MUST(store->stage_install(make_installation("2"sv, "remote update"sv)));
    auto pending = MUST(store->pending_installation("demo-installation"sv));
    auto active = MUST(store->active_revisioned_installation("demo-installation"sv));
    EXPECT(store->promote_staged("demo-installation"sv, pending->revision, active->revision).is_error());
    auto still_local = make_installation("2"sv, "incoming with flag"sv);
    still_local.has_local_edits = true;
    MUST(store->stage_install(still_local));
    pending = MUST(store->pending_installation("demo-installation"sv));
    active = MUST(store->active_revisioned_installation("demo-installation"sv));
    EXPECT(store->promote_staged("demo-installation"sv, pending->revision, active->revision).is_error());
    MUST(store->promote_staged("demo-installation"sv, pending->revision, active->revision, true));
}

TEST_CASE(store_instances_are_isolated_and_summaries_are_paged)
{
    auto first_database = create_database();
    auto second_database = create_database();
    auto first = create_store(*first_database);
    auto second = create_store(*second_database);
    auto one = make_installation("1"sv, "source one"sv);
    MUST(first->stage_install(one));
    promote_current_staged(*first, one.id);
    auto two = make_installation("1"sv, "source two"sv);
    two.id = "other-installation"_string;
    MUST(first->stage_install(two));
    promote_current_staged(*first, two.id);
    EXPECT(!MUST(second->active_installation(one.id)).has_value());
    EXPECT_EQ(MUST(first->list_installations(0, 1)).size(), 1u);
    EXPECT_EQ(MUST(first->list_installations(1, 1)).size(), 1u);
    EXPECT(first->list_installations(0, 501).is_error());
}

TEST_CASE(private_memory_store_is_separate_from_persistent_profile_store)
{
    auto database_directory = ByteString::formatted(
        "{}/ladybird-customization-private-test-{}",
        Core::StandardPaths::tempfile_directory(),
        generate_random_uuid());
    MUST(Core::Directory::create(database_directory, Core::Directory::CreateDirectories::Yes));
    auto cleanup = ScopeGuard([&] {
        MUST(FileSystem::remove(database_directory, FileSystem::RecursionMode::Allowed));
    });

    auto persistent_database = MUST(Database::Database::create(database_directory, "Customization"sv));
    auto persistent = create_store(*persistent_database);
    auto private_database = create_database();
    auto private_store = create_store(*private_database);
    auto persistent_installation = make_installation("1"sv, "profile source"sv);
    MUST(persistent->stage_install(persistent_installation));
    promote_current_staged(*persistent, persistent_installation.id);
    auto private_installation = make_installation("2"sv, "private source"sv);
    MUST(private_store->stage_install(private_installation));
    promote_current_staged(*private_store, private_installation.id);

    EXPECT_EQ(MUST(persistent->active_installation(persistent_installation.id))->source, "profile source"_string);
    EXPECT_EQ(MUST(private_store->active_installation(private_installation.id))->source, "private source"_string);
    auto next_private_database = create_database();
    auto next_private_store = create_store(*next_private_database);
    EXPECT(!MUST(next_private_store->active_installation(private_installation.id)).has_value());
}

TEST_CASE(import_rejects_duplicate_ids_and_invalid_ids)
{
    auto database = create_database();
    auto store = create_store(*database);
    Vector<Installation> duplicate { make_installation("1"sv, "one"sv), make_installation("2"sv, "two"sv) };
    EXPECT(store->stage_import(duplicate).is_error());
    auto invalid = make_installation("1"sv, "one"sv);
    invalid.id = "../escape"_string;
    EXPECT(store->stage_install(invalid).is_error());
    EXPECT(MUST(store->list_installations(0, 10)).is_empty());
}

TEST_CASE(invalid_metadata_is_rejected)
{
    auto database = create_database();
    auto store = create_store(*database);
    auto invalid_kind = make_installation("1"sv, "source"sv);
    invalid_kind.kind = static_cast<Kind>(255);
    EXPECT(store->stage_install(invalid_kind).is_error());
    auto too_many_grants = make_installation("1"sv, "source"sv);
    too_many_grants.grants.resize(257);
    EXPECT(store->stage_install(too_many_grants).is_error());
    auto invalid_provenance = make_installation("1"sv, "source"sv);
    invalid_provenance.provenance_json = "not-json"_string;
    EXPECT(store->stage_install(invalid_provenance).is_error());
    EXPECT(MUST(store->list_installations(0, 10)).is_empty());
}

TEST_CASE(installation_kind_cannot_change)
{
    auto database = create_database();
    auto store = create_store(*database);
    auto script = make_installation("1"sv, "script"sv);
    MUST(store->stage_install(script));
    promote_current_staged(*store, script.id);
    auto style = make_installation("2"sv, "style"sv);
    style.kind = Kind::Style;
    EXPECT(store->stage_install(style).is_error());
    EXPECT_EQ(MUST(store->active_installation(script.id))->kind, Kind::Script);
}

TEST_CASE(promotion_failure_preserves_active_source_and_values)
{
    auto database = create_database();
    auto store = create_store(*database);
    auto first = make_installation("1"sv, "stable source"sv);
    MUST(store->stage_install(first));
    promote_current_staged(*store, first.id);
    MUST(store->set_value(first.id, "key"sv, "retained"sv));
    MUST(store->stage_install(make_installation("2"sv, "candidate"sv)));
    MUST(database->execute_raw(R"#(
        CREATE TRIGGER reject_active_revision BEFORE UPDATE OF active_revision ON CustomizationInstallations
        BEGIN SELECT RAISE(ABORT, 'promotion interrupted'); END;
    )#"sv));

    auto pending = MUST(store->pending_installation(first.id));
    auto active = MUST(store->active_revisioned_installation(first.id));
    EXPECT(store->promote_staged(first.id, pending->revision, active->revision).is_error());
    EXPECT_EQ(MUST(store->active_installation(first.id))->source, "stable source"_string);
    EXPECT_EQ(MUST(store->get_value(first.id, "key"sv))->data, "retained"_string);
}

TEST_CASE(multi_import_staging_rolls_back_if_a_later_row_fails)
{
    auto database = create_database();
    auto store = create_store(*database);
    MUST(database->execute_raw(R"#(
        CREATE TRIGGER reject_second_import BEFORE INSERT ON CustomizationRevisions
        WHEN NEW.id = 'second'
        BEGIN SELECT RAISE(ABORT, 'blocked import'); END;
    )#"sv));
    auto first = make_installation("1"sv, "first"sv);
    first.id = "first"_string;
    auto second = make_installation("1"sv, "second"sv);
    second.id = "second"_string;
    EXPECT(store->stage_import({ first, second }).is_error());
    EXPECT(MUST(store->list_installations(0, 10)).is_empty());
}

TEST_CASE(setting_unknown_installation_fails)
{
    auto database = create_database();
    auto store = create_store(*database);
    EXPECT(store->set_enabled("missing"sv, true).is_error());
}

TEST_CASE(uninstall_removes_active_pending_revisions_and_values_atomically)
{
    auto database = create_database();
    auto store = create_store(*database);
    auto installation = make_installation("1"sv, "active"sv);
    MUST(store->stage_install(installation));
    promote_current_staged(*store, installation.id);
    MUST(store->set_value(installation.id, "saved"sv, "value"sv));
    MUST(store->stage_install(make_installation("2"sv, "pending"sv)));

    MUST(store->remove_installation(installation.id));
    EXPECT(!MUST(store->active_revisioned_installation(installation.id)).has_value());
    EXPECT(!MUST(store->pending_installation(installation.id)).has_value());
    EXPECT(!MUST(store->get_value(installation.id, "saved"sv)).has_value());
    EXPECT(store->remove_installation(installation.id).is_error());
    EXPECT(store->set_value(installation.id, "after-uninstall"sv, "x"sv).is_error());
    EXPECT(MUST(store->list_installations(0, 10)).is_empty());
}

TEST_CASE(installation_revision_ceiling_rejects_allocation_before_overflow)
{
    auto database = create_database();
    auto store = create_store(*database);
    auto installation = make_installation("1"sv, "active source"sv);
    MUST(store->stage_install(installation));
    promote_current_staged(*store, installation.id);
    MUST(database->execute_raw("UPDATE CustomizationInstallations SET next_revision = 4294967295 WHERE id = 'demo-installation';"sv));

    auto maximum_revision = MUST(store->stage_install(make_installation("2"sv, "maximum revision"sv)));
    EXPECT_EQ(maximum_revision, NumericLimits<u32>::max());
    EXPECT(store->stage_install(make_installation("3"sv, "cannot allocate"sv)).is_error());
    auto retained_pending = MUST(store->pending_installation(installation.id));
    EXPECT(retained_pending.has_value());
    EXPECT_EQ(retained_pending->revision, NumericLimits<u32>::max());
    EXPECT_EQ(retained_pending->installation.source, "maximum revision"_string);
    EXPECT_EQ(MUST(store->active_installation(installation.id))->source, "active source"_string);
}

TEST_CASE(uninstall_failure_restores_values_active_and_pending_revisions)
{
    auto database = create_database();
    auto store = create_store(*database);
    auto installation = make_installation("1"sv, "active source"sv);
    MUST(store->stage_install(installation));
    promote_current_staged(*store, installation.id);
    MUST(store->set_value(installation.id, "persisted"sv, "should remain"sv));
    MUST(store->stage_install(make_installation("2"sv, "pending source"sv)));
    auto pending_before = MUST(store->pending_installation(installation.id));
    VERIFY(pending_before.has_value());

    MUST(database->execute_raw(R"#(
        CREATE TRIGGER reject_revision_removal BEFORE DELETE ON CustomizationRevisions
        BEGIN SELECT RAISE(ABORT, 'uninstall interrupted'); END;
    )#"sv));
    EXPECT(store->remove_installation(installation.id).is_error());

    EXPECT_EQ(MUST(store->active_installation(installation.id))->source, "active source"_string);
    EXPECT_EQ(MUST(store->pending_installation(installation.id))->revision, pending_before->revision);
    EXPECT_EQ(MUST(store->get_value(installation.id, "persisted"sv))->data, "should remain"_string);
}

TEST_CASE(v2_migration_initializes_revision_counter_from_active_and_staged_rows)
{
    auto database = create_database();
    MUST(database->execute_raw(R"#(
        CREATE TABLE SchemaVersions (store TEXT PRIMARY KEY, version INTEGER NOT NULL);
        INSERT INTO SchemaVersions (store, version) VALUES ('Customization', 2);
        CREATE TABLE CustomizationInstallations (id TEXT PRIMARY KEY, active_revision INTEGER NOT NULL DEFAULT 0);
        CREATE TABLE CustomizationRevisions (
            id TEXT NOT NULL, revision INTEGER NOT NULL, kind INTEGER NOT NULL, name TEXT NOT NULL,
            version TEXT NOT NULL, source TEXT NOT NULL, grants_json TEXT NOT NULL,
            dependencies_json TEXT NOT NULL, item_order INTEGER NOT NULL, enabled INTEGER NOT NULL,
            local_edits INTEGER NOT NULL, staged INTEGER NOT NULL, provenance_json TEXT NOT NULL DEFAULT '{}',
            PRIMARY KEY (id, revision)
        );
        CREATE TABLE CustomizationValues (
            id TEXT NOT NULL, key TEXT NOT NULL, data TEXT NOT NULL, revision INTEGER NOT NULL,
            PRIMARY KEY (id, key)
        );
        CREATE INDEX CustomizationRevisionStage ON CustomizationRevisions(id, staged, revision);
        INSERT INTO CustomizationInstallations (id, active_revision) VALUES ('demo-installation', 1);
        INSERT INTO CustomizationRevisions VALUES ('demo-installation', 1, 0, 'Demo script', '1', 'active', '[]', '[]', 5, 1, 0, 0, '{}');
        INSERT INTO CustomizationRevisions VALUES ('demo-installation', 8, 0, 'Demo script', '8', 'staged', '[]', '[]', 5, 1, 0, 1, '{}');
    )#"sv));

    MUST(Store::migrate_schema(*database));
    auto store = MUST(Store::create(database));
    auto next_revision = MUST(store->stage_install(make_installation("9"sv, "new candidate"sv)));
    EXPECT_EQ(next_revision, 9u);
    EXPECT_EQ(MUST(store->active_installation("demo-installation"sv))->source, "active"_string);
    EXPECT_EQ(MUST(store->pending_installation("demo-installation"sv))->installation.source, "new candidate"_string);
}

TEST_CASE(value_storage_has_a_per_installation_byte_quota)
{
    auto database = create_database();
    auto store = create_store(*database);
    auto installation = make_installation("1"sv, "source"sv);
    MUST(store->stage_install(installation));
    promote_current_staged(*store, installation.id);
    auto one_megabyte = ByteString::repeated('x', 1024 * 1024);
    for (u8 index = 0; index < 16; ++index) {
        auto key = ByteString::formatted("key-{}", index);
        MUST(store->set_value(installation.id, key, one_megabyte));
    }
    EXPECT(store->set_value(installation.id, "extra"sv, "x"sv).is_error());

    auto utf8_database = create_database();
    auto utf8_store = create_store(*utf8_database);
    MUST(utf8_store->stage_install(installation));
    promote_current_staged(*utf8_store, installation.id);
    auto half_megabyte_characters = ByteString::repeated("é"sv, 512 * 1024);
    for (u8 index = 0; index < 16; ++index) {
        auto key = ByteString::formatted("utf8-key-{}", index);
        MUST(utf8_store->set_value(installation.id, key, half_megabyte_characters));
    }
    EXPECT(utf8_store->set_value(installation.id, "utf8-extra"sv, "é"sv).is_error());
}

TEST_CASE(persisted_customization_survives_database_reopen)
{
    auto database_directory = ByteString::formatted(
        "{}/ladybird-customization-store-test-{}",
        Core::StandardPaths::tempfile_directory(),
        generate_random_uuid());
    MUST(Core::Directory::create(database_directory, Core::Directory::CreateDirectories::Yes));
    auto cleanup = ScopeGuard([&] {
        MUST(FileSystem::remove(database_directory, FileSystem::RecursionMode::Allowed));
    });

    {
        auto database = MUST(Database::Database::create(database_directory, "Customization"sv));
        auto store = create_store(*database);
        auto installation = make_installation("1"sv, "persistent source"sv);
        MUST(store->stage_install(installation));
        promote_current_staged(*store, installation.id);
        MUST(store->set_value(installation.id, "saved"sv, "value"sv));
    }

    {
        auto database = MUST(Database::Database::create(database_directory, "Customization"sv));
        auto store = create_store(*database);
        EXPECT_EQ(MUST(store->active_installation("demo-installation"sv))->source, "persistent source"_string);
        EXPECT_EQ(MUST(store->get_value("demo-installation"sv, "saved"sv))->data, "value"_string);
    }
}
