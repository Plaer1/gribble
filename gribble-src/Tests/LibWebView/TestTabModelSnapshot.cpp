/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonValue.h>
#include <AK/StringBuilder.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebView/TabModelSnapshot.h>

using namespace WebView;

static URL::URL parse_url(StringView input)
{
    auto parsed = URL::Parser::basic_parse(input);
    VERIFY(parsed.has_value());
    return parsed.release_value();
}

TEST_CASE(round_trip_large_mixed_hierarchy_and_exact_ids)
{
    constexpr SessionWindowId window = 9'007'199'254'741'111;
    constexpr SessionTabId root_tab = 9'007'199'254'741'000;
    constexpr SessionTabId first_tab = 9'007'199'254'742'000;
    constexpr StackId outer { 9'007'199'254'740'100 };
    constexpr StackId inner { 9'007'199'254'740'101 };

    TabModel original;
    MUST(original.create_stack({ .id = outer, .window_id = window, .name = "Outer"_string, .color = "blue"_string, .collapsed = true, .keep_awake = true }));
    MUST(original.create_stack({ .id = inner, .window_id = window, .parent_stack = outer, .name = "Inner"_string, .color = "green"_string }));
    MUST(original.insert_tab({ .id = root_tab, .window_id = window, .url = parse_url("https://example.test/root"sv) }));

    Vector<TabModelRecord> records;
    records.ensure_capacity(3000);
    for (i64 index = 0; index < 3000; ++index) {
        auto lifecycle = TabLifecycle::Dormant;
        switch (index % 4) {
        case 0:
            lifecycle = TabLifecycle::Live;
            break;
        case 1:
            lifecycle = TabLifecycle::Loading;
            break;
        case 2:
            lifecycle = TabLifecycle::Hibernating;
            break;
        case 3:
            lifecycle = TabLifecycle::Hibernated;
            break;
        }
        records.append({
            .id = first_tab + index,
            .window_id = window,
            .parent_stack = index % 2 == 0 ? outer : inner,
            .title = "duplicate URL"_string,
            .url = parse_url("https://example.test/duplicate"sv),
            .pinned = index % 7 == 0,
            .keep_awake = index == 6,
            .lifecycle = lifecycle,
            .generation = index == 9 ? NumericLimits<u64>::max() : static_cast<u64>(index),
            .last_active = UnixDateTime::from_milliseconds_since_epoch(9'007'199'254'740'993),
        });
    }
    MUST(original.insert_tabs(move(records)));
    MUST(original.move_items({ ModelItemId::tab(root_tab) }, window, {}, 0, true));
    MUST(original.move_items({ ModelItemId::tab(first_tab) }, window, outer, 0, true));
    MUST(original.select_tab(root_tab));
    MUST(original.activate_tab(first_tab + 1));

    auto snapshot = MUST(TabModelSnapshot::capture(original, window));
    auto encoded = MUST(snapshot.encode());
    auto decoded = MUST(TabModelSnapshot::decode(encoded));
    auto restored = MUST(decoded.restore());

    EXPECT_EQ(restored.tab_count(), 3001u);
    EXPECT_EQ(restored.stack_count(), 2u);
    EXPECT_EQ(restored.children(window), original.children(window));
    EXPECT_EQ(restored.children(window, outer), original.children(window, outer));
    EXPECT_EQ(restored.children(window, inner), original.children(window, inner));
    EXPECT_EQ(restored.descendant_count(outer), 3000u);
    EXPECT_EQ(restored.descendant_count(inner), 1500u);
    EXPECT_EQ(restored.selected_tab(window).value(), root_tab);
    EXPECT_EQ(restored.active_tab(window).value(), first_tab + 1);
    EXPECT_EQ(restored.stack(outer)->last_active_tab.value(), first_tab + 1);
    EXPECT_EQ(restored.stack(inner)->last_active_tab.value(), first_tab + 1);
    EXPECT(restored.stack(outer)->collapsed);
    EXPECT(restored.stack(outer)->keep_awake);
    EXPECT(restored.tab(first_tab + 6)->keep_awake);
    EXPECT(restored.tab(first_tab)->pinned);
    EXPECT_EQ(restored.tab(first_tab)->url, restored.tab(first_tab + 2)->url);
    EXPECT_EQ(restored.tab(first_tab + 9)->generation, NumericLimits<u64>::max());
    EXPECT_EQ(restored.tab(first_tab + 9)->last_active.milliseconds_since_epoch(), 9'007'199'254'740'993);
    EXPECT_EQ(restored.tab(first_tab)->lifecycle, TabLifecycle::Dormant);
    EXPECT_EQ(restored.tab(first_tab + 1)->lifecycle, TabLifecycle::Dormant);
    EXPECT_EQ(restored.tab(first_tab + 2)->lifecycle, TabLifecycle::Dormant);
    EXPECT_EQ(restored.tab(first_tab + 3)->lifecycle, TabLifecycle::Hibernated);
}

static StringView simple_snapshot = R"({"version":1,"window":"1","children":[{"type":"tab","id":"2"}],"tabs":[{"id":"2","window":"1","title":"t","url":"https://example.test/","pinned":false,"keepAwake":false,"lifecycle":"live","generation":"0","lastActive":"0"}],"stacks":[]})"sv;

TEST_CASE(malformed_duplicate_cycle_url_window_and_depth_are_rejected)
{
    EXPECT(TabModelSnapshot::decode("{"sv).is_error());
    EXPECT(TabModelSnapshot::decode(R"({"version":1,"window":"1","children":[],"tabs":[],"stacks":[{"id":"10","window":"1","parent":"11","name":"a","color":"","collapsed":false,"keepAwake":false,"children":[{"type":"stack","id":"11"}]},{"id":"11","window":"1","parent":"10","name":"b","color":"","collapsed":false,"keepAwake":false,"children":[{"type":"stack","id":"10"}]}]})"sv).is_error());
    EXPECT(TabModelSnapshot::decode(R"({"version":1,"window":"1","children":[{"type":"tab","id":"2"},{"type":"tab","id":"2"}],"tabs":[{"id":"2","window":"1","title":"t","url":"https://example.test/","pinned":false,"keepAwake":false,"lifecycle":"dormant","generation":"0","lastActive":"0"},{"id":"2","window":"1","title":"t","url":"https://example.test/","pinned":false,"keepAwake":false,"lifecycle":"dormant","generation":"0","lastActive":"0"}],"stacks":[]})"sv).is_error());
    EXPECT(TabModelSnapshot::decode(R"({"version":1,"window":"1","children":[{"type":"tab","id":"2"}],"tabs":[{"id":"2","window":"2","title":"t","url":"https://example.test/","pinned":false,"keepAwake":false,"lifecycle":"dormant","generation":"0","lastActive":"0"}],"stacks":[]})"sv).is_error());
    EXPECT(TabModelSnapshot::decode(R"({"version":1,"window":"1","children":[{"type":"tab","id":"2"}],"tabs":[{"id":"2","window":"1","title":"t","url":"https://example.test/","pinned":false,"keepAwake":false,"lifecycle":"running","generation":"0","lastActive":"0"}],"stacks":[]})"sv).is_error());
    EXPECT(TabModelSnapshot::decode(R"({"version":1,"window":"1","children":[{"type":"tab","id":"2"}],"tabs":[{"id":"2","window":"1","title":"t","url":"http://[broken","pinned":false,"keepAwake":false,"lifecycle":"dormant","generation":"0","lastActive":"0"}],"stacks":[]})"sv).is_error());

    StringBuilder deep_json;
    for (size_t i = 0; i < TabModelSnapshot::maximum_depth + 1; ++i)
        deep_json.append('[');
    for (size_t i = 0; i < TabModelSnapshot::maximum_depth + 1; ++i)
        deep_json.append(']');
    EXPECT(TabModelSnapshot::decode(MUST(deep_json.to_string())).is_error());
}

TEST_CASE(restore_returns_candidate_and_normalizes_unsafe_states)
{
    auto parsed = MUST(TabModelSnapshot::decode(simple_snapshot));
    auto restored = MUST(parsed.restore());
    EXPECT_EQ(restored.tab(2)->lifecycle, TabLifecycle::Dormant);

    TabModel existing;
    MUST(existing.insert_tab({ .id = 99, .window_id = 9, .url = parse_url("https://unchanged.test/"sv) }));
    auto invalid = parsed;
    invalid.tabs[0].record.id = -1;
    EXPECT(invalid.restore().is_error());
    EXPECT_EQ(existing.tab_count(), 1u);
    EXPECT(existing.tab(99));
}

TEST_CASE(canonical_identifiers_reject_precision_loss_and_overflow)
{
    EXPECT(TabModelSnapshot::decode(R"({"version":1,"window":"01","children":[],"tabs":[],"stacks":[]})"sv).is_error());
    EXPECT(TabModelSnapshot::decode(R"({"version":1,"window":"9223372036854775808","children":[],"tabs":[],"stacks":[]})"sv).is_error());
}

TEST_CASE(snapshot_validation_rejects_duplicate_children_within_one_list)
{
    auto duplicate_tab = MUST(TabModelSnapshot::decode(simple_snapshot));
    duplicate_tab.root_children.append(ModelItemId::tab(2));
    EXPECT(duplicate_tab.encode().is_error());

    auto duplicate_stack = MUST(TabModelSnapshot::decode(simple_snapshot));
    duplicate_stack.root_children.clear();
    duplicate_stack.root_children.append(ModelItemId::stack({ 3 }));
    duplicate_stack.tabs[0].record.parent_stack = StackId { 4 };

    TabModelSnapshotStack outer;
    outer.stack.id = { 3 };
    outer.stack.window_id = 1;
    outer.children.append(ModelItemId::stack({ 4 }));
    outer.children.append(ModelItemId::stack({ 4 }));

    TabModelSnapshotStack inner;
    inner.stack.id = { 4 };
    inner.stack.window_id = 1;
    inner.stack.parent_stack = StackId { 3 };
    inner.children.append(ModelItemId::tab(2));
    duplicate_stack.stacks.append(move(outer));
    duplicate_stack.stacks.append(move(inner));
    EXPECT(duplicate_stack.encode().is_error());
}

TEST_CASE(streaming_encode_preserves_compact_schema_bytes)
{
    auto snapshot = MUST(TabModelSnapshot::decode(simple_snapshot));
    auto encoded = MUST(snapshot.encode());
    EXPECT_EQ(encoded, R"({"version":1,"window":"1","children":[{"type":"tab","id":"2"}],"tabs":[{"id":"2","window":"1","title":"t","url":"https://example.test/","pinned":false,"keepAwake":false,"lifecycle":"live","generation":"0","lastActive":"0"}],"stacks":[]})"_string);
    EXPECT_EQ(MUST(TabModelSnapshot::decode(encoded)).tabs[0].record.title, "t"_string);
}

TEST_CASE(encode_size_preflight_matches_escaped_json_at_exact_limit)
{
    auto snapshot = MUST(TabModelSnapshot::decode(simple_snapshot));
    auto special_text = [] {
        StringBuilder builder;
        builder.append('\b');
        builder.append('\n');
        builder.append('\t');
        builder.append('"');
        builder.append('\\');
        builder.append('\x01');
        builder.append("λ雪"sv);
        return MUST(builder.to_string());
    }();
    snapshot.tabs[0].record.title = special_text;
    snapshot.tabs[0].record.parent_stack = StackId { 3 };
    snapshot.selected_tab = 2;
    snapshot.active_tab = 2;
    snapshot.root_children.clear();
    snapshot.root_children.append(ModelItemId::stack({ 3 }));
    TabModelSnapshotStack stack;
    stack.stack = {
        .id = { 3 },
        .window_id = 1,
        .name = special_text,
        .color = special_text,
        .collapsed = true,
        .keep_awake = true,
        .last_active_tab = 2,
        .descendant_count = 1,
    };
    stack.children.append(ModelItemId::tab(2));
    snapshot.stacks.append(move(stack));

    auto baseline = MUST(snapshot.encode());
    auto remaining = TabModelSnapshot::maximum_serialized_bytes - baseline.byte_count();
    StringBuilder exact_title;
    exact_title.append(snapshot.tabs[0].record.title);
    exact_title.append_repeated('x', remaining);
    snapshot.tabs[0].record.title = MUST(exact_title.to_string());
    auto exact = MUST(snapshot.encode());
    EXPECT_EQ(exact.byte_count(), TabModelSnapshot::maximum_serialized_bytes);

    StringBuilder oversized_title;
    oversized_title.append(snapshot.tabs[0].record.title);
    oversized_title.append('y');
    snapshot.tabs[0].record.title = MUST(oversized_title.to_string());
    EXPECT(snapshot.encode().is_error());
}

TEST_CASE(encode_size_preflight_counts_minimum_signed_timestamp)
{
    auto snapshot = MUST(TabModelSnapshot::decode(simple_snapshot));
    snapshot.tabs[0].record.last_active = UnixDateTime::from_milliseconds_since_epoch(NumericLimits<i64>::min());
    snapshot.tabs[0].record.generation = NumericLimits<u64>::max();
    auto encoded = MUST(snapshot.encode());
    EXPECT(encoded.bytes_as_string_view().contains("\"generation\":\"18446744073709551615\""sv));
    EXPECT(encoded.bytes_as_string_view().contains("\"lastActive\":\"-9223372036854775808\""sv));
    auto decoded = MUST(TabModelSnapshot::decode(encoded));
    EXPECT_EQ(decoded.tabs[0].record.last_active.milliseconds_since_epoch(), NumericLimits<i64>::min());
    EXPECT_EQ(decoded.tabs[0].record.generation, NumericLimits<u64>::max());
}

TEST_CASE(known_key_and_integer_emission_preserves_escaped_value_bytes)
{
    auto snapshot = MUST(TabModelSnapshot::decode(simple_snapshot));
    StringBuilder title;
    title.append('\b');
    title.append('\n');
    title.append('\t');
    title.append('"');
    title.append('\\');
    title.append('\x01');
    title.append("λ雪"sv);
    snapshot.tabs[0].record.title = MUST(title.to_string());

    auto encoded = MUST(snapshot.encode());
    EXPECT(encoded.bytes_as_string_view().contains("\"title\":\"\\b\\n\\t\\\"\\\\\\u0001λ雪\""sv));
    EXPECT_EQ(MUST(TabModelSnapshot::decode(encoded)).tabs[0].record.title, snapshot.tabs[0].record.title);
}

TEST_CASE(snapshot_value_emission_matches_generic_json_string_serializer)
{
    Vector<String> values;
    values.append(""_string);
    values.append("ordinary ASCII value 123"_string);
    values.append("slash / stays literal"_string);
    values.append("é雪\u2028\u2029😀"_string);
    values.append("quote \" and backslash \\"_string);

    for (u8 byte = 0; byte < 0x20; ++byte) {
        StringBuilder value;
        if (byte % 2 == 0)
            value.append(static_cast<char>(byte));
        value.append("middle"sv);
        if (byte % 2 != 0)
            value.append(static_cast<char>(byte));
        values.append(MUST(value.to_string()));
    }

    for (auto const& value : values) {
        auto snapshot = MUST(TabModelSnapshot::decode(simple_snapshot));
        snapshot.tabs[0].record.title = value;

        auto encoded = MUST(snapshot.encode());
        auto expected_json_value = JsonValue(value).serialized();
        StringBuilder expected_field;
        expected_field.append("\"title\":"sv);
        expected_field.append(expected_json_value);
        auto expected_field_string = MUST(expected_field.to_string());
        EXPECT(encoded.bytes_as_string_view().contains(expected_field_string.bytes_as_string_view()));
        EXPECT_EQ(MUST(TabModelSnapshot::decode(encoded)).tabs[0].record.title, value);
    }
}

TEST_CASE(tile_layout_round_trips_and_rejects_invalid_tree_metadata)
{
    constexpr SessionWindowId window = 9'007'199'254'741'111;
    constexpr SessionTabId first_tab = 9'007'199'254'741'000;
    constexpr auto pane_limit = TabModelStackSnapshotTiling::maximum_panes;
    constexpr SessionTabId end_tab = first_tab + pane_limit + 1;
    TabModel model;
    for (SessionTabId id = first_tab; id < end_tab; ++id)
        MUST(model.insert_tab({ .id = id, .window_id = window, .title = "Page"_string, .url = parse_url("https://example.test/"sv) }));
    MUST(model.select_tab(first_tab));
    MUST(model.activate_tab(first_tab + 3));

    auto native_snapshot = MUST(TabModelSnapshot::capture(model, window));
    Vector<LogicalTabIdentity> identities;
    for (SessionTabId id = first_tab; id < end_tab; ++id) {
        StringBuilder incarnation;
        incarnation.appendff("{:032x}", static_cast<u64>(id));
        identities.append({ .tab_id = id, .incarnation = MUST(incarnation.to_string()) });
    }
    auto stack_snapshot = MUST(TabModelStackSnapshot::from_snapshot(native_snapshot, identities));
    TabModelStackSnapshotTiling tiling;
    tiling.focused_tab = first_tab + 3;
    tiling.nodes.append({ .axis = TabModelStackSnapshotTileAxis::Horizontal, .first_child = 1, .second_child = 2 });
    tiling.nodes.append({ .axis = TabModelStackSnapshotTileAxis::Vertical, .first_child = 3, .second_child = 4 });
    tiling.nodes.append({ .axis = TabModelStackSnapshotTileAxis::Vertical, .first_child = 5, .second_child = 6 });
    tiling.nodes.append({ .tab = first_tab });
    tiling.nodes.append({ .tab = first_tab + 1 });
    tiling.nodes.append({ .tab = first_tab + 2 });
    tiling.nodes.append({ .tab = first_tab + 3 });
    stack_snapshot.tiling = tiling;

    auto encoded = MUST(stack_snapshot.encode());
    EXPECT(encoded.bytes_as_string_view().contains("\"focusedTab\":\"9007199254741003\""sv));
    EXPECT(encoded.bytes_as_string_view().contains("\"tab\":\"9007199254741000\""sv));
    auto decoded = MUST(TabModelStackSnapshot::decode(encoded));
    ASSERT(decoded.tiling.has_value());
    EXPECT_EQ(decoded.tiling->focused_tab, first_tab + 3);
    EXPECT_EQ(decoded.tiling->nodes.size(), 7u);
    EXPECT(decoded.tiling->nodes[0].axis.has_value() && decoded.tiling->nodes[0].axis.value() == TabModelStackSnapshotTileAxis::Horizontal);
    MUST(decoded.apply_to(native_snapshot, identities));

    auto version_one = stack_snapshot;
    version_one.version = 1;
    version_one.tiling.clear();
    auto encoded_version_one = MUST(version_one.encode());
    EXPECT(encoded_version_one.bytes_as_string_view().contains("\"version\":1"sv));
    auto decoded_version_one = MUST(TabModelStackSnapshot::decode(encoded_version_one));
    EXPECT_EQ(decoded_version_one.version, TabModelStackSnapshot::current_version);
    EXPECT(!decoded_version_one.tiling.has_value());

    auto duplicate_tab = stack_snapshot;
    duplicate_tab.tiling->nodes[4].tab = first_tab;
    EXPECT(duplicate_tab.encode().is_error());

    // Repeatedly split the deepest leaf, up to and then past the host's pane limit.
    auto skewed = stack_snapshot;
    auto& layout = skewed.tiling.value();
    layout.nodes.clear();
    layout.focused_tab = first_tab;
    layout.nodes.append({ .tab = first_tab });
    for (u32 pane = 1; pane <= pane_limit; ++pane) {
        auto leaf = static_cast<u32>(layout.nodes.size() - 1);
        auto previous_tab = layout.nodes[leaf].tab;
        layout.nodes[leaf] = { .axis = TabModelStackSnapshotTileAxis::Vertical, .first_child = leaf + 1, .second_child = leaf + 2 };
        layout.nodes.append({ .tab = previous_tab });
        layout.nodes.append({ .tab = first_tab + pane });
        if (pane + 1 == pane_limit) {
            auto deepest_supported = MUST(skewed.encode());
            auto restored = MUST(TabModelStackSnapshot::decode(deepest_supported));
            EXPECT_EQ(restored.tiling->nodes.size(), TabModelStackSnapshotTiling::maximum_nodes);
        }
    }
    EXPECT(skewed.encode().is_error());

    auto invalid_axis = stack_snapshot;
    invalid_axis.tiling->nodes[0].axis = static_cast<TabModelStackSnapshotTileAxis>(0xff);
    EXPECT(invalid_axis.encode().is_error());

    auto wrong_focus = stack_snapshot;
    wrong_focus.tiling->focused_tab = first_tab;
    EXPECT(wrong_focus.apply_to(native_snapshot, identities).is_error());
}

TEST_CASE(display_title_override_is_stack_metadata_and_round_trips_without_changing_document_title)
{
    constexpr SessionWindowId window = 9;
    constexpr SessionTabId tab_id = 12;
    TabModel model;
    MUST(model.insert_tab({ .id = tab_id, .window_id = window, .title = "Page title"_string, .url = parse_url("https://example.test/"sv) }));
    MUST(model.set_display_title_override(tab_id, "User label"_string));

    auto native_snapshot = MUST(TabModelSnapshot::capture(model, window));
    Vector<LogicalTabIdentity> identities;
    identities.append({ .tab_id = tab_id, .incarnation = "0123456789abcdef0123456789abcdef"_string });
    auto stack_snapshot = MUST(TabModelStackSnapshot::from_snapshot(native_snapshot, identities));
    auto encoded = MUST(stack_snapshot.encode());
    EXPECT(encoded.bytes_as_string_view().contains("\"displayTitle\":\"User label\""sv));

    auto decoded = MUST(TabModelStackSnapshot::decode(encoded));
    auto restored = MUST(decoded.apply_to(native_snapshot, identities));
    EXPECT_EQ(restored.tabs[0].record.title, "Page title"_string);
    EXPECT_EQ(restored.tabs[0].record.display_title_override, Optional<String> { "User label"_string });

    MUST(model.set_display_title_override(tab_id, {}));
    EXPECT(!model.tab(tab_id)->display_title_override.has_value());

    StringBuilder oversized_label;
    for (size_t index = 0; index < 1025; ++index)
        MUST(oversized_label.try_append('x'));
    EXPECT(model.set_display_title_override(tab_id, MUST(oversized_label.to_string())).is_error());
}

TEST_CASE(single_space_and_local_pins_round_trip_across_stack_snapshots)
{
    constexpr SessionWindowId window = 1;
    constexpr StackId outer { 80 };
    constexpr StackId inner { 81 };
    auto inner_item = ModelItemId::stack(inner);
    auto first = ModelItemId::tab(21);
    auto second = ModelItemId::tab(22);
    TabModel model;
    MUST(model.create_stack({ .id = outer, .window_id = window, .name = "Group"_string }));
    MUST(model.create_stack({ .id = inner, .window_id = window, .parent_stack = outer, .name = " "_string }));
    MUST(model.insert_tab({ .id = 21, .window_id = window, .parent_stack = outer, .title = "First"_string, .url = parse_url("https://example.test/first"sv) }));
    MUST(model.insert_tab({ .id = 22, .window_id = window, .parent_stack = outer, .title = "Second"_string, .url = parse_url("https://example.test/second"sv) }));
    MUST(model.insert_tab({ .id = 23, .window_id = window, .parent_stack = inner, .url = parse_url("https://example.test/child"sv) }));
    MUST(model.set_muted(21, true));
    MUST(model.set_display_title_override(21, " "_string));
    MUST(model.set_item_pinned(second, true));
    MUST(model.set_item_pinned(inner_item, true));
    MUST(model.set_item_pinned(first, true));
    EXPECT_EQ(model.children(window, outer), (Vector<ModelItemId> { second, inner_item, first }));
    MUST(model.reorder(first, 0));
    EXPECT_EQ(model.children(window, outer), (Vector<ModelItemId> { first, second, inner_item }));
    EXPECT(model.tab(21)->parent_stack == Optional<StackId> { outer });
    EXPECT(!model.tab(23)->pinned);
    EXPECT(model.reorder(first, 3).is_error());
    MUST(model.set_item_pinned(second, false));
    EXPECT_EQ(model.children(window, outer), (Vector<ModelItemId> { first, inner_item, second }));

    auto native = MUST(TabModelSnapshot::capture(model, window));
    auto encoded = MUST(native.encode());
    auto restored = MUST(MUST(TabModelSnapshot::decode(encoded)).restore());
    EXPECT(restored.is_pinned(inner_item));
    EXPECT(!restored.is_pinned(second));
    EXPECT_EQ(restored.stack(inner)->name, " "_string);
    EXPECT(restored.tab(21)->muted);
    EXPECT_EQ(restored.tab(21)->display_title_override, Optional<String> { " "_string });
    EXPECT_EQ(restored.children(window, outer), model.children(window, outer));

    Vector<LogicalTabIdentity> identities;
    for (auto id : { 21, 22, 23 })
        identities.append({ .tab_id = id, .incarnation = MUST(String::formatted("{:032x}", id)) });
    auto durable = MUST(TabModelStackSnapshot::from_snapshot(native, identities));
    auto durable_encoded = MUST(durable.encode());
    auto decoded = MUST(TabModelStackSnapshot::decode(durable_encoded));
    auto combined = MUST(decoded.apply_to(native, identities));
    auto recovered = MUST(combined.restore());
    EXPECT(recovered.is_pinned(inner_item));
    EXPECT_EQ(recovered.children(window, outer), model.children(window, outer));
    EXPECT(recovered.tab(21)->muted);
    EXPECT_EQ(recovered.tab(21)->display_title_override, Optional<String> { " "_string });
}
