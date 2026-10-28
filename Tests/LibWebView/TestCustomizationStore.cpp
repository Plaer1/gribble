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

TEST_CASE(staged_revision_promotes_and_rolls_back_without_losing_values)
{
    auto database = create_database();
    auto store = create_store(*database);
    MUST(store->stage_install(make_installation("1"sv, "first"sv)));
    MUST(store->promote_staged("demo-installation"sv));
    MUST(store->set_value("demo-installation"sv, "counter"sv, "42"sv));

    MUST(store->stage_install(make_installation("2"sv, "second"sv)));
    MUST(store->stage_install(make_installation("3"sv, "third"sv)));
    MUST(store->promote_staged("demo-installation"sv));
    EXPECT_EQ(MUST(store->active_installation("demo-installation"sv))->source, "third"_string);
    EXPECT(store->promote_staged("demo-installation"sv).is_error());
    MUST(store->rollback("demo-installation"sv));
    EXPECT_EQ(MUST(store->active_installation("demo-installation"sv))->source, "first"_string);
    EXPECT_EQ(MUST(store->get_value("demo-installation"sv, "counter"sv))->data, "42"_string);
}

TEST_CASE(local_edits_require_explicit_promotion_permission)
{
    auto database = create_database();
    auto store = create_store(*database);
    auto original = make_installation("1"sv, "edited locally"sv);
    original.has_local_edits = true;
    MUST(store->stage_install(original));
    MUST(store->promote_staged("demo-installation"sv));
    MUST(store->stage_install(make_installation("2"sv, "remote update"sv)));
    EXPECT(store->promote_staged("demo-installation"sv).is_error());
    auto still_local = make_installation("2"sv, "incoming with flag"sv);
    still_local.has_local_edits = true;
    MUST(store->stage_install(still_local));
    EXPECT(store->promote_staged("demo-installation"sv).is_error());
    MUST(store->promote_staged("demo-installation"sv, true));
}

TEST_CASE(store_instances_are_isolated_and_summaries_are_paged)
{
    auto first_database = create_database();
    auto second_database = create_database();
    auto first = create_store(*first_database);
    auto second = create_store(*second_database);
    auto one = make_installation("1"sv, "source one"sv);
    MUST(first->stage_install(one));
    MUST(first->promote_staged(one.id));
    auto two = make_installation("1"sv, "source two"sv);
    two.id = "other-installation"_string;
    MUST(first->stage_install(two));
    MUST(first->promote_staged(two.id));
    EXPECT(!MUST(second->active_installation(one.id)).has_value());
    EXPECT_EQ(MUST(first->list_installations(0, 1)).size(), 1u);
    EXPECT_EQ(MUST(first->list_installations(1, 1)).size(), 1u);
    EXPECT(first->list_installations(0, 501).is_error());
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
    MUST(store->promote_staged(script.id));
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
    MUST(store->promote_staged(first.id));
    MUST(store->set_value(first.id, "key"sv, "retained"sv));
    MUST(store->stage_install(make_installation("2"sv, "candidate"sv)));
    MUST(database->execute_raw(R"#(
        CREATE TRIGGER reject_active_revision BEFORE UPDATE OF active_revision ON CustomizationInstallations
        BEGIN SELECT RAISE(ABORT, 'promotion interrupted'); END;
    )#"sv));

    EXPECT(store->promote_staged(first.id).is_error());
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

TEST_CASE(value_storage_has_a_per_installation_byte_quota)
{
    auto database = create_database();
    auto store = create_store(*database);
    auto installation = make_installation("1"sv, "source"sv);
    MUST(store->stage_install(installation));
    MUST(store->promote_staged(installation.id));
    auto one_megabyte = ByteString::repeated('x', 1024 * 1024);
    for (u8 index = 0; index < 16; ++index) {
        auto key = ByteString::formatted("key-{}", index);
        MUST(store->set_value(installation.id, key, one_megabyte));
    }
    EXPECT(store->set_value(installation.id, "extra"sv, "x"sv).is_error());

    auto utf8_database = create_database();
    auto utf8_store = create_store(*utf8_database);
    MUST(utf8_store->stage_install(installation));
    MUST(utf8_store->promote_staged(installation.id));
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
        MUST(store->promote_staged(installation.id));
        MUST(store->set_value(installation.id, "saved"sv, "value"sv));
    }

    {
        auto database = MUST(Database::Database::create(database_directory, "Customization"sv));
        auto store = create_store(*database);
        EXPECT_EQ(MUST(store->active_installation("demo-installation"sv))->source, "persistent source"_string);
        EXPECT_EQ(MUST(store->get_value("demo-installation"sv, "saved"sv))->data, "value"_string);
    }
}
