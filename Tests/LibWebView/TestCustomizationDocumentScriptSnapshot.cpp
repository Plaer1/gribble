/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibDatabase/Database.h>
#include <LibTest/TestCase.h>
#include <LibWebCommon/Customization/DocumentScriptDescriptors.h>
#include <LibWebView/Customization/DocumentScriptSnapshot.h>

using namespace WebView::Customization;

static NonnullOwnPtr<Manager> make_manager(NonnullRefPtr<Database::Database> database)
{
    return MUST(Manager::create(move(database)));
}

static NonnullRefPtr<Database::Database> make_database()
{
    return MUST(Database::Database::create_memory_backed({ .foreign_keys = Database::Database::ForeignKeys::Yes }));
}

static void install(Manager& manager, StringView id, Kind kind, StringView source, bool enabled = true)
{
    auto review = MUST(manager.stage_source(id, kind, MUST(String::from_utf8(source)), false, 12, enabled));
    MUST(manager.promote(review.review_key, review.added_grants, false));
}

static String safe_script(StringView extra_metadata = {})
{
    auto grant_directive = extra_metadata.find("@grant "sv).has_value() ? ""sv : "// @grant none\n"sv;
    return MUST(String::formatted(
        "// ==UserScript==\n// @name Snapshot test\n// @namespace test\n// @version 1\n// @match https://example.test/*\n// @include https://example.test/extra*\n// @exclude https://example.test/private*\n// @exclude-match https://example.test/blocked/*\n// @noframes\n// @run-at document-idle\n{}{}// ==/UserScript==\nvoid 0;\n",
        grant_directive, extra_metadata));
}

TEST_CASE(document_script_snapshot_maps_only_enabled_active_approved_scripts)
{
    auto manager = make_manager(make_database());
    install(*manager, "enabled"sv, Kind::Script, safe_script());
    install(*manager, "disabled"sv, Kind::Script, safe_script(), false);

    auto snapshot = MUST(build_document_script_snapshot(*manager));
    EXPECT(snapshot.is_valid());
    EXPECT_EQ(snapshot.descriptors.size(), 1u);
    auto const& descriptor = snapshot.descriptors[0];
    EXPECT_EQ(descriptor.installation_id, "enabled"sv);
    EXPECT(descriptor.revision > 0);
    EXPECT(descriptor.source.contains("void 0;"sv));
    EXPECT_EQ(descriptor.patterns.matches.size(), 1u);
    EXPECT_EQ(descriptor.patterns.includes.size(), 1u);
    EXPECT_EQ(descriptor.patterns.excludes.size(), 1u);
    EXPECT_EQ(descriptor.patterns.exclude_matches.size(), 1u);
    EXPECT(descriptor.patterns.noframes);
    EXPECT_EQ(descriptor.stage, Web::Customization::WireDocumentScriptRunStage::Idle);
    EXPECT_EQ(descriptor.order, 12);

    auto wire = MUST(Web::Customization::serialize_wire_document_script_descriptors(snapshot.descriptors));
    auto decoded = MUST(Web::Customization::parse_wire_document_script_descriptors(wire));
    EXPECT_EQ(decoded.size(), 1u);
    EXPECT_EQ(decoded[0].installation_id, "enabled"sv);
}

TEST_CASE(document_script_snapshot_rejects_unsupported_enabled_installation_atomically)
{
    auto manager = make_manager(make_database());
    install(*manager, "safe"sv, Kind::Script, safe_script());
    install(*manager, "privileged"sv, Kind::Script, safe_script("// @grant GM.getValue\n"sv));

    auto snapshot = MUST(build_document_script_snapshot(*manager));
    EXPECT(!snapshot.is_valid());
    EXPECT_EQ(snapshot.issue->installation_id, "privileged"sv);
    EXPECT(snapshot.descriptors.is_empty());
}

TEST_CASE(document_script_snapshot_skips_styles_without_claiming_they_execute)
{
    auto manager = make_manager(make_database());
    install(*manager, "style"sv, Kind::Style, "/* ==UserStyle==\n@name Style\n@namespace test\n@version 1\n==/UserStyle== */\nbody { color: red; }"sv);
    install(*manager, "script"sv, Kind::Script, safe_script());
    auto mixed_snapshot = MUST(build_document_script_snapshot(*manager));
    EXPECT(mixed_snapshot.is_valid());
    EXPECT_EQ(mixed_snapshot.descriptors.size(), 1u);
    EXPECT_EQ(mixed_snapshot.descriptors[0].installation_id, "script"sv);

    auto other_manager = make_manager(make_database());
    install(*other_manager, "dependency"sv, Kind::Script, safe_script("// @require https://example.test/library.js\n"sv));
    auto dependency_snapshot = MUST(build_document_script_snapshot(*other_manager));
    EXPECT(!dependency_snapshot.is_valid());
    EXPECT_EQ(dependency_snapshot.issue->installation_id, "dependency"sv);
    EXPECT(dependency_snapshot.descriptors.is_empty());
}
