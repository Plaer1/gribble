/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Base64.h>
#include <AK/Hex.h>
#include <AK/NumericLimits.h>
#include <AK/Random.h>
#include <AK/ScopeGuard.h>
#include <AK/StringBuilder.h>
#include <LibCore/Directory.h>
#include <LibCore/StandardPaths.h>
#include <LibCrypto/Hash/Hash.h>
#include <LibDatabase/Database.h>
#include <LibFileSystem/FileSystem.h>
#include <LibTest/TestCase.h>
#include <LibUserCSSCompilerClient/CompilerIdentity.h>
#include <LibWebView/Customization/Store.h>

using namespace WebView::Customization;

static NonnullRefPtr<Database::Database> create_database()
{
    return MUST(Database::Database::create_memory_backed({ .foreign_keys = Database::Database::ForeignKeys::Yes }));
}

static String sha256_source_for_test(StringView source)
{
    return MUST(String::from_byte_string(encode_hex(Crypto::Hash::digest(Crypto::Hash::HashKind::SHA256, source.bytes()).bytes())));
}

static NonnullOwnPtr<Store> create_store(Database::Database& database)
{
    MUST(Store::migrate_schema(database));
    return MUST(Store::create(database));
}

static constexpr StringView bundled_youtube_source = R"SCRIPT(// ==UserScript==
// @name YouTube Windowed Fullscreen
// @namespace https://ladybird.org/gribble
// @version 1.0.0
// @match https://www.youtube.com/*
// @grant none
// ==/UserScript==

)SCRIPT"sv;
static constexpr StringView bundled_youtube_id = "gribble-youtube-windowed-fullscreen"sv;

static Installation make_bundled_youtube_installation()
{
    return Installation {
        .id = MUST(String::from_utf8(bundled_youtube_id)),
        .kind = Kind::Script,
        .name = "YouTube Windowed Fullscreen"_string,
        .version = "1.0.0"_string,
        .source = MUST(String::from_utf8(bundled_youtube_source)),
        .grants = {},
        .dependencies = {},
        .order = 0,
        .enabled = true,
    };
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
    MUST(store.promote_staged(id, pending->revision, expected_active_revision, pending->installation_incarnation, pending->mutation_generation, allow_overwrite_local_edits));
}

static ErrorOr<void> promote_with_current_incarnation(Store& store, StringView id, u32 revision, Optional<u32> expected_active_revision, bool allow_overwrite_local_edits = false)
{
    auto incarnation = TRY(store.installation_incarnation(id));
    if (!incarnation.has_value())
        return Error::from_string_literal("Installation is missing its incarnation");
    auto mutation_generation = TRY(store.mutation_generation(id));
    if (!mutation_generation.has_value())
        return Error::from_string_literal("Installation is missing its mutation generation");
    return store.promote_staged(id, revision, expected_active_revision, *incarnation, *mutation_generation, allow_overwrite_local_edits);
}

static ErrorOr<void> rollback_current(Store& store, StringView id)
{
    auto active = TRY(store.active_revisioned_installation(id));
    if (!active.has_value())
        return Error::from_string_literal("Installation is not active");
    return store.rollback(id, active->installation_incarnation, active->revision, active->mutation_generation);
}

static ErrorOr<void> remove_current(Store& store, StringView id)
{
    auto active = TRY(store.active_revisioned_installation(id));
    if (!active.has_value())
        return Error::from_string_literal("Installation is not active");
    return store.remove_installation(id, active->installation_incarnation, active->revision, active->mutation_generation);
}

static ErrorOr<i64> set_enabled_current(Store& store, StringView id, bool enabled)
{
    auto active = TRY(store.active_revisioned_installation(id));
    if (!active.has_value())
        return Error::from_string_literal("Installation is not active");
    return store.set_enabled(id, active->installation_incarnation, active->revision, active->mutation_generation, enabled);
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
    EXPECT(promote_with_current_incarnation(*store, "demo-installation"sv, 2, 3).is_error());
    MUST(rollback_current(*store, "demo-installation"sv));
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
    EXPECT(promote_with_current_incarnation(*store, "demo-installation"sv, superseded_revision, initial_revision).is_error());
    auto still_pending = MUST(store->pending_installation("demo-installation"sv));
    EXPECT(still_pending.has_value());
    EXPECT_EQ(still_pending->revision, current_candidate_revision);
    EXPECT_EQ(MUST(store->active_installation("demo-installation"sv))->source, "initial"_string);

    MUST(promote_with_current_incarnation(*store, "demo-installation"sv, current_candidate_revision, initial_revision));
    auto newer_candidate_revision = MUST(store->stage_install(make_installation("4"sv, "newer candidate"sv)));
    EXPECT(promote_with_current_incarnation(*store, "demo-installation"sv, newer_candidate_revision, initial_revision).is_error());
    auto current_active = MUST(store->active_revisioned_installation("demo-installation"sv));
    EXPECT(current_active.has_value());
    EXPECT_EQ(current_active->revision, current_candidate_revision);
    MUST(promote_with_current_incarnation(*store, "demo-installation"sv, newer_candidate_revision, current_active->revision));
}

TEST_CASE(order_move_is_revision_checked_atomic_and_preserves_installation_state)
{
    auto database = create_database();
    auto store = create_store(*database);
    auto first = make_installation("1"sv, "source a"sv);
    first.id = "order-a"_string;
    first.name = "Order A"_string;
    first.order = 0;
    auto first_revision = MUST(store->stage_install(first));
    MUST(promote_with_current_incarnation(*store, first.id, first_revision, {}));

    auto second = first;
    second.id = "order-b"_string;
    second.name = "Order B"_string;
    second.source = "source b"_string;
    auto second_revision = MUST(store->stage_install(second));
    MUST(promote_with_current_incarnation(*store, second.id, second_revision, {}));

    auto second_update = second;
    second_update.version = "2"_string;
    second_update.source = "source b updated"_string;
    auto second_updated_revision = MUST(store->stage_install(second_update));
    MUST(promote_with_current_incarnation(*store, second.id, second_updated_revision, second_revision));

    auto third = first;
    third.id = "order-c"_string;
    third.name = "Order C"_string;
    third.source = "source c"_string;
    third.order = 2;
    auto third_revision = MUST(store->stage_install(third));
    MUST(promote_with_current_incarnation(*store, third.id, third_revision, {}));
    MUST(store->set_value("order-b"sv, "retained"sv, "value"sv));
    auto original_ordering = MUST(store->list_installations(0, 10));
    auto original_generation = original_ordering[1].order_generation;

    MUST(database->execute_raw(R"#(
        CREATE TRIGGER reject_order_update BEFORE UPDATE OF item_order ON CustomizationRevisions
        WHEN OLD.id = 'order-a'
        BEGIN SELECT RAISE(ABORT, 'order update interrupted'); END;
    )#"sv));
    EXPECT(store->move_installation("order-b"sv, second_updated_revision, 0, original_generation, true).is_error());
    auto unchanged = MUST(store->list_installations(0, 10));
    EXPECT_EQ(unchanged[0].id, "order-a"sv);
    EXPECT_EQ(unchanged[1].id, "order-b"sv);
    EXPECT_EQ(MUST(store->get_value("order-b"sv, "retained"sv))->data, "value"sv);
    MUST(database->execute_raw("DROP TRIGGER reject_order_update;"sv));

    auto moved_order = MUST(store->move_installation("order-b"sv, second_updated_revision, 0, original_generation, true));
    VERIFY(moved_order.order.has_value());
    EXPECT_EQ(*moved_order.order, 0);
    EXPECT_EQ(moved_order.global_index, 0u);
    EXPECT_EQ(moved_order.affected_installation_ids.size(), 3u);
    auto page = MUST(store->list_installations(0, 10));
    EXPECT_EQ(page.size(), 3u);
    EXPECT_EQ(page[0].id, "order-b"sv);
    EXPECT_EQ(page[1].id, "order-a"sv);
    EXPECT_EQ(page[2].id, "order-c"sv);
    EXPECT_EQ(page[0].active_revision, second_updated_revision);
    EXPECT_EQ(MUST(store->active_installation("order-b"sv))->source, "source b updated"sv);
    EXPECT_EQ(MUST(store->get_value("order-b"sv, "retained"sv))->data, "value"sv);
    // The C row kept numeric order 2, but its same-kind neighbor changed. A stale list
    // generation must reject its move even though its own source revision and order did not.
    EXPECT(store->move_installation("order-c"sv, third_revision, 2, original_generation, true).is_error());
    EXPECT(store->move_installation("order-b"sv, first_revision, 0, page[0].order_generation, false).is_error());
    EXPECT(store->move_installation("order-b"sv, second_updated_revision, 0, original_generation, true).is_error());
    EXPECT(!MUST(store->move_installation("order-b"sv, second_updated_revision, 0, page[0].order_generation, true)).order.has_value());
    MUST(rollback_current(*store, "order-b"sv));
    EXPECT_EQ(MUST(store->active_installation("order-b"sv))->source, "source b"sv);
    EXPECT_EQ(MUST(store->list_installations(0, 10))[0].id, "order-b"sv);
    auto before_c_move = MUST(store->list_installations(0, 10));
    auto moved_across_page = MUST(store->move_installation("order-c"sv, third_revision, before_c_move[2].order, before_c_move[2].order_generation, true));
    VERIFY(moved_across_page.order.has_value());
    EXPECT_EQ(*moved_across_page.order, 1);
    EXPECT_EQ(moved_across_page.global_index, 1u);
    EXPECT_EQ(MUST(store->list_installations(1, 1))[0].id, "order-c"sv);
    auto after_c_move = MUST(store->list_installations(0, 10));
    MUST(store->move_installation("order-c"sv, third_revision, after_c_move[1].order, after_c_move[1].order_generation, false));
    EXPECT_EQ(MUST(store->list_installations(1, 1))[0].id, "order-a"sv);

    auto first_style = make_installation("1"sv, "style a"sv);
    first_style.id = "style-a"_string;
    first_style.kind = Kind::Style;
    first_style.name = "Style A"_string;
    first_style.order = 5;
    auto first_style_revision = MUST(store->stage_install(first_style));
    MUST(promote_with_current_incarnation(*store, first_style.id, first_style_revision, {}));
    auto second_style = first_style;
    second_style.id = "style-b"_string;
    second_style.name = "Style B"_string;
    second_style.source = "style b"_string;
    second_style.order = 10;
    auto second_style_revision = MUST(store->stage_install(second_style));
    MUST(promote_with_current_incarnation(*store, second_style.id, second_style_revision, {}));
    auto before_style_move = MUST(store->list_installations(0, 10));
    i64 style_order_value = 0;
    i64 style_generation = 0;
    for (auto const& summary : before_style_move) {
        if (summary.id == second_style.id) {
            style_order_value = summary.order;
            style_generation = summary.order_generation;
        }
    }
    auto style_move = MUST(store->move_installation(second_style.id, second_style_revision, style_order_value, style_generation, true));
    EXPECT_EQ(style_move.global_index, 0u);
    Vector<String> script_order;
    Vector<String> style_order;
    for (auto const& summary : MUST(store->list_installations(0, 10))) {
        if (summary.kind == Kind::Script)
            script_order.append(summary.id);
        else
            style_order.append(summary.id);
    }
    EXPECT_EQ(style_order.size(), 2u);
    EXPECT_EQ(style_order[0], "style-b"sv);
    EXPECT_EQ(style_order[1], "style-a"sv);
    EXPECT_EQ(script_order[0], "order-b"sv);
    EXPECT_EQ(script_order[1], "order-a"sv);
}

TEST_CASE(order_move_index_is_kind_relative_across_mixed_page_boundary)
{
    auto database = create_database();
    auto store = create_store(*database);
    for (size_t i = 0; i < 100; ++i) {
        auto script = make_installation("1"sv, "script"sv);
        script.id = MUST(String::formatted("a-script-{:03}", i));
        script.order = 0;
        auto revision = MUST(store->stage_install(script));
        MUST(promote_with_current_incarnation(*store, script.id, revision, {}));
    }
    auto exactly_full_script_page = MUST(store->search_installations_page(""sv, Kind::Script, 0, 100));
    EXPECT_EQ(exactly_full_script_page.items.size(), 100u);
    EXPECT(!exactly_full_script_page.has_more);
    auto extra_script = make_installation("1"sv, "script"sv);
    extra_script.id = "a-script-100"_string;
    extra_script.order = 0;
    auto extra_script_revision = MUST(store->stage_install(extra_script));
    MUST(promote_with_current_incarnation(*store, extra_script.id, extra_script_revision, {}));
    auto first_script_page = MUST(store->search_installations_page(""sv, Kind::Script, 0, 100));
    EXPECT_EQ(first_script_page.items.size(), 100u);
    EXPECT(first_script_page.has_more);
    auto final_script_page = MUST(store->search_installations_page(""sv, Kind::Script, 100, 100));
    EXPECT_EQ(final_script_page.items.size(), 1u);
    EXPECT(!final_script_page.has_more);
    auto style_a = make_installation("1"sv, "style a"sv);
    style_a.id = "z-style-a"_string;
    style_a.kind = Kind::Style;
    style_a.order = 1;
    auto style_a_revision = MUST(store->stage_install(style_a));
    MUST(promote_with_current_incarnation(*store, style_a.id, style_a_revision, {}));
    auto style_b = style_a;
    style_b.id = "z-style-b"_string;
    style_b.order = 2;
    auto style_b_revision = MUST(store->stage_install(style_b));
    MUST(promote_with_current_incarnation(*store, style_b.id, style_b_revision, {}));

    auto mixed = MUST(store->list_installations(0, 200));
    Summary style_b_summary;
    for (auto const& summary : mixed) {
        if (summary.id == style_b.id)
            style_b_summary = summary;
    }
    auto move = MUST(store->move_installation(style_b.id, style_b_revision, style_b_summary.order, style_b_summary.order_generation, true));
    EXPECT(move.order.has_value());
    EXPECT_EQ(move.global_index, 0u);
    auto style_first_page = MUST(store->search_installations(""sv, Kind::Style, 0, 1));
    EXPECT_EQ(style_first_page.size(), 1u);
    EXPECT_EQ(style_first_page[0].id, style_b.id);
    EXPECT_EQ(MUST(store->search_installations(""sv, Kind::Style, 1, 1))[0].id, style_a.id);

    MUST(set_enabled_current(*store, style_a.id, false));
    auto enabled = MUST(store->injection_candidates());
    EXPECT_EQ(enabled.size(), 102u);
    auto catalog = MUST(store->list_installations(0, 200));
    size_t position = 0;
    for (auto const& item : catalog) {
        if (!item.enabled)
            continue;
        VERIFY(position < enabled.size());
        auto const& candidate = enabled[position++];
        EXPECT_EQ(candidate.id, item.id);
        EXPECT_EQ(candidate.kind, item.kind);
        EXPECT_EQ(candidate.revision, item.active_revision);
        EXPECT_EQ(candidate.incarnation, item.installation_incarnation);
    }
}

TEST_CASE(order_generation_schema_migrates_existing_installations)
{
    auto database = create_database();
    MUST(database->execute_raw(R"#(
        CREATE TABLE SchemaVersions (store TEXT PRIMARY KEY, version INTEGER NOT NULL);
        INSERT INTO SchemaVersions (store, version) VALUES ('Customization', 4);
        CREATE TABLE CustomizationInstallations (
            id TEXT PRIMARY KEY,
            active_revision INTEGER NOT NULL DEFAULT 0,
            next_revision INTEGER NOT NULL DEFAULT 1
        );
        CREATE TABLE CustomizationRevisions (
            id TEXT NOT NULL, revision INTEGER NOT NULL, kind INTEGER NOT NULL, name TEXT NOT NULL,
            version TEXT NOT NULL, source TEXT NOT NULL, grants_json TEXT NOT NULL,
            dependencies_json TEXT NOT NULL, item_order INTEGER NOT NULL, enabled INTEGER NOT NULL,
            local_edits INTEGER NOT NULL, staged INTEGER NOT NULL, provenance_json TEXT NOT NULL DEFAULT '{}',
            PRIMARY KEY (id, revision),
            FOREIGN KEY (id) REFERENCES CustomizationInstallations(id) ON DELETE CASCADE
        );
        CREATE TABLE CustomizationValues (
            id TEXT NOT NULL, key TEXT NOT NULL, data TEXT NOT NULL, revision INTEGER NOT NULL,
            PRIMARY KEY (id, key),
            FOREIGN KEY (id) REFERENCES CustomizationInstallations(id) ON DELETE CASCADE
        );
        CREATE INDEX CustomizationRevisionStage ON CustomizationRevisions(id, staged, revision);
        CREATE TABLE CustomizationDependencyCache (
            url TEXT PRIMARY KEY, content_type TEXT NOT NULL, body_base64 TEXT NOT NULL, fetched_at INTEGER NOT NULL
        );
        INSERT INTO CustomizationInstallations (id, active_revision, next_revision)
            VALUES ('demo-installation', 1, 2);
        INSERT INTO CustomizationRevisions
            VALUES ('demo-installation', 1, 0, 'Demo script', '1', 'existing source', '[]', '[]', 5, 1, 0, 0, '{}');
    )#"sv));

    MUST(Store::migrate_schema(*database));
    auto store = MUST(Store::create(database));

    auto summaries = MUST(store->list_installations(0, 10));
    VERIFY(summaries.size() == 1u);
    EXPECT_EQ(summaries[0].order_generation, 1);
    EXPECT_EQ(MUST(store->active_installation("demo-installation"sv))->source, "existing source"sv);
    EXPECT(MUST(store->installation_incarnation("demo-installation"sv)).has_value());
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
    EXPECT(promote_with_current_incarnation(*store, "demo-installation"sv, pending->revision, active->revision).is_error());
    auto still_local = make_installation("2"sv, "incoming with flag"sv);
    still_local.has_local_edits = true;
    MUST(store->stage_install(still_local));
    pending = MUST(store->pending_installation("demo-installation"sv));
    active = MUST(store->active_revisioned_installation("demo-installation"sv));
    EXPECT(promote_with_current_incarnation(*store, "demo-installation"sv, pending->revision, active->revision).is_error());
    MUST(promote_with_current_incarnation(*store, "demo-installation"sv, pending->revision, active->revision, true));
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
    MUST(persistent->set_site_disabled(persistent_installation.id, "profile.example"sv, true));
    MUST(private_store->set_site_disabled(private_installation.id, "private.example"sv, true));

    EXPECT_EQ(MUST(persistent->active_installation(persistent_installation.id))->source, "profile source"_string);
    EXPECT_EQ(MUST(private_store->active_installation(private_installation.id))->source, "private source"_string);
    EXPECT(MUST(persistent->is_site_disabled(persistent_installation.id, "profile.example"sv)));
    EXPECT(!MUST(persistent->is_site_disabled(persistent_installation.id, "private.example"sv)));
    EXPECT(MUST(private_store->is_site_disabled(private_installation.id, "private.example"sv)));
    EXPECT(!MUST(private_store->is_site_disabled(private_installation.id, "profile.example"sv)));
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
    EXPECT(promote_with_current_incarnation(*store, first.id, pending->revision, active->revision).is_error());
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

TEST_CASE(backup_restore_promotes_source_and_replaces_values_atomically)
{
    auto database = create_database();
    auto store = create_store(*database);
    auto install = make_installation("1"sv, "old source"sv);
    MUST(store->stage_install(install));
    promote_current_staged(*store, install.id);
    MUST(store->set_value(install.id, "old"sv, "\"old value\""sv));

    install.version = "2"_string;
    install.source = "new source"_string;
    MUST(store->stage_install(install));
    auto pending = MUST(store->pending_installation(install.id));
    auto active = MUST(store->active_revisioned_installation(install.id));
    VERIFY(pending.has_value());
    VERIFY(active.has_value());
    Vector<Value> restored_values {
        { .key = "new"_string, .data = "\"restored\""_string },
        { .key = "count"_string, .data = "42"_string },
    };

    MUST(store->promote_staged_and_replace_values(install.id, pending->revision, active->revision, pending->installation_incarnation, pending->mutation_generation, false, restored_values));

    EXPECT_EQ(MUST(store->active_installation(install.id))->source, "new source"_string);
    EXPECT(!MUST(store->get_value(install.id, "old"sv)).has_value());
    EXPECT_EQ(MUST(store->get_value(install.id, "new"sv))->data, "\"restored\""_string);
    EXPECT_EQ(MUST(store->get_value(install.id, "count"sv))->data, "42"_string);
    EXPECT(!MUST(store->pending_installation(install.id)).has_value());
}

TEST_CASE(backup_restore_failure_rolls_back_source_candidate_and_all_values)
{
    auto database = create_database();
    auto store = create_store(*database);
    auto install = make_installation("1"sv, "old source"sv);
    MUST(store->stage_install(install));
    promote_current_staged(*store, install.id);
    MUST(store->set_value(install.id, "kept"sv, "\"old value\""sv));
    MUST(store->set_value(install.id, "also-kept"sv, "true"sv));

    install.version = "2"_string;
    install.source = "new source"_string;
    MUST(store->stage_install(install));
    auto pending = MUST(store->pending_installation(install.id));
    auto active = MUST(store->active_revisioned_installation(install.id));
    VERIFY(pending.has_value());
    VERIFY(active.has_value());
    MUST(database->execute_raw(R"#(
        CREATE TRIGGER reject_restored_backup_value BEFORE INSERT ON CustomizationValues
        WHEN NEW.key = 'reject'
        BEGIN SELECT RAISE(ABORT, 'blocked restored value'); END;
    )#"sv));
    Vector<Value> restored_values {
        { .key = "kept"_string, .data = "\"new value\""_string },
        { .key = "reject"_string, .data = "false"_string },
    };

    EXPECT(store->promote_staged_and_replace_values(install.id, pending->revision, active->revision, pending->installation_incarnation, pending->mutation_generation, false, restored_values).is_error());
    EXPECT_EQ(MUST(store->active_installation(install.id))->source, "old source"_string);
    EXPECT_EQ(MUST(store->get_value(install.id, "kept"sv))->data, "\"old value\""_string);
    EXPECT_EQ(MUST(store->get_value(install.id, "also-kept"sv))->data, "true"_string);
    EXPECT(!MUST(store->get_value(install.id, "reject"sv)).has_value());
    auto still_pending = MUST(store->pending_installation(install.id));
    VERIFY(still_pending.has_value());
    EXPECT_EQ(still_pending->revision, pending->revision);
    EXPECT_EQ(still_pending->installation.source, "new source"_string);
}

TEST_CASE(backup_restore_rejects_duplicate_malformed_and_stale_values_before_mutation)
{
    auto database = create_database();
    auto store = create_store(*database);
    auto install = make_installation("1"sv, "old source"sv);
    MUST(store->stage_install(install));
    promote_current_staged(*store, install.id);
    MUST(store->set_value(install.id, "kept"sv, "\"old value\""sv));
    install.version = "2"_string;
    install.source = "new source"_string;
    MUST(store->stage_install(install));
    auto pending = MUST(store->pending_installation(install.id));
    auto active = MUST(store->active_revisioned_installation(install.id));
    VERIFY(pending.has_value());
    VERIFY(active.has_value());

    Vector<Value> duplicate_values {
        { .key = "same"_string, .data = "1"_string },
        { .key = "same"_string, .data = "2"_string },
    };
    EXPECT(store->promote_staged_and_replace_values(install.id, pending->revision, active->revision, pending->installation_incarnation, pending->mutation_generation, false, duplicate_values).is_error());
    Vector<Value> malformed_values { { .key = "bad"_string, .data = "not-json"_string } };
    EXPECT(store->promote_staged_and_replace_values(install.id, pending->revision, active->revision, pending->installation_incarnation, pending->mutation_generation, false, malformed_values).is_error());
    Vector<Value> valid_values { { .key = "kept"_string, .data = "\"new value\""_string } };
    EXPECT(store->promote_staged_and_replace_values(install.id, pending->revision, active->revision, pending->installation_incarnation, pending->mutation_generation + 1, false, valid_values).is_error());

    EXPECT_EQ(MUST(store->active_installation(install.id))->source, "old source"_string);
    EXPECT_EQ(MUST(store->get_value(install.id, "kept"sv))->data, "\"old value\""_string);
    auto still_pending = MUST(store->pending_installation(install.id));
    VERIFY(still_pending.has_value());
    EXPECT_EQ(still_pending->revision, pending->revision);
}

TEST_CASE(backup_restore_value_count_and_aggregate_quotas_are_checked_before_mutation)
{
    auto database = create_database();
    auto store = create_store(*database);
    auto install = make_installation("1"sv, "old source"sv);
    MUST(store->stage_install(install));
    promote_current_staged(*store, install.id);
    MUST(store->set_value(install.id, "kept"sv, "\"old value\""sv));
    install.version = "2"_string;
    install.source = "new source"_string;
    MUST(store->stage_install(install));
    auto pending = MUST(store->pending_installation(install.id));
    auto active = MUST(store->active_revisioned_installation(install.id));
    VERIFY(pending.has_value());
    VERIFY(active.has_value());

    Vector<Value> too_many_values;
    for (size_t i = 0; i < 10'001; ++i)
        too_many_values.append({ .key = MUST(String::formatted("k{}", i)), .data = "null"_string });
    EXPECT(store->promote_staged_and_replace_values(install.id, pending->revision, active->revision, pending->installation_incarnation, pending->mutation_generation, false, too_many_values).is_error());

    auto one_megabyte_json_string = MUST(String::repeated('x', 1024 * 1024 - 2));
    StringBuilder json_value_builder;
    json_value_builder.append('"');
    json_value_builder.append(one_megabyte_json_string);
    json_value_builder.append('"');
    auto one_megabyte_json_value = json_value_builder.to_string().release_value();
    Vector<Value> too_many_bytes;
    for (size_t i = 0; i < 17; ++i)
        too_many_bytes.append({ .key = MUST(String::formatted("k{}", i)), .data = one_megabyte_json_value });
    EXPECT(store->promote_staged_and_replace_values(install.id, pending->revision, active->revision, pending->installation_incarnation, pending->mutation_generation, false, too_many_bytes).is_error());

    EXPECT_EQ(MUST(store->active_installation(install.id))->source, "old source"_string);
    EXPECT_EQ(MUST(store->get_value(install.id, "kept"sv))->data, "\"old value\""_string);
    EXPECT(MUST(store->pending_installation(install.id)).has_value());
}

TEST_CASE(setting_unknown_installation_fails)
{
    auto database = create_database();
    auto store = create_store(*database);
    EXPECT(set_enabled_current(*store, "missing"sv, true).is_error());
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

    MUST(remove_current(*store, installation.id));
    EXPECT(!MUST(store->active_revisioned_installation(installation.id)).has_value());
    EXPECT(!MUST(store->pending_installation(installation.id)).has_value());
    EXPECT(!MUST(store->get_value(installation.id, "saved"sv)).has_value());
    EXPECT(remove_current(*store, installation.id).is_error());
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
    // Exercise explicit dependent-row deletion with foreign keys disabled, which
    // is Database::Database's default and is also used by legacy/custom callers.
    auto database = MUST(Database::Database::create_memory_backed());
    MUST(Store::migrate_schema(*database));
    auto store = create_store(*database);
    auto installation = make_installation("1"sv, "active source"sv);
    MUST(store->stage_install(installation));
    promote_current_staged(*store, installation.id);
    MUST(store->set_value(installation.id, "persisted"sv, "should remain"sv));
    MUST(store->set_site_disabled(installation.id, "example.test"sv, true));
    MUST(store->stage_install(make_installation("2"sv, "pending source"sv)));
    auto pending_before = MUST(store->pending_installation(installation.id));
    VERIFY(pending_before.has_value());

    MUST(database->execute_raw(R"#(
        CREATE TRIGGER reject_revision_removal BEFORE DELETE ON CustomizationRevisions
        BEGIN SELECT RAISE(ABORT, 'uninstall interrupted'); END;
    )#"sv));
    EXPECT(remove_current(*store, installation.id).is_error());

    EXPECT_EQ(MUST(store->active_installation(installation.id))->source, "active source"_string);
    EXPECT_EQ(MUST(store->pending_installation(installation.id))->revision, pending_before->revision);
    EXPECT_EQ(MUST(store->get_value(installation.id, "persisted"sv))->data, "should remain"_string);
    EXPECT(MUST(store->is_site_disabled(installation.id, "example.test"sv)));

    MUST(database->execute_raw("DROP TRIGGER reject_revision_removal;"sv));
    MUST(remove_current(*store, installation.id));
    auto reinstalled_revision = MUST(store->stage_install(make_installation("1"sv, "reinstalled source"sv)));
    MUST(promote_with_current_incarnation(*store, installation.id, reinstalled_revision, {}));
    EXPECT(!MUST(store->is_site_disabled(installation.id, "example.test"sv)));
    EXPECT(MUST(store->disabled_sites(installation.id)).is_empty());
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

TEST_CASE(bulk_value_mutations_commit_atomically_and_report_only_changed_keys)
{
    auto database = create_database();
    auto store = create_store(*database);
    auto installation = make_installation("1"sv, "source"sv);
    MUST(store->stage_install(installation));
    promote_current_staged(*store, installation.id);
    MUST(store->set_value(installation.id, "keep"sv, "\"old\""sv));
    MUST(store->set_value(installation.id, "remove"sv, "false"sv));

    Vector<ValueMutation> mutations {
        { .key = "keep"_string, .data = "\"new\""_string },
        { .key = "remove"_string, .data = {} },
        { .key = "add"_string, .data = "[1,2,3]"_string },
    };
    auto changed = MUST(store->apply_value_mutations(installation.id, mutations));
    EXPECT_EQ(changed.size(), 3u);
    EXPECT_EQ(MUST(store->get_value(installation.id, "keep"sv))->data, "\"new\""sv);
    EXPECT(!MUST(store->get_value(installation.id, "remove"sv)).has_value());
    EXPECT_EQ(MUST(store->get_value(installation.id, "add"sv))->data, "[1,2,3]"sv);

    auto unchanged = MUST(store->apply_value_mutations(installation.id, mutations));
    EXPECT(unchanged.is_empty());

    MUST(database->execute_raw(R"#(
        CREATE TRIGGER reject_bulk_value BEFORE INSERT ON CustomizationValues
        WHEN NEW.key = 'reject'
        BEGIN SELECT RAISE(ABORT, 'blocked bulk write'); END;
    )#"sv));
    Vector<ValueMutation> rollback_mutations {
        { .key = "atomic-first"_string, .data = "true"_string },
        { .key = "reject"_string, .data = "false"_string },
    };
    EXPECT(store->apply_value_mutations(installation.id, rollback_mutations).is_error());
    EXPECT(!MUST(store->get_value(installation.id, "atomic-first"sv)).has_value());
    EXPECT(!MUST(store->get_value(installation.id, "reject"sv)).has_value());
    EXPECT_EQ(MUST(store->get_value(installation.id, "keep"sv))->data, "\"new\""sv);
}

TEST_CASE(bulk_value_mutations_preflight_duplicates_invalid_json_and_quota)
{
    auto database = create_database();
    auto store = create_store(*database);
    auto installation = make_installation("1"sv, "source"sv);
    MUST(store->stage_install(installation));
    promote_current_staged(*store, installation.id);
    MUST(store->set_value(installation.id, "existing"sv, "\"retained\""sv));

    Vector<ValueMutation> duplicate_keys {
        { .key = "duplicate"_string, .data = "1"_string },
        { .key = "duplicate"_string, .data = "2"_string },
    };
    EXPECT(store->apply_value_mutations(installation.id, duplicate_keys).is_error());
    Vector<ValueMutation> invalid_json {
        { .key = "new"_string, .data = "not-json"_string },
        { .key = "existing"_string, .data = "\"changed\""_string },
    };
    EXPECT(store->apply_value_mutations(installation.id, invalid_json).is_error());
    EXPECT(!MUST(store->get_value(installation.id, "new"sv)).has_value());
    EXPECT_EQ(MUST(store->get_value(installation.id, "existing"sv))->data, "\"retained\""sv);

    StringBuilder one_megabyte_builder;
    one_megabyte_builder.append('"');
    one_megabyte_builder.append_repeated('x', 1024 * 1024 - 2);
    one_megabyte_builder.append('"');
    auto one_megabyte = MUST(one_megabyte_builder.to_string());
    Vector<ValueMutation> fill_values;
    fill_values.ensure_capacity(16);
    for (size_t index = 0; index < 16; ++index)
        fill_values.append({ .key = MUST(String::formatted("quota-{}", index)), .data = one_megabyte });
    EXPECT(store->apply_value_mutations(installation.id, fill_values).is_error());
    EXPECT(!MUST(store->get_value(installation.id, "quota-0"sv)).has_value());
    EXPECT_EQ(MUST(store->get_value(installation.id, "existing"sv))->data, "\"retained\""sv);
}

TEST_CASE(bulk_value_mutations_preserve_the_1024_entry_limit)
{
    auto database = create_database();
    auto store = create_store(*database);
    auto installation = make_installation("1"sv, "source"sv);
    MUST(store->stage_install(installation));
    promote_current_staged(*store, installation.id);

    Vector<ValueMutation> at_limit;
    at_limit.ensure_capacity(Store::maximum_value_mutation_count);
    for (size_t index = 0; index < Store::maximum_value_mutation_count; ++index)
        at_limit.append({ .key = MUST(String::formatted("key-{}", index)), .data = "0"_string });
    auto changed = MUST(store->apply_value_mutations(installation.id, at_limit));
    EXPECT_EQ(changed.size(), Store::maximum_value_mutation_count);

    Vector<ValueMutation> over_limit = at_limit;
    over_limit.append({ .key = "one-too-many"_string, .data = "1"_string });
    EXPECT(store->apply_value_mutations(installation.id, over_limit).is_error());
    EXPECT(!MUST(store->get_value(installation.id, "one-too-many"sv)).has_value());
}

TEST_CASE(value_deletion_checks_active_revision_inside_transaction)
{
    auto database_directory = ByteString::formatted(
        "{}/ladybird-customization-value-delete-test-{}",
        Core::StandardPaths::tempfile_directory(),
        generate_random_uuid());
    MUST(Core::Directory::create(database_directory, Core::Directory::CreateDirectories::Yes));
    auto cleanup = ScopeGuard([&] {
        MUST(FileSystem::remove(database_directory, FileSystem::RecursionMode::Allowed));
    });

    auto first_database = MUST(Database::Database::create(database_directory, "Customization"sv));
    auto first_store = create_store(*first_database);
    auto initial = make_installation("1"sv, "initial source"sv);
    auto initial_revision = MUST(first_store->stage_install(initial));
    MUST(promote_with_current_incarnation(*first_store, initial.id, initial_revision, {}));
    MUST(first_store->set_value(initial.id, "key"sv, "preserved"sv));

    // A separately opened connection promotes after a caller could have read the old
    // revision. The deletion API must reject that stale expected revision atomically.
    auto second_database = MUST(Database::Database::create(database_directory, "Customization"sv));
    auto second_store = create_store(*second_database);
    auto candidate = MUST(second_store->stage_install(make_installation("2"sv, "updated source"sv)));
    MUST(promote_with_current_incarnation(*second_store, initial.id, candidate, initial_revision));

    EXPECT(first_store->remove_value_for_active_script(initial.id, initial_revision, "key"sv).is_error());
    auto preserved = MUST(first_store->get_value(initial.id, "key"sv));
    VERIFY(preserved.has_value());
    EXPECT_EQ(preserved->data, "preserved"sv);

    MUST(first_store->remove_value_for_active_script(initial.id, candidate, "key"sv));
    EXPECT(!MUST(first_store->get_value(initial.id, "key"sv)).has_value());
    // Missing-key deletion is idempotent for the same active script revision.
    MUST(first_store->remove_value_for_active_script(initial.id, candidate, "key"sv));
}

TEST_CASE(style_variable_update_rejects_a_concurrent_promotion_atomically)
{
    auto database_directory = ByteString::formatted(
        "{}/ladybird-customization-style-variable-cas-test-{}",
        Core::StandardPaths::tempfile_directory(),
        generate_random_uuid());
    MUST(Core::Directory::create(database_directory, Core::Directory::CreateDirectories::Yes));
    auto cleanup = ScopeGuard([&] {
        MUST(FileSystem::remove(database_directory, FileSystem::RecursionMode::Allowed));
    });

    auto first_database = MUST(Database::Database::create(database_directory, "Customization"sv));
    auto first_store = create_store(*first_database);
    auto initial = make_installation("1"sv, "style source one"sv);
    initial.kind = Kind::Style;
    auto initial_revision = MUST(first_store->stage_install(initial));
    MUST(promote_with_current_incarnation(*first_store, initial.id, initial_revision, {}));
    auto initial_active = MUST(first_store->active_revisioned_installation(initial.id));
    VERIFY(initial_active.has_value());
    auto old_variables = "{\"accent\":\"#111111\"}"_string;
    MUST(first_store->set_value_for_active_style(initial.id, initial_active->installation_incarnation, initial_active->revision, initial_active->mutation_generation, "usercss.variables"sv, old_variables));

    auto second_database = MUST(Database::Database::create(database_directory, "Customization"sv));
    auto second_store = create_store(*second_database);
    auto updated = initial;
    updated.version = "2"_string;
    updated.source = "style source two"_string;
    auto updated_revision = MUST(second_store->stage_install(updated));
    MUST(promote_with_current_incarnation(*second_store, initial.id, updated_revision, initial_active->revision));

    EXPECT(first_store->set_value_for_active_style(initial.id, initial_active->installation_incarnation, initial_active->revision, initial_active->mutation_generation, "usercss.variables"sv, "{\"accent\":\"#222222\"}"sv).is_error());
    auto current = MUST(second_store->active_revisioned_installation(initial.id));
    VERIFY(current.has_value());
    EXPECT_EQ(current->revision, updated_revision);
    EXPECT_EQ(current->installation.source, "style source two"sv);
    EXPECT_EQ(MUST(second_store->get_value(initial.id, "usercss.variables"sv))->data, old_variables);
}

TEST_CASE(uso_style_variable_update_validates_cooked_policy_and_preserves_last_good_values)
{
    auto database = create_database();
    auto store = create_store(*database);
    auto style = make_installation("1"sv, ""sv);
    style.kind = Kind::Style;
    style.source = R"(/* ==UserStyle==
@name USO style
@namespace example.test
@version 1
@preprocessor uso
@var text snippet "Snippet" "color: red;"
==/UserStyle== */
.probe { /*[[snippet]]*/ }
)"_string;
    auto revision = MUST(store->stage_install(style));
    MUST(promote_with_current_incarnation(*store, style.id, revision, {}));
    auto active = MUST(store->active_revisioned_installation(style.id));
    VERIFY(active.has_value());

    auto accepted_values = R"({"snippet":"color: blue;"})"sv;
    MUST(store->set_value_for_active_style(style.id, active->installation_incarnation, active->revision, active->mutation_generation, "usercss.variables"sv, accepted_values));
    EXPECT_EQ(MUST(store->get_value(style.id, "usercss.variables"sv))->data, accepted_values);

    auto unsafe_values = R"({"snippet":"background: url(https://example.test/unsafe.png);"})"sv;
    EXPECT(store->set_value_for_active_style(style.id, active->installation_incarnation, active->revision, active->mutation_generation, "usercss.variables"sv, unsafe_values).is_error());
    EXPECT_EQ(MUST(store->get_value(style.id, "usercss.variables"sv))->data, accepted_values);
    EXPECT_EQ(MUST(store->active_installation(style.id))->source, style.source);
}

TEST_CASE(less_artifact_promotion_checks_preimage_and_commits_source_variables_and_cache_atomically)
{
    auto database = create_database();
    auto store = create_store(*database);
    auto style = make_installation("1"sv, "style source one"sv);
    style.kind = Kind::Style;
    String old_source = R"(/* ==UserStyle==
@name Less style
@namespace example.test
@version 1
@preprocessor less
@var color accent "Accent" #111111
==/UserStyle== */
@accent: red;
)"_string;
    style.source = old_source;
    auto first_revision = MUST(store->stage_install(style));
    String old_variables = R"({"accent":"#111111"})"_string;
    auto initial_pending = MUST(store->pending_installation(style.id));
    VERIFY(initial_pending.has_value());
    CompiledStyleArtifact initial_artifact {
        .compiler_identity = MUST(String::from_utf8(UserCSSCompiler::compiler_identity)),
        .source_digest = sha256_source_for_test(old_source),
        .resolved_variables_digest = MUST(compiled_style_variables_digest(old_source, old_variables)),
        .css = "body { color: #111; }"_string,
    };
    MUST(store->promote_staged_with_compiled_style(style.id, first_revision, {}, initial_pending->installation_incarnation, initial_pending->mutation_generation, false, {}, old_variables, initial_artifact));
    auto active = MUST(store->active_revisioned_installation(style.id));
    VERIFY(active.has_value());
    EXPECT(store->set_value(style.id, "usercss.variables"sv, R"({"accent":"#222222"})"sv).is_error());
    EXPECT(store->set_value_for_active_style(style.id, active->installation_incarnation, active->revision, active->mutation_generation, "usercss.variables"sv, R"({"accent":"#222222"})"sv).is_error());

    style.version = "2"_string;
    style.source = R"(/* ==UserStyle==
@name Less style
@namespace example.test
@version 2
@preprocessor less
@var color accent "Accent" #111111
==/UserStyle== */
@accent: red;
)"_string;
    auto candidate_revision = MUST(store->stage_install(style));
    auto pending = MUST(store->pending_installation(style.id));
    active = MUST(store->active_revisioned_installation(style.id));
    VERIFY(pending.has_value() && active.has_value());

    CompiledStyleArtifact artifact {
        .compiler_identity = MUST(String::from_utf8(UserCSSCompiler::compiler_identity)),
        .source_digest = "5744aa50c9e514ccdcc28a9efb9ec7553e3040866ba7cc1a37d5bb6bad979a7d"_string,
        .resolved_variables_digest = MUST(compiled_style_variables_digest(style.source, R"({"accent":"#222222"})"sv)),
        .css = "body { color: #222; }"_string,
    };
    String replacement_variables = R"({"accent":"#222222"})"_string;
    auto expected_variables = Optional<StringView> { old_variables };

    EXPECT(store->promote_staged_with_compiled_style(style.id, candidate_revision, active->revision, active->installation_incarnation, active->mutation_generation, false, "{}"sv, replacement_variables, artifact).is_error());
    EXPECT_EQ(MUST(store->active_installation(style.id))->source, old_source);
    EXPECT_EQ(MUST(store->get_value(style.id, "usercss.variables"sv))->data, old_variables);
    EXPECT(!MUST(store->compiled_style_css(style.id, active->installation_incarnation, candidate_revision, artifact.compiler_identity, artifact.source_digest, artifact.resolved_variables_digest)).has_value());

    MUST(database->execute_raw(R"SQL(
        CREATE TRIGGER reject_compiled_style_artifact BEFORE INSERT ON CustomizationCompiledStyleArtifacts
        BEGIN SELECT RAISE(ABORT, 'blocked style artifact'); END;
    )SQL"sv));
    EXPECT(store->promote_staged_with_compiled_style(style.id, candidate_revision, active->revision, active->installation_incarnation, active->mutation_generation, false, expected_variables, replacement_variables, artifact).is_error());
    EXPECT_EQ(MUST(store->active_installation(style.id))->source, old_source);
    EXPECT_EQ(MUST(store->get_value(style.id, "usercss.variables"sv))->data, old_variables);
    EXPECT(MUST(store->pending_installation(style.id)).has_value());
    EXPECT(!MUST(store->compiled_style_css(style.id, active->installation_incarnation, candidate_revision, artifact.compiler_identity, artifact.source_digest, artifact.resolved_variables_digest)).has_value());

    MUST(database->execute_raw("DROP TRIGGER reject_compiled_style_artifact;"sv));
    MUST(store->promote_staged_with_compiled_style(style.id, candidate_revision, active->revision, active->installation_incarnation, active->mutation_generation, false, expected_variables, replacement_variables, artifact));
    EXPECT_EQ(MUST(store->active_installation(style.id))->source, style.source);
    EXPECT_EQ(MUST(store->get_value(style.id, "usercss.variables"sv))->data, replacement_variables);
    auto cached = MUST(store->compiled_style_css(style.id, active->installation_incarnation, candidate_revision, artifact.compiler_identity, artifact.source_digest, artifact.resolved_variables_digest));
    VERIFY(cached.has_value());
    EXPECT_EQ(*cached, artifact.css);
    EXPECT(!MUST(store->compiled_style_css(style.id, active->installation_incarnation, first_revision, artifact.compiler_identity, artifact.source_digest, artifact.resolved_variables_digest)).has_value());
    EXPECT(!MUST(store->compiled_style_css(style.id, active->installation_incarnation, candidate_revision, "wrong-compiler"sv, artifact.source_digest, artifact.resolved_variables_digest)).has_value());
    EXPECT(!MUST(store->compiled_style_css(style.id, active->installation_incarnation, candidate_revision, artifact.compiler_identity, "0000000000000000000000000000000000000000000000000000000000000000"sv, artifact.resolved_variables_digest)).has_value());
    EXPECT(!MUST(store->compiled_style_css(style.id, active->installation_incarnation, candidate_revision, artifact.compiler_identity, artifact.source_digest, "1111111111111111111111111111111111111111111111111111111111111111"sv)).has_value());
    EXPECT(store->compiled_style_css("invalid/id"sv, active->installation_incarnation, candidate_revision, artifact.compiler_identity, artifact.source_digest, artifact.resolved_variables_digest).is_error());
    EXPECT(store->compiled_style_css(style.id, active->installation_incarnation, candidate_revision, ""sv, artifact.source_digest, artifact.resolved_variables_digest).is_error());

    String next_variables = R"({"accent":"#333333"})"_string;
    CompiledStyleArtifact variable_artifact {
        .compiler_identity = artifact.compiler_identity,
        .source_digest = artifact.source_digest,
        .resolved_variables_digest = MUST(compiled_style_variables_digest(style.source, next_variables)),
        .css = "body { color: #333; }"_string,
    };
    auto promoted = MUST(store->active_revisioned_installation(style.id));
    VERIFY(promoted.has_value());
    MUST(store->set_active_style_variables_with_compiled_style(style.id, promoted->installation_incarnation, candidate_revision, promoted->mutation_generation, replacement_variables, next_variables, variable_artifact));
    EXPECT_EQ(MUST(store->get_value(style.id, "usercss.variables"sv))->data, next_variables);
    EXPECT(!MUST(store->compiled_style_css(style.id, active->installation_incarnation, candidate_revision, artifact.compiler_identity, artifact.source_digest, artifact.resolved_variables_digest)).has_value());

    auto current = MUST(store->active_revisioned_installation(style.id));
    VERIFY(current.has_value());
    CompiledStyleArtifact rollback_artifact {
        .compiler_identity = artifact.compiler_identity,
        .source_digest = "9b847910ff98254b15c666b2b9d24da74bf37b7b23780980bd6ecb3452ad6dda"_string,
        .resolved_variables_digest = MUST(compiled_style_variables_digest(old_source, next_variables)),
        .css = "body { color: #333; }"_string,
    };
    MUST(store->rollback_with_compiled_style(style.id, current->installation_incarnation, current->revision, current->mutation_generation, first_revision, next_variables, rollback_artifact));
    EXPECT_EQ(MUST(store->active_installation(style.id))->source, old_source);
    EXPECT(MUST(store->compiled_style_css(style.id, current->installation_incarnation, first_revision, rollback_artifact.compiler_identity, rollback_artifact.source_digest, rollback_artifact.resolved_variables_digest)).has_value());
}

TEST_CASE(stylus_artifacts_are_exactly_bound_to_the_source_preprocessor)
{
    auto database = create_database();
    auto store = create_store(*database);
    auto style = make_installation("1"sv, "style source one"sv);
    style.kind = Kind::Style;
    style.source = R"(/* ==UserStyle==
@name Stylus style
@namespace example.test
@version 1
@preprocessor stylus
@var color accent "Accent" #111111
==/UserStyle== */
body
  color: #111111
)"_string;
    auto first_revision = MUST(store->stage_install(style));
    auto pending = MUST(store->pending_installation(style.id));
    VERIFY(pending.has_value());
    auto source_digest = sha256_source_for_test(style.source);
    auto variables_digest = MUST(compiled_style_variables_digest(style.source, "{}"sv));
    CompiledStyleArtifact stylus_artifact {
        .compiler_identity = MUST(String::from_utf8(UserCSSCompiler::stylus_compiler_identity)),
        .source_digest = source_digest,
        .resolved_variables_digest = variables_digest,
        .css = "body { color: #111111; }"_string,
    };

    EXPECT(store->promote_staged(style.id, first_revision, {}, pending->installation_incarnation, pending->mutation_generation, false).is_error());
    auto pending_after_raw_promotion = MUST(store->pending_installation(style.id));
    VERIFY(pending_after_raw_promotion.has_value());
    EXPECT_EQ(pending_after_raw_promotion->revision, pending->revision);
    EXPECT_EQ(pending_after_raw_promotion->installation_incarnation, pending->installation_incarnation);
    EXPECT_EQ(pending_after_raw_promotion->mutation_generation, pending->mutation_generation);
    EXPECT_EQ(pending_after_raw_promotion->installation.source, style.source);
    auto wrong_kind_artifact = stylus_artifact;
    wrong_kind_artifact.compiler_identity = MUST(String::from_utf8(UserCSSCompiler::compiler_identity));
    EXPECT(store->promote_staged_with_compiled_style(style.id, first_revision, {}, pending->installation_incarnation, pending->mutation_generation, false, {}, {}, wrong_kind_artifact).is_error());
    EXPECT(!MUST(store->active_installation(style.id)).has_value());
    EXPECT(MUST(store->pending_installation(style.id)).has_value());

    MUST(store->promote_staged_with_compiled_style(style.id, first_revision, {}, pending->installation_incarnation, pending->mutation_generation, false, {}, {}, stylus_artifact));
    auto active = MUST(store->active_revisioned_installation(style.id));
    VERIFY(active.has_value());
    auto cached = MUST(store->compiled_style_css(style.id, active->installation_incarnation, first_revision, UserCSSCompiler::stylus_compiler_identity, source_digest, variables_digest));
    VERIFY(cached.has_value());
    EXPECT_EQ(*cached, stylus_artifact.css);
    EXPECT(!MUST(store->compiled_style_css(style.id, active->installation_incarnation, first_revision, UserCSSCompiler::compiler_identity, source_digest, variables_digest)).has_value());
    EXPECT(store->set_value_for_active_style(style.id, active->installation_incarnation, active->revision, active->mutation_generation, "usercss.variables"sv, R"({"accent":"#222222"})"sv).is_error());
}

TEST_CASE(default_style_backup_source_and_variables_promote_atomically)
{
    auto database = create_database();
    auto store = create_store(*database);
    auto style = make_installation("1"sv, ""sv);
    style.kind = Kind::Style;
    String old_source = R"(/* ==UserStyle==
@name Default style
@namespace example.test
@version 1
@var color accent "Accent" #111111
==/UserStyle== */
body { color: var(--accent); }
)"_string;
    style.source = old_source;
    auto first_revision = MUST(store->stage_install(style));
    MUST(promote_with_current_incarnation(*store, style.id, first_revision, {}));
    auto active = MUST(store->active_revisioned_installation(style.id));
    VERIFY(active.has_value());
    String old_variables = R"({"accent":"#111111"})"_string;
    MUST(store->set_value_for_active_style(style.id, active->installation_incarnation, active->revision, active->mutation_generation, "usercss.variables"sv, old_variables));
    MUST(store->set_value(style.id, "unrelated"sv, "preserved"sv));

    auto candidate = style;
    candidate.version = "2"_string;
    candidate.source = R"(/* ==UserStyle==
@name Default style
@namespace example.test
@version 2
@var color accent "Accent" #111111
==/UserStyle== */
body { color: var(--accent); }
)"_string;
    auto candidate_revision = MUST(store->stage_install(candidate));
    active = MUST(store->active_revisioned_installation(style.id));
    VERIFY(active.has_value());
    String replacement_variables = R"({"accent":"#222222"})"_string;

    MUST(database->execute_raw(R"SQL(
        CREATE TRIGGER reject_style_variable_update BEFORE UPDATE ON CustomizationValues
        WHEN OLD.key = 'usercss.variables'
        BEGIN SELECT RAISE(ABORT, 'blocked style variable update'); END;
    )SQL"sv));
    EXPECT(store->promote_staged_with_style_variables(style.id, candidate_revision, active->revision, active->installation_incarnation, active->mutation_generation, false, old_variables, replacement_variables).is_error());
    EXPECT_EQ(MUST(store->active_installation(style.id))->source, old_source);
    EXPECT_EQ(MUST(store->get_value(style.id, "usercss.variables"sv))->data, old_variables);
    EXPECT_EQ(MUST(store->get_value(style.id, "unrelated"sv))->data, "preserved"sv);
    EXPECT(MUST(store->pending_installation(style.id)).has_value());

    MUST(database->execute_raw("DROP TRIGGER reject_style_variable_update;"sv));
    MUST(store->promote_staged_with_style_variables(style.id, candidate_revision, active->revision, active->installation_incarnation, active->mutation_generation, false, old_variables, replacement_variables));
    EXPECT_EQ(MUST(store->active_installation(style.id))->source, candidate.source);
    EXPECT_EQ(MUST(store->get_value(style.id, "usercss.variables"sv))->data, replacement_variables);
    EXPECT_EQ(MUST(store->get_value(style.id, "unrelated"sv))->data, "preserved"sv);
    EXPECT(!MUST(store->pending_installation(style.id)).has_value());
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
        MUST(store->set_site_disabled(installation.id, "BÜCHER.example."sv, true));
    }

    {
        auto database = MUST(Database::Database::create(database_directory, "Customization"sv));
        auto store = create_store(*database);
        EXPECT_EQ(MUST(store->active_installation("demo-installation"sv))->source, "persistent source"_string);
        EXPECT_EQ(MUST(store->get_value("demo-installation"sv, "saved"sv))->data, "value"_string);
        EXPECT(MUST(store->is_site_disabled("demo-installation"sv, "xn--bcher-kva.example"sv)));
        auto disabled_sites = MUST(store->disabled_sites("demo-installation"sv));
        EXPECT_EQ(disabled_sites.size(), 1u);
        EXPECT_EQ(disabled_sites[0], "xn--bcher-kva.example"sv);

        auto candidate = MUST(store->stage_install(make_installation("2"sv, "updated source"sv)));
        MUST(promote_with_current_incarnation(*store, "demo-installation"sv, candidate, 1));
        EXPECT(MUST(store->is_site_disabled("demo-installation"sv, "xn--bcher-kva.example"sv)));
        MUST(rollback_current(*store, "demo-installation"sv));
        EXPECT(MUST(store->is_site_disabled("demo-installation"sv, "xn--bcher-kva.example"sv)));

        MUST(remove_current(*store, "demo-installation"sv));
        auto reinstall = MUST(store->stage_install(make_installation("1"sv, "reinstalled source"sv)));
        MUST(promote_with_current_incarnation(*store, "demo-installation"sv, reinstall, {}));
        EXPECT(!MUST(store->is_site_disabled("demo-installation"sv, "xn--bcher-kva.example"sv)));
        EXPECT(MUST(store->disabled_sites("demo-installation"sv)).is_empty());
    }
}

TEST_CASE(v5_customization_migration_creates_an_empty_site_override_store)
{
    auto database = create_database();
    MUST(database->execute_raw(R"#(
        CREATE TABLE SchemaVersions (store TEXT PRIMARY KEY, version INTEGER NOT NULL);
        INSERT INTO SchemaVersions (store, version) VALUES ('Customization', 5);
        CREATE TABLE CustomizationInstallations (
            id TEXT PRIMARY KEY,
            active_revision INTEGER NOT NULL DEFAULT 0,
            next_revision INTEGER NOT NULL DEFAULT 1
        );
        INSERT INTO CustomizationInstallations (id, active_revision, next_revision) VALUES ('demo-installation', 1, 2);
    )#"sv));

    MUST(Store::migrate_schema(*database));
    auto store = MUST(Store::create(database));
    EXPECT(MUST(store->disabled_sites("demo-installation"sv)).is_empty());
    auto migrated_incarnation = MUST(store->installation_incarnation("demo-installation"sv));
    VERIFY(migrated_incarnation.has_value());
    EXPECT_EQ(migrated_incarnation->bytes().size(), 32u);
    EXPECT_EQ(MUST(store->installation_incarnation("demo-installation"sv)), migrated_incarnation);
    MUST(store->set_site_disabled("demo-installation"sv, "example.test"sv, true));
    EXPECT(MUST(store->is_site_disabled("demo-installation"sv, "example.test"sv)));
}

TEST_CASE(v6_incarnation_migration_preserves_active_and_staged_rows_across_reopen_without_foreign_keys)
{
    auto database_directory = ByteString::formatted(
        "{}/ladybird-customization-v7-migration-{}",
        Core::StandardPaths::tempfile_directory(),
        generate_random_uuid());
    MUST(Core::Directory::create(database_directory, Core::Directory::CreateDirectories::Yes));
    auto cleanup = ScopeGuard([&] {
        MUST(FileSystem::remove(database_directory, FileSystem::RecursionMode::Allowed));
    });

    String incarnation_before_reopen;
    {
        auto database = MUST(Database::Database::create(database_directory, "Customization"sv, { .foreign_keys = Database::Database::ForeignKeys::No }));
        MUST(database->execute_raw(R"SQL(
            CREATE TABLE SchemaVersions (store TEXT PRIMARY KEY, version INTEGER NOT NULL);
            INSERT INTO SchemaVersions (store, version) VALUES ('Customization', 6);
            CREATE TABLE CustomizationInstallations (id TEXT PRIMARY KEY, active_revision INTEGER NOT NULL, next_revision INTEGER NOT NULL);
            CREATE TABLE CustomizationRevisions (
                id TEXT NOT NULL, revision INTEGER NOT NULL, kind INTEGER NOT NULL, name TEXT NOT NULL,
                version TEXT NOT NULL, source TEXT NOT NULL, grants_json TEXT NOT NULL, dependencies_json TEXT NOT NULL,
                item_order INTEGER NOT NULL, enabled INTEGER NOT NULL, local_edits INTEGER NOT NULL, staged INTEGER NOT NULL,
                provenance_json TEXT NOT NULL DEFAULT '{}', PRIMARY KEY (id, revision)
            );
            INSERT INTO CustomizationInstallations (id, active_revision, next_revision) VALUES ('demo-installation', 1, 3);
            INSERT INTO CustomizationRevisions VALUES ('demo-installation', 1, 0, 'Demo script', '1', 'active source', '[]', '[]', 5, 1, 0, 0, '{}');
            INSERT INTO CustomizationRevisions VALUES ('demo-installation', 2, 0, 'Demo script', '2', 'staged source', '[]', '[]', 5, 1, 0, 1, '{}');
        )SQL"sv));
        MUST(Store::migrate_schema(*database));
        auto store = MUST(Store::create(database));
        auto active = MUST(store->active_revisioned_installation("demo-installation"sv));
        auto pending = MUST(store->pending_installation("demo-installation"sv));
        VERIFY(active.has_value() && pending.has_value());
        EXPECT_EQ(active->revision, 1u);
        EXPECT_EQ(active->installation.source, "active source"sv);
        EXPECT_EQ(pending->revision, 2u);
        EXPECT_EQ(pending->installation.source, "staged source"sv);
        incarnation_before_reopen = active->installation_incarnation;
        EXPECT_EQ(pending->installation_incarnation, incarnation_before_reopen);
        EXPECT_EQ(database->options().foreign_keys, Database::Database::ForeignKeys::No);
    }

    {
        auto database = MUST(Database::Database::create(database_directory, "Customization"sv, { .foreign_keys = Database::Database::ForeignKeys::No }));
        auto store = create_store(*database);
        auto active = MUST(store->active_revisioned_installation("demo-installation"sv));
        auto pending = MUST(store->pending_installation("demo-installation"sv));
        VERIFY(active.has_value() && pending.has_value());
        EXPECT_EQ(active->installation_incarnation, incarnation_before_reopen);
        EXPECT_EQ(pending->installation_incarnation, incarnation_before_reopen);
        EXPECT_EQ(active->installation.source, "active source"sv);
        EXPECT_EQ(pending->installation.source, "staged source"sv);
    }
}

TEST_CASE(v7_mutation_generation_migration_preserves_active_and_staged_rows_across_reopen)
{
    auto database_directory = ByteString::formatted(
        "{}/ladybird-customization-v8-migration-{}",
        Core::StandardPaths::tempfile_directory(),
        generate_random_uuid());
    MUST(Core::Directory::create(database_directory, Core::Directory::CreateDirectories::Yes));
    auto cleanup = ScopeGuard([&] {
        MUST(FileSystem::remove(database_directory, FileSystem::RecursionMode::Allowed));
    });

    constexpr auto incarnation = "0123456789abcdef0123456789abcdef"sv;
    {
        auto database = MUST(Database::Database::create(database_directory, "Customization"sv, { .foreign_keys = Database::Database::ForeignKeys::No }));
        MUST(database->execute_raw(R"SQL(
            CREATE TABLE SchemaVersions (store TEXT PRIMARY KEY, version INTEGER NOT NULL);
            INSERT INTO SchemaVersions (store, version) VALUES ('Customization', 7);
            CREATE TABLE CustomizationInstallations (
                id TEXT PRIMARY KEY, active_revision INTEGER NOT NULL, next_revision INTEGER NOT NULL, incarnation TEXT NOT NULL
            );
            CREATE TABLE CustomizationRevisions (
                id TEXT NOT NULL, revision INTEGER NOT NULL, kind INTEGER NOT NULL, name TEXT NOT NULL,
                version TEXT NOT NULL, source TEXT NOT NULL, grants_json TEXT NOT NULL, dependencies_json TEXT NOT NULL,
                item_order INTEGER NOT NULL, enabled INTEGER NOT NULL, local_edits INTEGER NOT NULL, staged INTEGER NOT NULL,
                provenance_json TEXT NOT NULL DEFAULT '{}', PRIMARY KEY (id, revision)
            );
            CREATE TABLE CustomizationValues (id TEXT NOT NULL, key TEXT NOT NULL, data TEXT NOT NULL, revision INTEGER NOT NULL, PRIMARY KEY (id, key));
            CREATE TABLE CustomizationDependencyCache (url TEXT PRIMARY KEY, content_type TEXT NOT NULL, body_base64 TEXT NOT NULL, fetched_at INTEGER NOT NULL);
            CREATE TABLE CustomizationOrderGenerations (kind INTEGER PRIMARY KEY, generation INTEGER NOT NULL);
            CREATE TABLE CustomizationSiteOverrides (installation_id TEXT NOT NULL, canonical_host TEXT NOT NULL, PRIMARY KEY (installation_id, canonical_host));
            INSERT INTO CustomizationInstallations VALUES ('demo-installation', 1, 3, '0123456789abcdef0123456789abcdef');
            INSERT INTO CustomizationRevisions VALUES ('demo-installation', 1, 0, 'Demo script', '1', 'active source', '[]', '[]', 5, 1, 0, 0, '{}');
            INSERT INTO CustomizationRevisions VALUES ('demo-installation', 2, 0, 'Demo script', '2', 'staged source', '[]', '[]', 5, 1, 0, 1, '{}');
        )SQL"sv));
        MUST(Store::migrate_schema(*database));
        auto store = MUST(Store::create(database));
        auto active = MUST(store->active_revisioned_installation("demo-installation"sv));
        auto pending = MUST(store->pending_installation("demo-installation"sv));
        VERIFY(active.has_value() && pending.has_value());
        EXPECT_EQ(active->mutation_generation, 1);
        EXPECT_EQ(pending->mutation_generation, 1);
        EXPECT_EQ(active->installation_incarnation, incarnation);
        EXPECT_EQ(pending->installation.source, "staged source"sv);
        EXPECT_EQ(database->options().foreign_keys, Database::Database::ForeignKeys::No);
    }
    {
        auto database = MUST(Database::Database::create(database_directory, "Customization"sv, { .foreign_keys = Database::Database::ForeignKeys::No }));
        auto store = create_store(*database);
        auto active = MUST(store->active_revisioned_installation("demo-installation"sv));
        auto pending = MUST(store->pending_installation("demo-installation"sv));
        VERIFY(active.has_value() && pending.has_value());
        EXPECT_EQ(active->mutation_generation, 1);
        EXPECT_EQ(pending->mutation_generation, 1);
        EXPECT_EQ(active->installation.source, "active source"sv);
        EXPECT_EQ(pending->installation.source, "staged source"sv);
        EXPECT_EQ(active->installation_incarnation, incarnation);
        EXPECT_EQ(database->options().foreign_keys, Database::Database::ForeignKeys::No);
    }
}

TEST_CASE(persistent_installation_incarnation_rejects_same_revision_remove_reinstall_aba)
{
    auto database_directory = ByteString::formatted(
        "{}/ladybird-customization-incarnation-test-{}",
        Core::StandardPaths::tempfile_directory(),
        generate_random_uuid());
    MUST(Core::Directory::create(database_directory, Core::Directory::CreateDirectories::Yes));
    auto cleanup = ScopeGuard([&] {
        MUST(FileSystem::remove(database_directory, FileSystem::RecursionMode::Allowed));
    });

    auto first_database = MUST(Database::Database::create(database_directory, "Customization"sv));
    auto first_store = create_store(*first_database);
    auto original = make_installation("1"sv, "same source"sv);
    auto original_revision = MUST(first_store->stage_install(original));
    MUST(promote_with_current_incarnation(*first_store, original.id, original_revision, {}));
    auto original_active = MUST(first_store->active_revisioned_installation(original.id));
    VERIFY(original_active.has_value());
    auto old_incarnation = original_active->installation_incarnation;

    auto second_database = MUST(Database::Database::create(database_directory, "Customization"sv));
    auto second_store = create_store(*second_database);
    MUST(remove_current(*first_store, original.id));
    auto reinstalled_revision = MUST(second_store->stage_install(original));
    EXPECT_EQ(reinstalled_revision, original_revision);
    MUST(promote_with_current_incarnation(*second_store, original.id, reinstalled_revision, {}));
    auto reinstalled_active = MUST(second_store->active_revisioned_installation(original.id));
    VERIFY(reinstalled_active.has_value());
    auto new_incarnation = reinstalled_active->installation_incarnation;
    EXPECT(old_incarnation != new_incarnation);
    EXPECT_EQ(reinstalled_active->revision, original_active->revision);
    EXPECT_EQ(reinstalled_active->installation.source, original_active->installation.source);

    EXPECT(second_store->set_enabled(original.id, old_incarnation, original_active->revision, original_active->mutation_generation, false).is_error());
    EXPECT(second_store->rollback(original.id, old_incarnation, original_active->revision, original_active->mutation_generation).is_error());
    EXPECT(second_store->remove_installation(original.id, old_incarnation, original_active->revision, original_active->mutation_generation).is_error());
    EXPECT_EQ(MUST(second_store->active_installation(original.id))->enabled, original_active->installation.enabled);

    auto toggled_off_generation = MUST(second_store->set_enabled(original.id, new_incarnation, reinstalled_active->revision, reinstalled_active->mutation_generation, false));
    EXPECT_EQ(toggled_off_generation, reinstalled_active->mutation_generation + 1);
    auto toggled_off = MUST(second_store->active_revisioned_installation(original.id));
    VERIFY(toggled_off.has_value());
    auto toggled_on_generation = MUST(second_store->set_enabled(original.id, new_incarnation, toggled_off->revision, toggled_off->mutation_generation, true));
    EXPECT_EQ(toggled_on_generation, toggled_off_generation + 1);
    EXPECT(second_store->set_enabled(original.id, new_incarnation, reinstalled_active->revision, reinstalled_active->mutation_generation, false).is_error());
    reinstalled_active = MUST(second_store->active_revisioned_installation(original.id));
    VERIFY(reinstalled_active.has_value());

    auto stale_candidate = original;
    stale_candidate.version = "2"_string;
    EXPECT(second_store->stage_install_and_read_pending(stale_candidate, reinstalled_revision, {}, old_incarnation, original_active->mutation_generation).is_error());
    EXPECT(!MUST(second_store->pending_installation(original.id)).has_value());

    auto current_candidate = MUST(second_store->stage_install_and_read_pending(stale_candidate, reinstalled_revision, {}, new_incarnation, reinstalled_active->mutation_generation));
    EXPECT_EQ(current_candidate.installation_incarnation, new_incarnation);
    EXPECT(second_store->remove_installation(original.id, new_incarnation, reinstalled_revision, reinstalled_active->mutation_generation).is_error());
    EXPECT(second_store->promote_staged(original.id, current_candidate.revision, reinstalled_revision, old_incarnation, current_candidate.mutation_generation).is_error());
    EXPECT(!MUST(second_store->discard_staged_installation(original.id, current_candidate.revision, old_incarnation, current_candidate.mutation_generation)));
    EXPECT_EQ(MUST(second_store->pending_installation(original.id))->revision, current_candidate.revision);
    MUST(second_store->promote_staged(original.id, current_candidate.revision, reinstalled_revision, new_incarnation, current_candidate.mutation_generation));
    EXPECT(second_store->remove_installation(original.id, new_incarnation, reinstalled_revision, current_candidate.mutation_generation).is_error());
    MUST(remove_current(*second_store, original.id));
}

TEST_CASE(management_mutations_fail_atomically_when_generation_is_exhausted)
{
    auto database = create_database();
    auto store = create_store(*database);
    auto revision_one = MUST(store->stage_install(make_installation("1"sv, "one"sv)));
    promote_current_staged(*store, "demo-installation"sv);
    auto revision_two = MUST(store->stage_install(make_installation("2"sv, "two"sv)));
    promote_current_staged(*store, "demo-installation"sv);
    auto revision_three = MUST(store->stage_install(make_installation("3"sv, "three"sv)));
    auto active_before = MUST(store->active_revisioned_installation("demo-installation"sv));
    auto pending_before = MUST(store->pending_installation("demo-installation"sv));
    VERIFY(active_before.has_value() && pending_before.has_value());

    MUST(database->execute_raw("UPDATE CustomizationInstallations SET mutation_generation = 9223372036854775807 WHERE id = 'demo-installation';"sv));
    auto active_at_limit = MUST(store->active_revisioned_installation("demo-installation"sv));
    auto pending_at_limit = MUST(store->pending_installation("demo-installation"sv));
    VERIFY(active_at_limit.has_value() && pending_at_limit.has_value());
    EXPECT(store->set_enabled("demo-installation"sv, active_at_limit->installation_incarnation, active_at_limit->revision, active_at_limit->mutation_generation, false).is_error());
    EXPECT(store->rollback("demo-installation"sv, active_at_limit->installation_incarnation, active_at_limit->revision, active_at_limit->mutation_generation).is_error());
    EXPECT(store->remove_installation("demo-installation"sv, active_at_limit->installation_incarnation, active_at_limit->revision, active_at_limit->mutation_generation).is_error());
    EXPECT(store->promote_staged("demo-installation"sv, revision_three, revision_two, pending_at_limit->installation_incarnation, pending_at_limit->mutation_generation).is_error());
    EXPECT(store->discard_staged_installation("demo-installation"sv, revision_three, pending_at_limit->installation_incarnation, pending_at_limit->mutation_generation).is_error());
    EXPECT(store->stage_install(make_installation("4"sv, "four"sv)).is_error());

    auto active_after = MUST(store->active_revisioned_installation("demo-installation"sv));
    auto pending_after = MUST(store->pending_installation("demo-installation"sv));
    VERIFY(active_after.has_value() && pending_after.has_value());
    EXPECT_EQ(active_after->revision, revision_two);
    EXPECT(active_after->installation.enabled);
    EXPECT_EQ(pending_after->revision, revision_three);
    EXPECT_EQ(active_after->mutation_generation, NumericLimits<i64>::max());
    EXPECT_EQ(pending_after->mutation_generation, NumericLimits<i64>::max());
    EXPECT_EQ(revision_one, 1u);
}

TEST_CASE(site_override_store_canonicalizes_and_bounds_hosts)
{
    auto database = create_database();
    auto store = create_store(*database);
    auto installation = make_installation("1"sv, "site override source"sv);
    auto revision = MUST(store->stage_install(installation));
    MUST(promote_with_current_incarnation(*store, installation.id, revision, {}));

    MUST(store->set_site_disabled(installation.id, "EXAMPLE.test."sv, true));
    EXPECT(MUST(store->is_site_disabled(installation.id, "example.TEST"sv)));
    EXPECT_EQ(MUST(store->disabled_sites(installation.id))[0], "example.test"sv);
    EXPECT(store->set_site_disabled(installation.id, "example.test:443"sv, true).is_error());
    EXPECT(store->set_site_disabled(installation.id, "*.example.test"sv, true).is_error());

    // The canonicalization case above already occupies one slot. Fill exactly
    // the remaining 511 per-installation slots.
    for (size_t index = 0; index < 511; ++index)
        MUST(store->set_site_disabled(installation.id, ByteString::formatted("site-{}.example", index), true));
    EXPECT_EQ(MUST(store->disabled_sites(installation.id)).size(), 512u);
    EXPECT(store->set_site_disabled(installation.id, "site-over-limit.example"sv, true).is_error());
    EXPECT(!MUST(store->is_site_disabled(installation.id, "site-over-limit.example"sv)));
    EXPECT_EQ(MUST(store->disabled_sites(installation.id)).size(), 512u);
    MUST(store->set_site_disabled(installation.id, "site-0.example"sv, false));
    MUST(store->set_site_disabled(installation.id, "site-over-limit.example"sv, true));
    EXPECT_EQ(MUST(store->disabled_sites(installation.id)).size(), 512u);
}

TEST_CASE(site_override_existence_batch_is_bounded_and_does_not_return_hosts)
{
    auto database = create_database();
    auto store = create_store(*database);
    auto first = make_installation("1"sv, "first"sv);
    first.id = "site-batch-a"_string;
    auto second = make_installation("1"sv, "second"sv);
    second.id = "site-batch-b"_string;
    auto first_revision = MUST(store->stage_install(first));
    auto second_revision = MUST(store->stage_install(second));
    MUST(promote_with_current_incarnation(*store, first.id, first_revision, {}));
    MUST(promote_with_current_incarnation(*store, second.id, second_revision, {}));

    MUST(store->set_site_disabled(first.id, "one.example"sv, true));
    MUST(store->set_site_disabled(first.id, "two.example"sv, true));
    Vector<String> queried_ids { first.id, second.id, first.id };
    auto restricted = MUST(store->installations_with_site_overrides(queried_ids));
    EXPECT_EQ(restricted.size(), 1u);
    EXPECT_EQ(restricted[0], first.id);

    Vector<String> over_limit_ids;
    for (size_t index = 0; index < 101; ++index)
        over_limit_ids.append(MUST(String::formatted("batch-{}", index)));
    EXPECT(store->installations_with_site_overrides(over_limit_ids).is_error());

    Vector<String> invalid_ids { "not a valid installation id"_string };
    EXPECT(store->installations_with_site_overrides(invalid_ids).is_error());
}

TEST_CASE(cache_snapshot_is_consistent_against_a_second_sqlite_connection)
{
    auto database_directory = ByteString::formatted(
        "{}/ladybird-customization-cache-snapshot-test-{}",
        Core::StandardPaths::tempfile_directory(),
        generate_random_uuid());
    MUST(Core::Directory::create(database_directory, Core::Directory::CreateDirectories::Yes));
    auto cleanup = ScopeGuard([&] {
        MUST(FileSystem::remove(database_directory, FileSystem::RecursionMode::Allowed));
    });

    auto first_database = MUST(Database::Database::create(database_directory, "Customization"sv));
    auto first_store = create_store(*first_database);
    auto second_database = MUST(Database::Database::create(database_directory, "Customization"sv));
    auto second_store = create_store(*second_database);
    auto old_body = "old!"_string;
    auto new_body = "new!"_string;
    auto old_body_base64 = MUST(encode_base64(old_body.bytes()));
    auto new_body_base64 = MUST(encode_base64(new_body.bytes()));
    auto dependency_url = "https://example.test/dependency.js"_string;
    MUST(first_store->set_cached_dependency(dependency_url, "text/javascript"sv, old_body.bytes()));

    Vector<String> urls { dependency_url };
    bool second_connection_was_busy = false;
    auto snapshot = MUST(first_store->cached_dependencies_for_snapshot(urls, [&](ReadonlySpan<size_t> measured_sizes) -> ErrorOr<bool> {
        EXPECT_EQ(measured_sizes.size(), 1u);
        EXPECT_EQ(measured_sizes[0], old_body_base64.bytes().size());

        // The snapshot transaction is still open here. A second connection must not be
        // able to replace an equal-length body between the length preflight and body read.
        auto write = second_store->set_cached_dependency(dependency_url, "text/javascript"sv, new_body.bytes());
        second_connection_was_busy = write.is_error();
        return true;
    }));

    EXPECT(second_connection_was_busy);
    EXPECT_EQ(snapshot.status, CachedDependencySnapshotStatus::Ready);
    VERIFY(snapshot.dependencies.size() == 1u);
    EXPECT_EQ(snapshot.dependencies[0].body_base64, old_body_base64);

    // Once the read transaction ends, the independent writer can publish the new body.
    MUST(second_store->set_cached_dependency(dependency_url, "text/javascript"sv, new_body.bytes()));
    auto refreshed = MUST(first_store->cached_dependency(dependency_url));
    VERIFY(refreshed.has_value());
    EXPECT_EQ(refreshed->body_base64, new_body_base64);
}


TEST_CASE(summary_status_and_site_scope_filters_apply_before_pagination)
{
    auto database = create_database();
    auto store = create_store(*database);

    constexpr size_t installation_count = 105;
    for (size_t index = 0; index < installation_count; ++index) {
        auto installation = make_installation("1"sv, "source"sv);
        installation.id = MUST(String::formatted("bulk-{:03}", index));
        installation.name = MUST(String::formatted("Bulk item {:03}", installation_count - index));
        installation.order = 0;
        auto revision = MUST(store->stage_install(installation));
        MUST(promote_with_current_incarnation(*store, installation.id, revision, {}));
        if (index % 4 != 0)
            MUST(set_enabled_current(*store, installation.id, false));
        if (index % 2 == 0)
            MUST(store->set_site_disabled(installation.id, "scope.example"sv, true));
    }

    // The 27 rows matching both predicates are interleaved across the unfiltered
    // 105-row set. A filtered first page must start at bulk-000, not miss matches
    // hidden beyond the first 100 unfiltered rows.
    auto first = MUST(store->search_installations_page("Bulk"sv, {}, 0, 10, Optional<bool> { true }, Optional<bool> { true }, SummarySortOrder::ExecutionOrder));
    for (auto const& item : first.items)
        EXPECT(item.has_site_overrides);
    EXPECT_EQ(first.items.size(), 10u);
    EXPECT(first.has_more);
    for (size_t index = 0; index < first.items.size(); ++index)
        EXPECT_EQ(first.items[index].id, MUST(String::formatted("bulk-{:03}", index * 4)));

    auto second = MUST(store->search_installations_page("Bulk"sv, {}, 10, 10, Optional<bool> { true }, Optional<bool> { true }, SummarySortOrder::ExecutionOrder));
    EXPECT_EQ(second.items.size(), 10u);
    EXPECT(second.has_more);
    EXPECT_EQ(second.items.first().id, "bulk-040"sv);

    auto final = MUST(store->search_installations_page("Bulk"sv, {}, 20, 10, Optional<bool> { true }, Optional<bool> { true }, SummarySortOrder::ExecutionOrder));
    EXPECT_EQ(final.items.size(), 7u);
    EXPECT(!final.has_more);
    EXPECT_EQ(final.items.first().id, "bulk-080"sv);
    EXPECT_EQ(final.items.last().id, "bulk-104"sv);

    auto name_sorted = MUST(store->search_installations_page("Bulk"sv, {}, 0, 10, Optional<bool> { true }, Optional<bool> { true }, SummarySortOrder::Name));
    EXPECT_EQ(name_sorted.items.first().id, "bulk-104"sv);
    EXPECT_EQ(name_sorted.items.last().id, "bulk-068"sv);
    EXPECT(name_sorted.has_more);

    auto disabled_and_unrestricted = MUST(store->search_installations_page("Bulk"sv, {}, 0, 10, Optional<bool> { false }, Optional<bool> { false }, SummarySortOrder::ExecutionOrder));
    for (auto const& item : disabled_and_unrestricted.items)
        EXPECT(!item.has_site_overrides);
    EXPECT_EQ(disabled_and_unrestricted.items.size(), 10u);
    EXPECT(disabled_and_unrestricted.has_more);
    EXPECT_EQ(disabled_and_unrestricted.items.first().id, "bulk-001"sv);
}


TEST_CASE(site_favicon_refresh_requires_an_updated_source_and_is_limited_to_once_daily)
{
    auto database = create_database();
    auto store = create_store(*database);
    auto installation = make_installation("1"sv, "source"sv);
    auto revision = MUST(store->stage_install(installation));
    MUST(promote_with_current_incarnation(*store, installation.id, revision, {}));
    auto summary = MUST(store->search_installations_page({}, {}, 0, 1)).items.take_first();
    auto site = "example.com"_string;

    auto cached = MUST(store->site_favicon(summary, site));
    EXPECT(cached.may_refresh);
    EXPECT(cached.png_base64.is_empty());
    MUST(store->cache_site_favicon(site, "original"_string));

    MUST(database->execute_raw(R"#(
        UPDATE CustomizationSiteFavicons SET refreshed_on = date('now', 'localtime', '-1 day');
        UPDATE CustomizationInstallations SET active_revision_day = date('now', 'localtime', '-1 day');
    )#"sv));
    cached = MUST(store->site_favicon(summary, site));
    EXPECT(!cached.may_refresh);
    EXPECT_EQ(cached.png_base64, "original"sv);

    installation.version = "2"_string;
    auto new_revision = MUST(store->stage_install(installation));
    MUST(promote_with_current_incarnation(*store, installation.id, new_revision, revision));
    summary = MUST(store->search_installations_page({}, {}, 0, 1)).items.take_first();
    EXPECT(MUST(store->site_favicon(summary, site)).may_refresh);
    MUST(store->cache_site_favicon(site, "updated"_string));
    MUST(store->cache_site_favicon(site, "same day"_string));

    cached = MUST(store->site_favicon(summary, site));
    EXPECT(!cached.may_refresh);
    EXPECT_EQ(cached.png_base64, "updated"sv);
}

TEST_CASE(bundled_youtube_userscript_installs_once_and_receipt_survives_removal)
{
    auto database = create_database();
    auto store = create_store(*database);
    auto installation = make_bundled_youtube_installation();

    EXPECT_EQ(MUST(database->schema_version("Customization"sv)), Optional<u32> { 10 });
    EXPECT(!MUST(database->schema_version("GribbleBundledYouTubeWindowedFullscreen"sv)).has_value());
    EXPECT_EQ(MUST(store->install_bundled_youtube_windowed_userscript_once(installation)), Database::MigrationOutcome::Success);
    auto active = MUST(store->active_revisioned_installation(bundled_youtube_id));
    VERIFY(active.has_value());
    EXPECT_EQ(active->installation.source, installation.source);
    EXPECT(active->installation.enabled);
    EXPECT(active->installation.grants.is_empty());
    EXPECT(active->installation.dependencies.is_empty());
    EXPECT_EQ(active->revision, 1u);
    auto mutation_generation = active->mutation_generation;

    EXPECT_EQ(MUST(store->install_bundled_youtube_windowed_userscript_once(installation)), Database::MigrationOutcome::Success);
    active = MUST(store->active_revisioned_installation(bundled_youtube_id));
    VERIFY(active.has_value());
    EXPECT_EQ(active->revision, 1u);
    EXPECT_EQ(active->mutation_generation, mutation_generation);

    MUST(set_enabled_current(*store, bundled_youtube_id, false));
    auto disabled = MUST(store->active_revisioned_installation(bundled_youtube_id));
    VERIFY(disabled.has_value());
    EXPECT(!disabled->installation.enabled);
    auto local_edit = installation;
    local_edit.source = "locally edited bundled script"_string;
    local_edit.has_local_edits = true;
    local_edit.enabled = false;
    MUST(store->stage_install(local_edit));
    promote_current_staged(*store, bundled_youtube_id, true);
    EXPECT_EQ(MUST(store->active_installation(bundled_youtube_id))->source, local_edit.source);
    MUST(remove_current(*store, bundled_youtube_id));

    EXPECT(!MUST(store->active_installation(bundled_youtube_id)).has_value());
    EXPECT_EQ(MUST(store->install_bundled_youtube_windowed_userscript_once(installation)), Database::MigrationOutcome::Success);
    EXPECT(!MUST(store->active_installation(bundled_youtube_id)).has_value());
    EXPECT_EQ(MUST(database->schema_version("Customization"sv)), Optional<u32> { 10 });
    EXPECT_EQ(MUST(database->schema_version("GribbleBundledYouTubeWindowedFullscreen"sv)), Optional<u32> { 1 });
}

TEST_CASE(bundled_youtube_userscript_preserves_active_and_staged_id_collisions)
{
    {
        auto database = create_database();
        auto store = create_store(*database);
        auto user_installation = make_installation("7"sv, "user-owned active source"sv);
        user_installation.id = MUST(String::from_utf8(bundled_youtube_id));
        user_installation.enabled = false;
        MUST(store->stage_install(user_installation));
        promote_current_staged(*store, bundled_youtube_id);
        auto before = MUST(store->active_revisioned_installation(bundled_youtube_id));
        VERIFY(before.has_value());

        MUST(store->install_bundled_youtube_windowed_userscript_once(make_bundled_youtube_installation()));
        auto after = MUST(store->active_revisioned_installation(bundled_youtube_id));
        VERIFY(after.has_value());
        EXPECT_EQ(after->installation.source, "user-owned active source"sv);
        EXPECT(!after->installation.enabled);
        EXPECT_EQ(after->revision, before->revision);
        EXPECT_EQ(after->mutation_generation, before->mutation_generation);
    }
    {
        auto database = create_database();
        auto store = create_store(*database);
        auto staged_user_installation = make_installation("8"sv, "user-owned staged source"sv);
        staged_user_installation.id = MUST(String::from_utf8(bundled_youtube_id));
        auto staged_revision = MUST(store->stage_install(staged_user_installation));

        MUST(store->install_bundled_youtube_windowed_userscript_once(make_bundled_youtube_installation()));
        auto pending = MUST(store->pending_installation(bundled_youtube_id));
        VERIFY(pending.has_value());
        EXPECT_EQ(pending->revision, staged_revision);
        EXPECT_EQ(pending->installation.source, "user-owned staged source"sv);
        EXPECT(!MUST(store->active_installation(bundled_youtube_id)).has_value());
    }
}

TEST_CASE(bundled_youtube_userscript_upgrades_only_the_pristine_active_source)
{
    auto original = make_bundled_youtube_installation();
    auto digest = sha256_source_for_test(original.source);
    StringView prior_digests[] = { digest };
    auto updated = original;
    updated.version = "1.1.0"_string;
    updated.source = "updated bundled source"_string;

    auto updated_digest = sha256_source_for_test(updated.source);
    StringView second_upgrade_digests[] = { updated_digest };
    auto latest = updated;
    latest.version = "1.2.0"_string;
    latest.source = "latest bundled source"_string;
    auto third_digest = sha256_source_for_test(latest.source);
    StringView third_upgrade_digests[] = { third_digest };
    auto idle_fix = latest;
    idle_fix.version = "1.3.0"_string;
    idle_fix.source = "idle chrome fix"_string;

    for (auto profile : { "unmodified"sv, "disabled"sv, "edited"sv, "pending"sv, "removed"sv }) {
        auto database = create_database();
        auto store = create_store(*database);
        MUST(store->install_bundled_youtube_windowed_userscript_once(original));
        if (profile == "disabled"sv)
            MUST(set_enabled_current(*store, bundled_youtube_id, false));
        if (profile.is_one_of("edited"sv, "pending"sv)) {
            auto edit = original;
            edit.source = "user-owned source"_string;
            edit.has_local_edits = true;
            MUST(store->stage_install(edit));
            if (profile == "edited"sv)
                promote_current_staged(*store, bundled_youtube_id, true);
        }
        if (profile == "removed"sv)
            MUST(remove_current(*store, bundled_youtube_id));

        EXPECT_EQ(MUST(store->install_bundled_youtube_windowed_userscript_once(updated, prior_digests)), Database::MigrationOutcome::Success);
        EXPECT_EQ(MUST(store->install_bundled_youtube_windowed_userscript_once(latest, prior_digests, second_upgrade_digests)), Database::MigrationOutcome::Success);
        EXPECT_EQ(MUST(store->install_bundled_youtube_windowed_userscript_once(idle_fix, prior_digests, second_upgrade_digests, third_upgrade_digests)), Database::MigrationOutcome::Success);
        auto active = MUST(store->active_installation(bundled_youtube_id));
        if (profile == "removed"sv) {
            EXPECT(!active.has_value());
            continue;
        }
        VERIFY(active.has_value());
        if (profile == "edited"sv) {
            EXPECT_EQ(active->source, "user-owned source"sv);
        } else if (profile == "pending"sv) {
            EXPECT_EQ(active->source, original.source);
            EXPECT_EQ(MUST(store->pending_installation(bundled_youtube_id))->installation.source, "user-owned source"sv);
        } else {
            EXPECT_EQ(active->source, idle_fix.source);
            EXPECT_EQ(active->enabled, profile != "disabled"sv);
        }
    }
}

TEST_CASE(bundled_youtube_userscript_migration_rolls_back_and_retries_atomically)
{
    auto database = create_database();
    auto store = create_store(*database);
    MUST(database->execute_raw(R"SQL(
        CREATE TRIGGER reject_bundled_youtube_revision
        BEFORE INSERT ON CustomizationRevisions
        WHEN NEW.id = 'gribble-youtube-windowed-fullscreen'
        BEGIN SELECT RAISE(ABORT, 'intentional bundled userscript test failure'); END;
    )SQL"sv));

    EXPECT(store->install_bundled_youtube_windowed_userscript_once(make_bundled_youtube_installation()).is_error());
    EXPECT(!MUST(database->schema_version("GribbleBundledYouTubeWindowedFullscreen"sv)).has_value());
    EXPECT(!MUST(store->pending_installation(bundled_youtube_id)).has_value());
    EXPECT(!MUST(store->active_installation(bundled_youtube_id)).has_value());

    MUST(database->execute_raw("DROP TRIGGER reject_bundled_youtube_revision;"sv));
    MUST(store->install_bundled_youtube_windowed_userscript_once(make_bundled_youtube_installation()));
    EXPECT(MUST(store->active_installation(bundled_youtube_id)).has_value());
    EXPECT_EQ(MUST(database->schema_version("GribbleBundledYouTubeWindowedFullscreen"sv)), Optional<u32> { 1 });
}

TEST_CASE(bundled_youtube_userscript_file_and_memory_stores_are_isolated)
{
    auto database_directory = ByteString::formatted("{}/ladybird-bundled-youtube-test-{}", Core::StandardPaths::tempfile_directory(), generate_random_uuid());
    MUST(Core::Directory::create(database_directory, Core::Directory::CreateDirectories::Yes));
    auto cleanup = ScopeGuard([&] { MUST(FileSystem::remove(database_directory, FileSystem::RecursionMode::Allowed)); });

    {
        auto profile_database = MUST(Database::Database::create(database_directory, "Customization"sv, { .foreign_keys = Database::Database::ForeignKeys::Yes }));
        auto profile_store = create_store(*profile_database);
        MUST(profile_store->install_bundled_youtube_windowed_userscript_once(make_bundled_youtube_installation()));
        MUST(set_enabled_current(*profile_store, bundled_youtube_id, false));
    }
    {
        auto profile_database = MUST(Database::Database::create(database_directory, "Customization"sv, { .foreign_keys = Database::Database::ForeignKeys::Yes }));
        auto profile_store = create_store(*profile_database);
        auto disabled = MUST(profile_store->active_installation(bundled_youtube_id));
        VERIFY(disabled.has_value());
        EXPECT(!disabled->enabled);
        auto local_edit = make_bundled_youtube_installation();
        local_edit.source = "persisted local edit"_string;
        local_edit.has_local_edits = true;
        local_edit.enabled = false;
        MUST(profile_store->stage_install(local_edit));
        promote_current_staged(*profile_store, bundled_youtube_id, true);
    }
    {
        auto profile_database = MUST(Database::Database::create(database_directory, "Customization"sv, { .foreign_keys = Database::Database::ForeignKeys::Yes }));
        auto profile_store = create_store(*profile_database);
        auto edited = MUST(profile_store->active_installation(bundled_youtube_id));
        VERIFY(edited.has_value());
        EXPECT_EQ(edited->source, "persisted local edit"sv);
        EXPECT(!edited->enabled);
        MUST(remove_current(*profile_store, bundled_youtube_id));
    }
    {
        auto reopened_profile_database = MUST(Database::Database::create(database_directory, "Customization"sv, { .foreign_keys = Database::Database::ForeignKeys::Yes }));
        auto reopened_profile_store = create_store(*reopened_profile_database);
        MUST(reopened_profile_store->install_bundled_youtube_windowed_userscript_once(make_bundled_youtube_installation()));
        EXPECT(!MUST(reopened_profile_store->active_installation(bundled_youtube_id)).has_value());

        auto private_database = create_database();
        auto private_store = create_store(*private_database);
        MUST(private_store->install_bundled_youtube_windowed_userscript_once(make_bundled_youtube_installation()));
        EXPECT(MUST(private_store->active_installation(bundled_youtube_id)).has_value());
        EXPECT(!MUST(reopened_profile_store->active_installation(bundled_youtube_id)).has_value());
    }
}
