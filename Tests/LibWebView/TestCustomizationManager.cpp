/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/StringBuilder.h>
#include <LibDatabase/Database.h>
#include <LibTest/TestCase.h>
#include <LibWebView/Customization/Manager.h>

using namespace WebView::Customization;

static NonnullRefPtr<Database::Database> create_database()
{
    return MUST(Database::Database::create_memory_backed({ .foreign_keys = Database::Database::ForeignKeys::Yes }));
}

static NonnullOwnPtr<Manager> create_manager(Database::Database& database)
{
    return MUST(Manager::create(database));
}

static String script_source(StringView version, StringView grant = "none"sv, StringView suffix = ""sv)
{
    return MUST(String::formatted("// ==UserScript==\n// @name Test manager\n// @namespace test\n// @version {}\n// @grant {}\n// ==/UserScript==\n{}", version, grant, suffix));
}

static void promote_review(Manager& manager, StagedReview const& review, bool overwrite_local_edits = false)
{
    MUST(manager.promote(review.review_key, review.added_grants, overwrite_local_edits));
}

TEST_CASE(manager_derives_metadata_reviews_grants_and_never_executes_source)
{
    auto database = create_database();
    auto manager = create_manager(*database);
    auto source = script_source("1.0"sv, "GM.getValue"sv, "globalThis.customizationManagerTestRan = true;\n"sv);

    auto preview = MUST(manager->preview_source(Kind::Script, source));
    EXPECT(preview.valid);
    EXPECT_EQ(preview.name, "Test manager"sv);
    EXPECT(preview.requested_grants.contains_slow("GM.getValue"sv));

    auto staged = MUST(manager->stage_source({}, Kind::Script, source));
    EXPECT_EQ(staged.added_grants.size(), 1u);
    EXPECT_EQ(staged.added_grants[0], "GM.getValue"sv);
    EXPECT(!MUST(manager->active(staged.installation_id)).has_value());
    promote_review(*manager, staged);
    auto active = MUST(manager->active(staged.installation_id));
    VERIFY(active.has_value());
    EXPECT(active->installation.source.contains("customizationManagerTestRan"sv));
    EXPECT(MUST(manager->list(0, 10)).size() == 1u);
}

TEST_CASE(manager_rejects_malformed_metadata_and_uses_parsed_import_grants)
{
    auto database = create_database();
    auto manager = create_manager(*database);
    auto invalid = MUST(manager->preview_source(Kind::Script, "// ==UserScript==\n// @grant none\n// ==/UserScript==\n"sv));
    EXPECT(!invalid.valid);
    EXPECT(manager->stage_source({}, Kind::Script, "// ==UserScript==\n// @name [\n"_string).is_error());

    auto imported = Installation {
        .id = "imported-id"_string,
        .kind = Kind::Script,
        .name = "Untrusted supplied name"_string,
        .version = "999"_string,
        .source = script_source("2.0"sv, "GM.getValue"sv),
        .grants = { "GM.clipboard"_string },
        .dependencies = {},
        .order = 0,
        .enabled = true,
        .has_local_edits = false,
    };
    auto review = MUST(manager->stage_import(imported));
    EXPECT_EQ(review.preview.name, "Test manager"sv);
    EXPECT_EQ(review.added_grants.size(), 1u);
    EXPECT_EQ(review.added_grants[0], "GM.getValue"sv);
    EXPECT(!review.added_grants.contains_slow("GM.clipboard"sv));
}

TEST_CASE(manager_rejects_error_after_diagnostic_display_limit)
{
    auto database = create_database();
    auto manager = create_manager(*database);
    StringBuilder source;
    source.append("// ==UserScript==\n// @name Diagnostic cap\n// @namespace test\n// @version 1\n"sv);
    for (size_t i = 0; i < Manager::maximum_diagnostics; ++i)
        source.appendff("// @unknown-{} retained\n", i);
    source.append("// @run-at invalid\n// ==/UserScript==\n"sv);

    auto preview = MUST(manager->preview_source(Kind::Script, MUST(source.to_string())));
    EXPECT(!preview.valid);
    EXPECT(preview.has_errors);
    EXPECT_EQ(preview.diagnostics.size(), Manager::maximum_diagnostics);
    EXPECT(preview.diagnostics.contains([](auto const& diagnostic) { return diagnostic.is_error; }));
}

TEST_CASE(manager_previews_usercss_metadata_without_compiling_or_running_it)
{
    auto database = create_database();
    auto manager = create_manager(*database);
    auto source = "/* ==UserStyle==\n@name Example style\n@namespace test\n@version 1.0\n==/UserStyle== */\nbody { --saved-only: red; }\n"sv;
    auto preview = MUST(manager->preview_source(Kind::Style, source));
    EXPECT(preview.valid);
    EXPECT_EQ(preview.name, "Example style"sv);
    auto review = MUST(manager->stage_source({}, Kind::Style, MUST(String::from_utf8(source))));
    promote_review(*manager, review);
    auto active = MUST(manager->active(review.installation_id));
    VERIFY(active.has_value());
    EXPECT(active->installation.source.bytes_as_string_view().contains("--saved-only"sv));
}

TEST_CASE(manager_review_local_edit_protection_and_stale_staging)
{
    auto database = create_database();
    auto manager = create_manager(*database);
    auto initial = MUST(manager->stage_source({}, Kind::Script, script_source("1"sv), true));
    promote_review(*manager, initial);

    auto second = MUST(manager->stage_source(initial.installation_id, Kind::Script, script_source("2"sv)));
    auto superseded = second;
    auto third = MUST(manager->stage_source(initial.installation_id, Kind::Script, script_source("3"sv, "GM.getValue"sv)));
    EXPECT(manager->promote(superseded.review_key, superseded.added_grants, true).is_error());
    EXPECT(third.overwrites_local_edits);
    EXPECT_EQ(third.added_grants.size(), 1u);
    EXPECT_EQ(third.added_grants[0], "GM.getValue"sv);
    EXPECT(manager->promote(third.review_key, third.added_grants, false).is_error());
    EXPECT(manager->promote(third.review_key, {}, true).is_error());
    promote_review(*manager, third, true);
    auto active = MUST(manager->active(initial.installation_id));
    VERIFY(active.has_value());
    EXPECT_EQ(active->installation.version, "3"sv);
}

TEST_CASE(manager_enablement_rollback_and_removal_invalidate_reviews)
{
    auto database = create_database();
    auto manager = create_manager(*database);
    auto first = MUST(manager->stage_source({}, Kind::Script, script_source("1"sv)));
    promote_review(*manager, first);
    auto update = MUST(manager->stage_source(first.installation_id, Kind::Script, script_source("2"sv, "GM.getValue"sv)));
    EXPECT(manager->promote(update.review_key, {}, false).is_error());
    promote_review(*manager, update);

    auto pending = MUST(manager->stage_source(first.installation_id, Kind::Script, script_source("3"sv)));
    MUST(manager->set_enabled(first.installation_id, false));
    EXPECT(manager->promote(pending.review_key, pending.added_grants, false).is_error());
    MUST(manager->rollback(first.installation_id));
    auto rolled_back = MUST(manager->active(first.installation_id));
    VERIFY(rolled_back.has_value());
    EXPECT_EQ(rolled_back->installation.version, "1"sv);
    MUST(manager->remove(first.installation_id));
    EXPECT(!MUST(manager->active(first.installation_id)).has_value());
    EXPECT(MUST(manager->list(0, 10)).is_empty());
}

TEST_CASE(manager_cancelling_new_install_review_removes_its_inactive_candidate)
{
    auto database = create_database();
    auto manager = create_manager(*database);
    auto review = MUST(manager->stage_source({}, Kind::Script, script_source("1"sv)));
    MUST(manager->cancel_review(review.review_key));
    EXPECT(!MUST(manager->active(review.installation_id)).has_value());
    EXPECT(MUST(manager->list(0, 10)).is_empty());
    EXPECT(manager->promote(review.review_key, {}, false).is_error());
}

TEST_CASE(manager_profile_instances_are_isolated_and_paging_is_bounded)
{
    auto database_one = create_database();
    auto database_two = create_database();
    auto first = create_manager(*database_one);
    auto second = create_manager(*database_two);

    for (size_t i = 0; i < 3; ++i) {
        auto review = MUST(first->stage_source({}, Kind::Script, script_source(MUST(String::formatted("{}", i)))));
        promote_review(*first, review);
    }
    EXPECT_EQ(MUST(first->list(0, 2)).size(), 2u);
    EXPECT_EQ(MUST(first->list(2, 2)).size(), 1u);
    EXPECT(MUST(second->list(0, 10)).is_empty());
    EXPECT(first->list(0, 101).is_error());
}
