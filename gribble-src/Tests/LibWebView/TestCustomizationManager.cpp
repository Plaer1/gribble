/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/StringBuilder.h>
#include <LibDatabase/Database.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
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

static RevisionedInstallation current_installation(Manager& manager, StringView id)
{
    auto active = MUST(manager.active(id));
    VERIFY(active.has_value());
    return active.release_value();
}

static StagedReview stage_existing(Manager& manager, StringView id, Kind kind, String source, bool is_local_edit = false, i64 order = 0, bool enabled = true)
{
    auto incarnation = MUST(manager.store().installation_incarnation(id));
    auto generation = MUST(manager.store().mutation_generation(id));
    return MUST(manager.stage_source(id, kind, AK::move(source), is_local_edit, order, enabled, {},
        incarnation.has_value() ? Optional<StringView>(*incarnation) : Optional<StringView> {}, generation));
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

TEST_CASE(manager_metadata_match_preview_is_advisory_revision_bound_and_respects_frame_exclusions)
{
    auto database = create_database();
    auto manager = create_manager(*database);
    auto source = "// ==UserScript==\n// @name Match preview\n// @namespace test\n// @version 1\n// @match https://example.com/*\n// @exclude https://example.com/private/*\n// @noframes\n// @grant none\n// ==/UserScript==\n"_string;
    auto staged = MUST(manager->stage_source({}, Kind::Script, source));
    promote_review(*manager, staged);
    auto active = current_installation(*manager, staged.installation_id);
    auto matching_url = URL::Parser::basic_parse("https://example.com/page"sv).release_value();
    auto excluded_url = URL::Parser::basic_parse("https://example.com/private/page"sv).release_value();

    EXPECT(MUST(manager->preview_script_match(staged.installation_id, active.installation_incarnation, active.revision, matching_url, false)));
    EXPECT(!MUST(manager->preview_script_match(staged.installation_id, active.installation_incarnation, active.revision, excluded_url, false)));
    EXPECT(!MUST(manager->preview_script_match(staged.installation_id, active.installation_incarnation, active.revision, matching_url, true)));

    auto updated = stage_existing(*manager, staged.installation_id, Kind::Script,
        "// ==UserScript==\n// @name Match preview\n// @namespace test\n// @version 2\n// @match https://other.example/*\n// @grant none\n// ==/UserScript==\n"_string);
    promote_review(*manager, updated);
    EXPECT(manager->preview_script_match(staged.installation_id, active.installation_incarnation, active.revision, matching_url, false).is_error());
    auto new_active = current_installation(*manager, staged.installation_id);
    EXPECT(!MUST(manager->preview_script_match(staged.installation_id, new_active.installation_incarnation, new_active.revision, matching_url, false)));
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

TEST_CASE(manager_import_existing_id_uses_current_store_token_and_stale_review_cannot_promote)
{
    auto database = create_database();
    auto manager = create_manager(*database);
    auto original = MUST(manager->stage_source({}, Kind::Script, script_source("1.0"sv)));
    promote_review(*manager, original);
    auto active = current_installation(*manager, original.installation_id);

    auto imported = Installation {
        .id = active.installation.id,
        .kind = Kind::Script,
        .name = "untrusted backup name"_string,
        .version = "untrusted backup version"_string,
        .source = script_source("2.0"sv),
        .grants = {},
        .dependencies = {},
        .order = 0,
        .enabled = true,
        .has_local_edits = false,
    };
    auto imported_review = MUST(manager->stage_import(imported));
    EXPECT_EQ(imported_review.installation_id, active.installation.id);
    auto pending = MUST(manager->store().pending_installation(active.installation.id));
    VERIFY(pending.has_value());
    EXPECT_EQ(pending->mutation_generation, active.mutation_generation + 1);

    auto active_after_import_stage = current_installation(*manager, active.installation.id);
    MUST(manager->set_enabled(active.installation.id, active.installation_incarnation, active.revision, active_after_import_stage.mutation_generation, false));
    EXPECT(manager->promote(imported_review.review_key, imported_review.added_grants, false).is_error());
    auto still_active = current_installation(*manager, active.installation.id);
    EXPECT_EQ(still_active.revision, active.revision);
    EXPECT_EQ(still_active.installation.source, active.installation.source);
}

TEST_CASE(manager_import_existing_id_can_promote_when_store_token_is_unchanged)
{
    auto database = create_database();
    auto manager = create_manager(*database);
    auto original = MUST(manager->stage_source({}, Kind::Script, script_source("1.0"sv)));
    promote_review(*manager, original);
    auto active_before = current_installation(*manager, original.installation_id);

    auto imported = Installation {
        .id = active_before.installation.id,
        .kind = Kind::Script,
        .name = "backup name is not authority"_string,
        .version = "backup version is not authority"_string,
        .source = script_source("2.0"sv, "GM.getValue"sv),
        .grants = {},
        .dependencies = {},
        .order = active_before.installation.order,
        .enabled = active_before.installation.enabled,
        .has_local_edits = false,
    };
    auto review = MUST(manager->stage_import(imported));
    promote_review(*manager, review);

    auto active_after = current_installation(*manager, active_before.installation.id);
    EXPECT_EQ(active_after.revision, review.candidate_revision);
    EXPECT_EQ(active_after.installation.source, imported.source);
    EXPECT_EQ(active_after.installation.name, "Test manager"sv);
    EXPECT_EQ(active_after.installation_incarnation, active_before.installation_incarnation);
    EXPECT(active_after.mutation_generation > active_before.mutation_generation);
}

TEST_CASE(manager_backup_restore_promotes_review_and_replaces_values)
{
    auto database = create_database();
    auto manager = create_manager(*database);
    auto first = MUST(manager->stage_source({}, Kind::Script, script_source("1"sv, "GM.getValue"sv)));
    promote_review(*manager, first);
    MUST(manager->store().set_value(first.installation_id, "old"sv, "\"old value\""sv));

    auto review = stage_existing(*manager, first.installation_id, Kind::Script, script_source("2"sv, "GM.getValue"sv));
    Vector<Value> restored_values {
        { .key = "new"_string, .data = "\"restored\""_string },
    };
    MUST(manager->promote_and_restore_values(review.review_key, review.added_grants, false, restored_values));

    auto active = current_installation(*manager, first.installation_id);
    EXPECT_EQ(active.installation.version, "2"_string);
    EXPECT(!MUST(manager->store().get_value(first.installation_id, "old"sv)).has_value());
    EXPECT_EQ(MUST(manager->store().get_value(first.installation_id, "new"sv))->data, "\"restored\""_string);
    EXPECT(manager->promote_and_restore_values(review.review_key, review.added_grants, false, restored_values).is_error());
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

TEST_CASE(manager_source_review_discloses_bounded_resource_names_without_url_credentials)
{
    auto database = create_database();
    auto manager = create_manager(*database);
    StringBuilder source;
    source.append("// ==UserScript==\n// @name Resource review\n// @namespace test\n// @version 1.0\n"sv);
    for (size_t index = 0; index < 101; ++index)
        source.appendff("// @resource icon{} https://review-user:review-pass@example.test/resources/{}.svg\n", index, index);
    source.append("// ==/UserScript==\n"sv);

    auto preview = MUST(manager->preview_source(Kind::Script, MUST(source.to_string())));
    VERIFY(preview.valid);
    EXPECT_EQ(preview.total_resources, 101u);
    EXPECT_EQ(preview.resources.size(), 100u);
    EXPECT_EQ(preview.resources[0].name, "icon0"sv);
    EXPECT(preview.resources[0].line > 1);
    EXPECT_EQ(preview.resources[0].url, "https://example.test/resources/0.svg"sv);
    EXPECT(!preview.resources[0].url.bytes_as_string_view().contains("review-user"sv));
    EXPECT(!preview.resources[0].url.bytes_as_string_view().contains("review-pass"sv));
}

TEST_CASE(manager_previews_saved_usercss_section_ranges_with_revision_binding)
{
    auto database = create_database();
    auto manager = create_manager(*database);
    auto source = "/* ==UserStyle==\n@name Section preview\n@namespace test\n@version 1.0\n==/UserStyle== */\n"
                  "body { --global-range: yes; }\n"
                  "@-moz-document domain(example.com) { .domain { color: red; } }\n"
                  "@-moz-document url-prefix(https://sub.example.com/docs/) { .docs { color: green; } }\n"
                  "@-moz-document regexp(\"https://example.com/private/page\") { .private { color: blue; } }\n"_string;
    auto staged = MUST(manager->stage_source({}, Kind::Style, source));
    promote_review(*manager, staged);
    auto active = current_installation(*manager, staged.installation_id);

    auto docs_url = URL::Parser::basic_parse("https://sub.example.com/docs/page"sv).release_value();
    auto private_url = URL::Parser::basic_parse("https://example.com/private/page"sv).release_value();
    auto unrelated_url = URL::Parser::basic_parse("https://other.test/docs/page"sv).release_value();
    auto docs_preview = MUST(manager->preview_user_style_sections(staged.installation_id, active.installation_incarnation, active.revision, docs_url));
    EXPECT_EQ(docs_preview.total_ranges, 4u);
    EXPECT_EQ(docs_preview.matching_ranges, 3u);
    EXPECT_EQ(docs_preview.sections.size(), 4u);
    EXPECT_EQ(docs_preview.sections[0].scope, "global"sv);
    EXPECT(docs_preview.sections[0].matches);
    EXPECT_EQ(docs_preview.sections[1].scope, "domain"sv);
    EXPECT(docs_preview.sections[1].matches);
    EXPECT_EQ(docs_preview.sections[2].scope, "url-prefix"sv);
    EXPECT(docs_preview.sections[2].matches);
    EXPECT_EQ(docs_preview.sections[3].scope, "regexp"sv);
    EXPECT(!docs_preview.sections[3].matches);
    EXPECT(docs_preview.sections[0].start_line >= 1);
    EXPECT(docs_preview.sections[0].end_line >= docs_preview.sections[0].start_line);
    auto last_page = MUST(manager->preview_user_style_sections(staged.installation_id, active.installation_incarnation, active.revision, docs_url, 2));
    EXPECT_EQ(last_page.offset, 2u);
    EXPECT_EQ(last_page.sections.size(), 2u);
    EXPECT(!last_page.has_more);
    EXPECT_EQ(last_page.sections[0].index, 3u);
    EXPECT(manager->preview_user_style_sections(staged.installation_id, active.installation_incarnation, active.revision, docs_url, 5).is_error());
    auto private_preview = MUST(manager->preview_user_style_sections(staged.installation_id, active.installation_incarnation, active.revision, private_url));
    EXPECT_EQ(private_preview.total_ranges, 4u);
    EXPECT_EQ(private_preview.matching_ranges, 3u);
    EXPECT(private_preview.sections[0].matches);
    EXPECT(private_preview.sections[1].matches);
    EXPECT(!private_preview.sections[2].matches);
    EXPECT(private_preview.sections[3].matches);
    auto unrelated_preview = MUST(manager->preview_user_style_sections(staged.installation_id, active.installation_incarnation, active.revision, unrelated_url));
    EXPECT_EQ(unrelated_preview.total_ranges, 4u);
    EXPECT_EQ(unrelated_preview.matching_ranges, 1u);
    EXPECT(unrelated_preview.sections[0].matches);
    EXPECT(!unrelated_preview.sections[1].matches);
    EXPECT(!unrelated_preview.sections[2].matches);
    EXPECT(!unrelated_preview.sections[3].matches);

    auto updated = stage_existing(*manager, staged.installation_id, Kind::Style,
        "/* ==UserStyle==\n@name Section preview\n@namespace test\n@version 2.0\n==/UserStyle== */\n@-moz-document domain(other.test) { .other {} }\n"_string);
    promote_review(*manager, updated);
    EXPECT(manager->preview_user_style_sections(staged.installation_id, active.installation_incarnation, active.revision, docs_url).is_error());
    auto current = current_installation(*manager, staged.installation_id);
    EXPECT_EQ(MUST(manager->preview_user_style_sections(staged.installation_id, current.installation_incarnation, current.revision, docs_url)).matching_ranges, 1u);
}

TEST_CASE(manager_usercss_section_explanations_are_paged_and_bounded)
{
    auto database = create_database();
    auto manager = create_manager(*database);
    StringBuilder source;
    source.append("/* ==UserStyle==\n@name Paged sections\n@namespace test\n@version 1.0\n==/UserStyle== */\n"sv);
    source.append("body { color: black; }\n"sv);
    for (size_t i = 0; i < 55; ++i)
        source.append("@-moz-document domain(example.com), url(https://example.com/) { .section {} }\n"sv);
    auto staged = MUST(manager->stage_source({}, Kind::Style, MUST(source.to_string())));
    promote_review(*manager, staged);
    auto active = current_installation(*manager, staged.installation_id);
    auto url = URL::Parser::basic_parse("https://example.com/page"sv).release_value();

    auto first = MUST(manager->preview_user_style_sections(staged.installation_id, active.installation_incarnation, active.revision, url));
    EXPECT_EQ(first.total_ranges, 56u);
    EXPECT_EQ(first.sections.size(), UserStyleSectionPreview::maximum_page_size);
    EXPECT(first.has_more);
    EXPECT_EQ(first.sections[0].index, 1u);
    EXPECT_EQ(first.sections[0].scope, "global"sv);
    EXPECT(first.sections[0].matches);
    EXPECT_EQ(first.sections[1].index, 2u);
    EXPECT_EQ(first.sections[1].scope, "domain, url"sv);
    EXPECT(first.sections[1].matches);

    auto last = MUST(manager->preview_user_style_sections(staged.installation_id, active.installation_incarnation, active.revision, url, UserStyleSectionPreview::maximum_page_size));
    EXPECT_EQ(last.sections.size(), 6u);
    EXPECT(!last.has_more);
    EXPECT_EQ(last.sections[0].index, 51u);
}

TEST_CASE(manager_review_local_edit_protection_and_stale_staging)
{
    auto database = create_database();
    auto manager = create_manager(*database);
    auto initial = MUST(manager->stage_source({}, Kind::Script, script_source("1"sv), true));
    promote_review(*manager, initial);

    auto second = stage_existing(*manager, initial.installation_id, Kind::Script, script_source("2"sv));
    auto superseded = second;
    auto third = stage_existing(*manager, initial.installation_id, Kind::Script, script_source("3"sv, "GM.getValue"sv));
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
    auto update = stage_existing(*manager, first.installation_id, Kind::Script, script_source("2"sv, "GM.getValue"sv));
    EXPECT(manager->promote(update.review_key, {}, false).is_error());
    promote_review(*manager, update);

    auto pending = stage_existing(*manager, first.installation_id, Kind::Script, script_source("3"sv));
    auto current = current_installation(*manager, first.installation_id);
    MUST(manager->set_enabled(first.installation_id, current.installation_incarnation, current.revision, current.mutation_generation, false));
    EXPECT(manager->promote(pending.review_key, pending.added_grants, false).is_error());
    current = current_installation(*manager, first.installation_id);
    MUST(manager->rollback(first.installation_id, current.installation_incarnation, current.revision, current.mutation_generation));
    auto rolled_back = MUST(manager->active(first.installation_id));
    VERIFY(rolled_back.has_value());
    EXPECT_EQ(rolled_back->installation.version, "1"sv);
    current = current_installation(*manager, first.installation_id);
    MUST(manager->remove(first.installation_id, current.installation_incarnation, current.revision, current.mutation_generation));
    EXPECT(!MUST(manager->active(first.installation_id)).has_value());
    EXPECT(MUST(manager->list(0, 10)).is_empty());
}

TEST_CASE(manager_order_move_invalidates_staged_reviews_without_changing_installation)
{
    auto database = create_database();
    auto manager = create_manager(*database);
    auto first = MUST(manager->stage_source({}, Kind::Script, script_source("1"sv), false, 0));
    promote_review(*manager, first);
    auto second = MUST(manager->stage_source({}, Kind::Script, script_source("2"sv), false, 1));
    promote_review(*manager, second);
    auto third = MUST(manager->stage_source({}, Kind::Script, script_source("3"sv), false, 2));
    promote_review(*manager, third);

    auto pending = stage_existing(*manager, second.installation_id, Kind::Script, script_source("4"sv), false, 1);
    auto unrelated_review = MUST(manager->stage_source({}, Kind::Script, script_source("4"sv), false, 100));
    auto second_active = MUST(manager->active(second.installation_id));
    VERIFY(second_active.has_value());
    auto summaries = MUST(manager->list(0, 10));
    auto second_summary = summaries[1];
    auto moved = MUST(manager->move(second.installation_id, second_active->revision, second_summary.order, second_summary.order_generation, true));
    VERIFY(moved.order.has_value());
    EXPECT_EQ(*moved.order, 0);
    auto third_active = MUST(manager->active(third.installation_id));
    VERIFY(third_active.has_value());
    // The third item's numeric order remains 2 after its predecessor changes, but the
    // generation invalidates an old listing because its adjacency changed.
    EXPECT(manager->move(third.installation_id, third_active->revision, summaries[2].order, second_summary.order_generation, false).is_error());
    EXPECT(manager->promote(pending.review_key, pending.added_grants, false).is_error());
    promote_review(*manager, unrelated_review);

    auto active_after = MUST(manager->active(second.installation_id));
    VERIFY(active_after.has_value());
    EXPECT_EQ(active_after->revision, second_active->revision);
    EXPECT_EQ(active_after->installation.source, second_active->installation.source);
    auto ordered = MUST(manager->list(0, 10));
    EXPECT_EQ(ordered[0].id, second.installation_id);
    EXPECT_EQ(ordered[1].id, first.installation_id);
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

TEST_CASE(manager_cancel_review_discards_only_its_exact_candidate)
{
    auto database = create_database();
    auto manager = create_manager(*database);

    auto initial = MUST(manager->stage_source({}, Kind::Script, script_source("1"sv)));
    promote_review(*manager, initial);
    auto active_before = MUST(manager->active(initial.installation_id));
    VERIFY(active_before.has_value());

    auto failed_candidate = stage_existing(*manager, initial.installation_id, Kind::Script, script_source("2"sv));
    auto replacement_candidate = stage_existing(*manager, initial.installation_id, Kind::Script, script_source("3"sv));

    // A late cancellation from the superseded review cannot delete the replacement candidate.
    MUST(manager->cancel_review(failed_candidate.review_key));
    auto pending = MUST(manager->store().pending_installation(initial.installation_id));
    VERIFY(pending.has_value());
    EXPECT_EQ(pending->revision, replacement_candidate.candidate_revision);
    EXPECT_EQ(pending->installation.version, "3"sv);

    // Canceling the current review removes only its staged row; the active source is retained
    // and the revoked key cannot promote the failed candidate through the manager API.
    MUST(manager->cancel_review(replacement_candidate.review_key));
    EXPECT(!MUST(manager->store().pending_installation(initial.installation_id)).has_value());
    auto active_after = MUST(manager->active(initial.installation_id));
    VERIFY(active_after.has_value());
    EXPECT_EQ(active_after->revision, active_before->revision);
    EXPECT_EQ(active_after->installation.source, active_before->installation.source);
    EXPECT(manager->promote(replacement_candidate.review_key, {}, false).is_error());

    auto stale_review = stage_existing(*manager, initial.installation_id, Kind::Script, script_source("4"sv));
    auto external_candidate = active_before->installation;
    external_candidate.source = script_source("5"sv);
    external_candidate.version = "5"_string;
    auto external_revision = MUST(manager->store().stage_install(external_candidate));
    MUST(manager->cancel_review(stale_review.review_key));
    auto externally_staged = MUST(manager->store().pending_installation(initial.installation_id));
    VERIFY(externally_staged.has_value());
    EXPECT_EQ(externally_staged->revision, external_revision);
    EXPECT_EQ(externally_staged->installation.version, "5"sv);
}

TEST_CASE(manager_cancel_review_keeps_revocation_retryable_after_store_failure)
{
    auto database = create_database();
    auto manager = create_manager(*database);
    auto review = MUST(manager->stage_source({}, Kind::Script, script_source("1"sv)));

    MUST(database->execute_raw("CREATE TRIGGER BlockCustomizationCandidateDelete BEFORE DELETE ON CustomizationRevisions WHEN OLD.staged = 1 BEGIN SELECT RAISE(ABORT, 'injected candidate cleanup failure'); END;"sv));
    EXPECT(manager->cancel_review(review.review_key).is_error());
    auto pending_after_failure = MUST(manager->store().pending_installation(review.installation_id));
    VERIFY(pending_after_failure.has_value());
    EXPECT_EQ(pending_after_failure->revision, review.candidate_revision);
    EXPECT(manager->promote(review.review_key, review.added_grants, false).is_error());

    MUST(database->execute_raw("DROP TRIGGER BlockCustomizationCandidateDelete;"sv));
    MUST(manager->cancel_review(review.review_key));
    EXPECT(!MUST(manager->store().pending_installation(review.installation_id)).has_value());
    EXPECT(!MUST(manager->active(review.installation_id)).has_value());
    EXPECT(manager->promote(review.review_key, review.added_grants, false).is_error());
}

TEST_CASE(manager_cancel_review_retries_empty_installation_cleanup)
{
    auto database = create_database();
    auto manager = create_manager(*database);
    auto review = MUST(manager->stage_source({}, Kind::Script, script_source("1"sv)));

    MUST(database->execute_raw("CREATE TRIGGER BlockEmptyCustomizationDelete BEFORE DELETE ON CustomizationInstallations BEGIN SELECT RAISE(ABORT, 'injected empty installation cleanup failure'); END;"sv));
    EXPECT(manager->cancel_review(review.review_key).is_error());
    auto pending_after_failure = MUST(manager->store().pending_installation(review.installation_id));
    VERIFY(pending_after_failure.has_value());
    EXPECT_EQ(pending_after_failure->revision, review.candidate_revision);
    EXPECT(manager->promote(review.review_key, review.added_grants, false).is_error());

    MUST(database->execute_raw("DROP TRIGGER BlockEmptyCustomizationDelete;"sv));
    MUST(manager->cancel_review(review.review_key));
    EXPECT(!MUST(manager->active(review.installation_id)).has_value());
    EXPECT(MUST(manager->list(0, 10)).is_empty());
}

TEST_CASE(manager_staging_transaction_rolls_back_candidate_on_insert_failure)
{
    auto database = create_database();
    auto manager = create_manager(*database);
    MUST(database->execute_raw("CREATE TRIGGER BlockCustomizationRevisionInsert BEFORE INSERT ON CustomizationRevisions WHEN NEW.staged = 1 BEGIN SELECT RAISE(ABORT, 'injected staging failure'); END;"sv));

    EXPECT(manager->stage_source({}, Kind::Script, script_source("1"sv)).is_error());
    EXPECT(MUST(manager->list(0, 10)).is_empty());

    MUST(database->execute_raw("DROP TRIGGER BlockCustomizationRevisionInsert;"sv));
    auto successful = MUST(manager->stage_source({}, Kind::Script, script_source("1"sv)));
    EXPECT_EQ(successful.candidate_revision, 1u);
    EXPECT_EQ(MUST(manager->store().pending_installation(successful.installation_id))->revision, successful.candidate_revision);
}

TEST_CASE(manager_cancel_cleanup_preserves_candidate_replaced_during_delete)
{
    auto database = create_database();
    auto manager = create_manager(*database);
    auto review = MUST(manager->stage_source({}, Kind::Script, script_source("1"sv)));

    // Model a second writer installing a replacement at the delete boundary. The trigger runs
    // inside the same transaction and makes sure empty-placeholder cleanup observes it.
    MUST(database->execute_raw(R"SQL(
        CREATE TRIGGER ReplaceCandidateAfterDelete AFTER DELETE ON CustomizationRevisions
        WHEN OLD.staged = 1
        BEGIN
            INSERT INTO CustomizationRevisions (id, revision, kind, name, version, source, grants_json, dependencies_json, item_order, enabled, local_edits, staged, provenance_json)
            VALUES (OLD.id, OLD.revision + 1, OLD.kind, OLD.name, 'replacement', OLD.source, OLD.grants_json, OLD.dependencies_json, OLD.item_order, OLD.enabled, OLD.local_edits, 1, OLD.provenance_json);
            UPDATE CustomizationInstallations SET next_revision = OLD.revision + 2 WHERE id = OLD.id;
        END;
    )SQL"sv));
    MUST(manager->cancel_review(review.review_key));
    MUST(database->execute_raw("DROP TRIGGER ReplaceCandidateAfterDelete;"sv));

    auto replacement = MUST(manager->store().pending_installation(review.installation_id));
    VERIFY(replacement.has_value());
    EXPECT_EQ(replacement->revision, review.candidate_revision + 1);
    EXPECT_EQ(replacement->installation.version, "replacement"sv);
    MUST(manager->store().discard_staged_installation(review.installation_id, replacement->revision, replacement->installation_incarnation, replacement->mutation_generation));
    EXPECT(!MUST(manager->store().pending_installation(review.installation_id)).has_value());
    EXPECT(MUST(manager->list(0, 10)).is_empty());
}

TEST_CASE(manager_rejects_kind_switch_while_only_a_candidate_is_staged)
{
    auto database = create_database();
    auto manager = create_manager(*database);
    auto script = MUST(manager->stage_source({}, Kind::Script, script_source("1"sv)));
    auto style_source = "/* ==UserStyle==\n@name Test style\n@namespace test\n@version 1\n==/UserStyle== */\nbody { color: red; }"_string;

    auto incarnation = MUST(manager->store().installation_incarnation(script.installation_id));
    auto generation = MUST(manager->store().mutation_generation(script.installation_id));
    EXPECT(manager->stage_source(script.installation_id, Kind::Style, style_source, false, 0, true, {},
        incarnation.has_value() ? Optional<StringView>(*incarnation) : Optional<StringView> {}, generation).is_error());
    auto pending = MUST(manager->store().pending_installation(script.installation_id));
    VERIFY(pending.has_value());
    EXPECT_EQ(pending->installation.kind, Kind::Script);
    EXPECT_EQ(pending->revision, script.candidate_revision);
    promote_review(*manager, script);
}

TEST_CASE(manager_reviews_cannot_promote_or_cancel_a_reinstalled_incarnation)
{
    auto database = create_database();
    auto original_manager = create_manager(*database);
    auto replacement_manager = create_manager(*database);
    auto initial = MUST(original_manager->stage_source({}, Kind::Script, script_source("1"sv)));
    promote_review(*original_manager, initial);
    auto stale_review = stage_existing(*original_manager, initial.installation_id, Kind::Script, script_source("2"sv));

    auto old_active = current_installation(*replacement_manager, initial.installation_id);
    MUST(replacement_manager->store().remove_installation(initial.installation_id, old_active.installation_incarnation, old_active.revision, old_active.mutation_generation));
    auto reinstalled = stage_existing(*replacement_manager, initial.installation_id, Kind::Script, script_source("1"sv));
    promote_review(*replacement_manager, reinstalled);
    auto replacement_candidate = stage_existing(*replacement_manager, initial.installation_id, Kind::Script, script_source("2"sv));
    EXPECT_EQ(replacement_candidate.candidate_revision, stale_review.candidate_revision);

    EXPECT(original_manager->promote(stale_review.review_key, stale_review.added_grants, false).is_error());
    MUST(original_manager->cancel_review(stale_review.review_key));
    auto pending = MUST(replacement_manager->store().pending_installation(initial.installation_id));
    VERIFY(pending.has_value());
    EXPECT_EQ(pending->revision, replacement_candidate.candidate_revision);
    promote_review(*replacement_manager, replacement_candidate);
}

TEST_CASE(manager_staging_cas_preserves_candidates_owned_by_another_review)
{
    auto database = create_database();
    auto first = create_manager(*database);
    auto second = create_manager(*database);
    auto owned_review = MUST(first->stage_source({}, Kind::Script, script_source("1"sv)));

    auto incarnation = MUST(first->store().installation_incarnation(owned_review.installation_id));
    VERIFY(incarnation.has_value());
    auto generation = MUST(first->store().mutation_generation(owned_review.installation_id));
    VERIFY(generation.has_value());
    auto competing_stage = second->stage_source(owned_review.installation_id, Kind::Script, script_source("2"sv), false, 0, true, {},
        Optional<StringView>(*incarnation), generation);
    EXPECT(competing_stage.is_error());
    auto pending = MUST(first->store().pending_installation(owned_review.installation_id));
    VERIFY(pending.has_value());
    EXPECT_EQ(pending->revision, owned_review.candidate_revision);
    EXPECT_EQ(pending->installation.version, "1"sv);
    promote_review(*first, owned_review);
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

TEST_CASE(manager_name_search_is_literal_kind_filtered_and_paged)
{
    auto database = create_database();
    auto manager = create_manager(*database);
    auto script_for_name = [](StringView name, StringView version) {
        return MUST(String::formatted("// ==UserScript==\n// @name {}\n// @namespace test\n// @version {}\n// @grant none\n// ==/UserScript==\n", name, version));
    };
    auto style_for_name = [](StringView name, StringView version) {
        return MUST(String::formatted("/* ==UserStyle==\n@name {}\n@namespace test\n@version {}\n==/UserStyle== */\nbody {{ color: red; }}", name, version));
    };
    auto alpha = MUST(manager->stage_source({}, Kind::Script, script_for_name("Alpha %_ Needle"sv, "1"sv), false, 2));
    promote_review(*manager, alpha);
    auto beta = MUST(manager->stage_source({}, Kind::Script, script_for_name("Beta needle"sv, "1"sv), false, 1));
    promote_review(*manager, beta);
    auto style = MUST(manager->stage_source({}, Kind::Style, style_for_name("Needle style"sv, "1"sv), false, 0));
    promote_review(*manager, style);

    auto all = MUST(manager->list("needle"sv, {}, 0, 10));
    EXPECT_EQ(all.size(), 3u);
    EXPECT_EQ(all[0].id, style.installation_id);
    EXPECT_EQ(all[1].id, beta.installation_id);
    EXPECT_EQ(all[2].id, alpha.installation_id);
    auto scripts = MUST(manager->list("NEEDLE"sv, Kind::Script, 0, 1));
    EXPECT_EQ(scripts.size(), 1u);
    EXPECT_EQ(scripts[0].id, beta.installation_id);
    auto second_script_page = MUST(manager->list("needle"sv, Kind::Script, 1, 1));
    EXPECT_EQ(second_script_page.size(), 1u);
    EXPECT_EQ(second_script_page[0].id, alpha.installation_id);

    auto literal_metacharacters = MUST(manager->list("%_"sv, {}, 0, 10));
    EXPECT_EQ(literal_metacharacters.size(), 1u);
    EXPECT_EQ(literal_metacharacters[0].id, alpha.installation_id);
    auto past_final_style_page = MUST(manager->list_page("needle"sv, Kind::Style, 1, 10));
    EXPECT(past_final_style_page.items.is_empty());
    EXPECT(!past_final_style_page.has_more);
    StringBuilder oversized_query;
    for (size_t i = 0; i < 129; ++i)
        oversized_query.append('x');
    auto query = MUST(oversized_query.to_string());
    EXPECT(manager->list(query, {}, 0, 10).is_error());
    StringBuilder utf8_query;
    for (size_t i = 0; i < 64; ++i)
        utf8_query.append("é"sv);
    auto exact_utf8_limit = MUST(utf8_query.to_string());
    EXPECT(MUST(manager->list(exact_utf8_limit, {}, 0, 10)).is_empty());
    utf8_query.append("é"sv);
    auto over_utf8_limit = MUST(utf8_query.to_string());
    EXPECT(manager->list(over_utf8_limit, {}, 0, 10).is_error());
}

TEST_CASE(manager_site_overrides_use_canonical_exact_http_hosts)
{
    auto database = create_database();
    auto manager = create_manager(*database);
    auto review = MUST(manager->stage_source({}, Kind::Script, script_source("1"sv)));
    promote_review(*manager, review);

    auto unicode_url = URL::Parser::basic_parse("https://BÜCHER.example.:8443/path?q=1"sv);
    VERIFY(unicode_url.has_value());
    MUST(manager->set_site_disabled(review.installation_id, *unicode_url, true));

    auto same_host_other_scheme_port = URL::Parser::basic_parse("http://XN--BCHER-KVA.EXAMPLE.:8080/other"sv);
    VERIFY(same_host_other_scheme_port.has_value());
    EXPECT(MUST(manager->is_site_disabled(review.installation_id, *same_host_other_scheme_port)));

    auto subdomain = URL::Parser::basic_parse("https://sub.xn--bcher-kva.example/"sv);
    VERIFY(subdomain.has_value());
    EXPECT(!MUST(manager->is_site_disabled(review.installation_id, *subdomain)));
    EXPECT_EQ(MUST(manager->disabled_sites(review.installation_id))[0], "xn--bcher-kva.example"sv);

    auto file_url = URL::Parser::basic_parse("file:///tmp/page.html"sv);
    VERIFY(file_url.has_value());
    EXPECT(manager->is_site_disabled(review.installation_id, *file_url).is_error());
    EXPECT(manager->set_site_disabled(review.installation_id, *file_url, true).is_error());

    MUST(manager->set_site_disabled(review.installation_id, *same_host_other_scheme_port, false));
    EXPECT(!MUST(manager->is_site_disabled(review.installation_id, *unicode_url)));
}


TEST_CASE(manager_remains_empty_until_bundled_youtube_script_is_validated_and_seeded)
{
    auto database = create_database();
    auto manager = create_manager(*database);
    EXPECT(MUST(manager->list(0, 10)).is_empty());

    auto source_with_directive = [](StringView directive) {
        StringBuilder source;
        source.append("// ==UserScript==\n// @name YouTube Windowed Fullscreen\n// @namespace https://ladybird.org/gribble\n// @version 1.0.0\n// @match https://www.youtube.com/*\n"sv);
        source.append(directive);
        source.append("// ==/UserScript==\n"sv);
        return MUST(source.to_string());
    };
    for (auto invalid_directive : {
             "// @grant GM.setValue\n"sv,
             "// @require https://example.test/helper.js\n"sv,
             "// @resource image https://example.test/image.png\n"sv,
             "// @updateURL https://example.test/update.user.js\n"sv,
             "// @downloadURL https://example.test/download.user.js\n"sv,
         }) {
        EXPECT(manager->install_bundled_youtube_windowed_userscript_once(source_with_directive(invalid_directive)).is_error());
        EXPECT(MUST(manager->list(0, 10)).is_empty());
    }

    auto source = source_with_directive("// @grant none\n"sv);
    MUST(manager->install_bundled_youtube_windowed_userscript_once(source));
    auto installed = MUST(manager->list(0, 10));
    EXPECT_EQ(installed.size(), 1u);
    EXPECT_EQ(installed[0].id, "gribble-youtube-windowed-fullscreen"sv);
    EXPECT(installed[0].enabled);
    MUST(manager->install_bundled_youtube_windowed_userscript_once(source));
    EXPECT_EQ(MUST(manager->list(0, 10)).size(), 1u);
}

TEST_CASE(manager_bundles_github_repository_file_list_once_and_respects_user_changes)
{
    constexpr auto id = "gribble-github-repository-file-list"sv;
    constexpr auto source = R"(// ==UserScript==
// @name GitHub Repository File List
// @namespace https://ladybird.org/gribble
// @version 1.0.0
// @match https://github.com/*/*
// @grant none
// ==/UserScript==
)"sv;
    auto database = create_database();
    auto manager = create_manager(*database);
    MUST(manager->install_bundled_github_repository_file_list_userscript_once(source));
    auto active = current_installation(*manager, id);
    EXPECT(active.installation.enabled);
    MUST(manager->set_enabled(id, active.installation_incarnation, active.revision, active.mutation_generation, false));

    manager = create_manager(*database);
    MUST(manager->install_bundled_github_repository_file_list_userscript_once(source));
    active = current_installation(*manager, id);
    EXPECT(!active.installation.enabled);
    MUST(manager->remove(id, active.installation_incarnation, active.revision, active.mutation_generation));

    manager = create_manager(*database);
    MUST(manager->install_bundled_github_repository_file_list_userscript_once(source));
    EXPECT(MUST(manager->list(0, 10)).is_empty());
}
