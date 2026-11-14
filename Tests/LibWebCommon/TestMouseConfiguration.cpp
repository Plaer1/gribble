/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/StdLibExtras.h>

#include <cmath>
#include <limits>
#include <LibTest/TestCase.h>
#include <LibWebCommon/Interaction/MouseConfiguration.h>

using namespace Web::Interaction;

TEST_CASE(mouse_configuration_defaults_and_roundtrips)
{
    auto configuration = default_mouse_configuration();
    EXPECT_EQ(configuration.version, 1u);
    EXPECT_EQ(configuration.mode, MouseInteractionMode::Gestures);
    EXPECT_EQ(configuration.radial.entries.size(), 5u);
    EXPECT_EQ(configuration.radial.edge_policy, RadialEdgePolicy::Flow);
    EXPECT_EQ(configuration.radial.entries[0].command, "COMMAND_PAGE_BACK"sv);
    EXPECT_EQ(configuration.radial.entries[0].contexts.size(), 1u);
    EXPECT_EQ(configuration.radial.entries[0].contexts[0], "all"sv);

    auto encoded = MUST(encode_mouse_configuration(configuration));
    auto decoded = MUST(decode_mouse_configuration(encoded));
    EXPECT_EQ(decoded.mode, configuration.mode);
    EXPECT_EQ(decoded.radial.entries.size(), configuration.radial.entries.size());
    EXPECT_EQ(decoded.radial.dead_zone, 26.0);
    EXPECT_EQ(decoded.radial.edge_policy, RadialEdgePolicy::Flow);
}

TEST_CASE(mouse_configuration_partial_import_and_unknown_commands_are_preserved)
{
    auto decoded = MUST(decode_mouse_configuration(R"({"mode":"native","radial":{"entries":[{"id":"new-folder","kind":"submenu","label":"New folder","contexts":["all"],"children":[]},{"id":"future-command","kind":"command","label":"Future","command":"COMMAND_FROM_FUTURE","contexts":["all"]}]}})"sv));
    EXPECT_EQ(decoded.mode, MouseInteractionMode::Native);
    EXPECT_EQ(decoded.radial.layout, RadialMenuLayout::Petals);
    EXPECT_EQ(decoded.radial.edge_policy, RadialEdgePolicy::Flow);
    EXPECT_EQ(decoded.radial.entries.size(), 2u);
    EXPECT_EQ(decoded.radial.entries[1].command, "COMMAND_FROM_FUTURE"sv);

    auto roundtrip = MUST(decode_mouse_configuration(MUST(encode_mouse_configuration(decoded))));
    EXPECT_EQ(roundtrip.radial.entries[1].command, "COMMAND_FROM_FUTURE"sv);
    EXPECT_EQ(roundtrip.radial.entries[0].children.size(), 0u);
}

TEST_CASE(mouse_configuration_rejects_duplicate_ids_bad_contexts_and_unsafe_urls)
{
    auto duplicate_ids = decode_mouse_configuration(R"({"radial":{"entries":[{"id":"same","kind":"command","command":"COMMAND_PAGE_BACK","contexts":["all"]},{"id":"same","kind":"command","command":"COMMAND_PAGE_FORWARD","contexts":["all"]}]}})"sv);
    EXPECT(duplicate_ids.is_error());

    EXPECT(decode_mouse_configuration(R"({"radial":{"entries":[{"id":"bad","kind":"command","command":"COMMAND_PAGE_BACK","contexts":["page","all"]}]}})"sv).is_error());
    EXPECT(decode_mouse_configuration(R"json({"radial":{"entries":[{"id":"bad-url","kind":"url","url":"javascript:alert(1)","contexts":["all"]}]}})json"sv).is_error());
    EXPECT(decode_mouse_configuration(R"({"radial":{"entries":[{"id":"credentials","kind":"url","url":"https://user:secret@example.test/","contexts":["all"]}]}})"sv).is_error());
}

TEST_CASE(mouse_configuration_rejects_invalid_tuning_and_enum_values)
{
    auto configuration = default_mouse_configuration();
    configuration.radial.radius = 999;
    EXPECT(validate_mouse_configuration(configuration).is_error());
    configuration = default_mouse_configuration();
    configuration.mode = static_cast<MouseInteractionMode>(255);
    EXPECT(validate_mouse_configuration(configuration).is_error());
}

TEST_CASE(mouse_configuration_enforces_tree_count_depth_and_finite_values)
{
    auto too_many = default_mouse_configuration();
    too_many.radial.entries.clear();
    for (size_t i = 0; i <= MAX_RADIAL_MENU_ENTRIES; ++i) {
        RadialMenuEntry entry;
        entry.id = MUST(String::formatted("entry-{}", i));
        entry.kind = RadialEntryKind::Command;
        entry.command = "COMMAND_PAGE_BACK"_string;
        entry.contexts.append("all"_string);
        too_many.radial.entries.append(move(entry));
    }
    EXPECT(validate_mouse_configuration(too_many).is_error());

    auto too_deep = default_mouse_configuration();
    auto* entry = &too_deep.radial.entries[0];
    for (size_t depth = 0; depth < MAX_RADIAL_MENU_DEPTH; ++depth) {
        entry->kind = RadialEntryKind::Submenu;
        entry->command = {};
        RadialMenuEntry child;
        child.id = MUST(String::formatted("depth-{}", depth));
        child.kind = RadialEntryKind::Submenu;
        child.contexts.append("all"_string);
        entry->children.append(move(child));
        entry = &entry->children[0];
    }
    entry->kind = RadialEntryKind::Command;
    entry->command = "COMMAND_PAGE_BACK"_string;
    EXPECT(validate_mouse_configuration(too_deep).is_error());

    auto non_finite = default_mouse_configuration();
    non_finite.radial.radius = std::numeric_limits<double>::infinity();
    EXPECT(validate_mouse_configuration(non_finite).is_error());
}

TEST_CASE(mouse_configuration_preserves_explicit_fit_and_clamp_edge_policies)
{
    auto fit = MUST(decode_mouse_configuration(R"({"radial":{"edgePolicy":"fit"}})"sv));
    EXPECT_EQ(fit.radial.edge_policy, RadialEdgePolicy::Fit);
    auto fit_roundtrip = MUST(decode_mouse_configuration(MUST(encode_mouse_configuration(fit))));
    EXPECT_EQ(fit_roundtrip.radial.edge_policy, RadialEdgePolicy::Fit);

    auto clamp = MUST(decode_mouse_configuration(R"({"radial":{"edgePolicy":"clamp"}})"sv));
    EXPECT_EQ(clamp.radial.edge_policy, RadialEdgePolicy::Clamp);
    auto clamp_roundtrip = MUST(decode_mouse_configuration(MUST(encode_mouse_configuration(clamp))));
    EXPECT_EQ(clamp_roundtrip.radial.edge_policy, RadialEdgePolicy::Clamp);
}
