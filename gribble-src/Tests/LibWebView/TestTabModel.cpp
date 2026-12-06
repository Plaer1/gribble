/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/NumericLimits.h>
#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebView/TabModel.h>

#include <chrono>

using namespace WebView;

static URL::URL url(StringView value)
{
    auto parsed = URL::Parser::basic_parse(value);
    VERIFY(parsed.has_value());
    return parsed.release_value();
}

TEST_CASE(window_scoped_bulk_collapse_is_single_delta_and_idempotent)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 10 }, .window_id = 1, .name = "First root"_string }));
    MUST(model.create_stack({ .id = { 11 }, .window_id = 1, .parent_stack = StackId { 10 }, .name = "Nested"_string }));
    MUST(model.create_stack({ .id = { 12 }, .window_id = 1, .name = "Second root"_string }));
    MUST(model.create_stack({ .id = { 20 }, .window_id = 2, .name = "Other window"_string }));
    MUST(model.create_stack({ .id = { 21 }, .window_id = 2, .parent_stack = StackId { 20 }, .name = "Other nested"_string }));
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1, .parent_stack = StackId { 11 }, .lifecycle = TabLifecycle::Live, .generation = 2 },
        { .id = 2, .window_id = 1, .parent_stack = StackId { 12 }, .lifecycle = TabLifecycle::Dormant },
        { .id = 3, .window_id = 2, .parent_stack = StackId { 21 }, .lifecycle = TabLifecycle::Dormant },
    }));
    MUST(model.restore_window_state(1, 1, 1));
    MUST(model.restore_window_state(2, 3, 3));

    auto revision_before = model.revision();
    auto counts_before = model.lifecycle_counts();
    auto window_one_children = model.children(1);
    auto nested_children = model.children(1, StackId { 11 });
    auto active_before = model.active_tab(1);
    auto selected_before = model.selected_tab(1);
    auto other_active_before = model.active_tab(2);
    size_t notifications = 0;
    Vector<ModelItemId> last_updated;
    model.set_change_callback([&](auto const& delta) {
        ++notifications;
        last_updated = delta.updated;
        EXPECT(delta.inserted.is_empty());
        EXPECT(delta.removed.is_empty());
        EXPECT(delta.moved.is_empty());
    });

    EXPECT_EQ(MUST(model.set_collapsed_for_window(1, true)), true);
    EXPECT_EQ(model.revision(), revision_before + 1);
    EXPECT_EQ(notifications, 1u);
    EXPECT_EQ(last_updated.size(), 3u);
    for (auto id : { StackId { 10 }, StackId { 11 }, StackId { 12 } }) {
        EXPECT(model.stack(id)->collapsed);
        EXPECT(last_updated.contains_slow(ModelItemId::stack(id)));
    }
    EXPECT(!model.stack({ 20 })->collapsed);
    EXPECT(!model.stack({ 21 })->collapsed);
    EXPECT_EQ(model.children(1), window_one_children);
    EXPECT_EQ(model.children(1, StackId { 11 }), nested_children);
    EXPECT_EQ(model.active_tab(1), active_before);
    EXPECT_EQ(model.selected_tab(1), selected_before);
    EXPECT_EQ(model.active_tab(2), other_active_before);
    auto counts_after_collapse = model.lifecycle_counts();
    EXPECT_EQ(counts_after_collapse.live_tab_count, counts_before.live_tab_count);
    EXPECT_EQ(counts_after_collapse.dormant_tab_count, counts_before.dormant_tab_count);

    EXPECT_EQ(MUST(model.set_collapsed_for_window(1, true)), false);
    EXPECT_EQ(model.revision(), revision_before + 1);
    EXPECT_EQ(notifications, 1u);
    EXPECT_EQ(MUST(model.set_collapsed_for_window(1, false)), true);
    EXPECT_EQ(model.revision(), revision_before + 2);
    EXPECT_EQ(notifications, 2u);
    EXPECT_EQ(last_updated.size(), 3u);
    for (auto id : { StackId { 10 }, StackId { 11 }, StackId { 12 } })
        EXPECT(!model.stack(id)->collapsed);
    EXPECT(!model.stack({ 20 })->collapsed);
    EXPECT(!model.stack({ 21 })->collapsed);
    EXPECT(model.set_collapsed_for_window(0, true).is_error());
    EXPECT_EQ(model.revision(), revision_before + 2);
}

TEST_CASE(large_order_and_cached_counts)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 10 }, .window_id = 1, .name = "outer"_string }));
    MUST(model.create_stack({ .id = { 11 }, .window_id = 1, .parent_stack = StackId { 10 }, .name = "inner"_string }));
    Vector<TabModelRecord> records;
    for (i64 id = 1; id <= 3000; ++id)
        records.append({ .id = id, .window_id = 1, .parent_stack = StackId { id % 2 ? 11 : 10 }, .url = url("https://example.com/same"sv) });
    size_t notifications = 0;
    model.set_change_callback([&](auto const&) { ++notifications; });
    MUST(model.insert_tabs(move(records)));
    EXPECT_EQ(model.tab_count(), 3000u);
    EXPECT_EQ(model.descendant_count({ 10 }), 3000u);
    EXPECT_EQ(model.descendant_count({ 11 }), 1500u);
    auto odd_tabs = model.children(1, StackId { 11 });
    EXPECT_EQ(odd_tabs.size(), 1500u);
    EXPECT_EQ(odd_tabs[0], ModelItemId::tab(1));
    EXPECT_EQ(odd_tabs[1], ModelItemId::tab(3));
    EXPECT_EQ(model.tab(1)->url, model.tab(3)->url);
    EXPECT_EQ(notifications, 1u);
}

TEST_CASE(children_page_is_bounded_ordered_and_window_scoped)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 90000 }, .window_id = 1, .name = "Early stack"_string }));

    Vector<TabModelRecord> records;
    for (SessionTabId id = 1; id <= 8200; ++id)
        records.append({ .id = id, .window_id = 1, .url = url("https://bounded.test/"sv) });
    records.append({ .id = 9001, .window_id = 2, .url = url("https://other-window.test/"sv) });
    MUST(model.insert_tabs(move(records)));

    auto root_page = model.children_page(1, {}, 0, 8192);
    EXPECT_EQ(root_page.items.size(), 8192u);
    EXPECT(root_page.has_more);
    EXPECT_EQ(root_page.items[0], ModelItemId::stack({ 90000 }));
    EXPECT_EQ(root_page.items[1], ModelItemId::tab(1));
    EXPECT_EQ(model.child_count(1), 8201u);
    EXPECT_EQ(model.child_count(2), 1u);

    auto root_tail = model.children_page(1, {}, 8192, 8192);
    Vector<ModelItemId> expected_tail;
    for (SessionTabId id = 8192; id <= 8200; ++id)
        expected_tail.append(ModelItemId::tab(id));
    EXPECT_EQ(root_tail.items, expected_tail);
    EXPECT(!root_tail.has_more);

    auto other_window = model.children_page(2, {}, 0, 10);
    EXPECT_EQ(other_window.items, (Vector<ModelItemId> { ModelItemId::tab(9001) }));
    EXPECT(!other_window.has_more);
    EXPECT(model.children_page(2, StackId { 90000 }, 0, 10).items.is_empty());
    EXPECT_EQ(model.child_count(2, StackId { 90000 }), 0u);

    auto zero_limit = model.children_page(1, {}, 0, 0);
    EXPECT(zero_limit.items.is_empty());
    EXPECT(zero_limit.has_more);
    auto offset_past_end = model.children_page(1, {}, NumericLimits<size_t>::max(), 10);
    EXPECT(offset_past_end.items.is_empty());
    EXPECT(!offset_past_end.has_more);
    auto oversized_limit = model.children_page(1, {}, 0, NumericLimits<size_t>::max());
    EXPECT_EQ(oversized_limit.items.size(), model.child_count(1));
    EXPECT(!oversized_limit.has_more);
}

TEST_CASE(preferred_descendant_uses_valid_last_active_then_bounded_ordered_fallback)
{
    TabModel model;
    Vector<Variant<TabModelStack, TabModelRecord>> items;
    items.append(TabModelStack { .id = { 10 }, .window_id = 1, .name = "root"_string });
    items.append(TabModelStack { .id = { 11 }, .window_id = 1, .parent_stack = StackId { 10 }, .name = "nested"_string });
    items.append(TabModelRecord { .id = 20, .window_id = 1, .parent_stack = StackId { 11 }, .url = url("https://first.test/"sv) });
    items.append(TabModelRecord { .id = 21, .window_id = 1, .parent_stack = StackId { 11 }, .url = url("https://last.test/"sv) });
    MUST(model.insert_tree(move(items)));

    auto fallback = MUST(model.preferred_descendant(StackId { 10 }, 16));
    EXPECT_EQ(fallback, Optional<SessionTabId> { 20 });
    EXPECT(model.preferred_descendant(StackId { 10 }, 1).is_error());

    MUST(model.activate_tab(21));
    auto last_active = MUST(model.preferred_descendant(StackId { 10 }, 16));
    EXPECT_EQ(last_active, Optional<SessionTabId> { 21 });
    EXPECT_EQ(MUST(model.preferred_descendant(StackId { 10 }, 1)), Optional<SessionTabId> { 21 });
    EXPECT(model.preferred_descendant(StackId { 999 }, 16).is_error());
}

TEST_CASE(insert_tree_preserves_preorder_and_updates_existing_ancestors_once)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 1 }, .window_id = 1, .name = "existing"_string }));
    size_t events = 0;
    TabModelDelta delivered;
    model.set_change_callback([&](auto const& delta) {
        ++events;
        delivered = delta;
    });

    Vector<Variant<TabModelStack, TabModelRecord>> items;
    items.append(TabModelStack { .id = { 10 }, .window_id = 1, .parent_stack = StackId { 1 }, .name = "outer"_string, .descendant_count = 999 });
    items.append(TabModelRecord { .id = 20, .window_id = 1, .parent_stack = StackId { 10 }, .title = "First"_string, .url = url("https://same.test/"sv) });
    items.append(TabModelStack { .id = { 11 }, .window_id = 1, .parent_stack = StackId { 10 }, .name = "nested"_string, .last_active_tab = 20 });
    items.append(TabModelRecord { .id = 21, .window_id = 1, .parent_stack = StackId { 11 }, .title = "Duplicate"_string, .url = url("https://same.test/"sv) });
    items.append(TabModelRecord { .id = 22, .window_id = 1, .parent_stack = StackId { 1 }, .title = "Last"_string, .url = url("https://last.test/"sv) });
    MUST(model.insert_tree(move(items)));

    EXPECT_EQ(events, 1u);
    EXPECT_EQ(delivered.inserted.size(), 5u);
    EXPECT_EQ(delivered.updated.size(), 1u);
    EXPECT_EQ(delivered.updated[0], ModelItemId::stack({ 1 }));
    EXPECT_EQ(model.children(1, StackId { 1 }), (Vector<ModelItemId> { ModelItemId::stack({ 10 }), ModelItemId::tab(22) }));
    EXPECT_EQ(model.children(1, StackId { 10 }), (Vector<ModelItemId> { ModelItemId::tab(20), ModelItemId::stack({ 11 }) }));
    EXPECT_EQ(model.children(1, StackId { 11 }), (Vector<ModelItemId> { ModelItemId::tab(21) }));
    EXPECT_EQ(model.descendant_count({ 1 }), 3u);
    EXPECT_EQ(model.descendant_count({ 10 }), 2u);
    EXPECT_EQ(model.descendant_count({ 11 }), 1u);
    EXPECT(!model.stack({ 10 })->last_active_tab.has_value());
    EXPECT_EQ(model.tab(20)->url, model.tab(21)->url);
    EXPECT(!model.selected_tab(1).has_value());
    EXPECT(!model.active_tab(1).has_value());
}

TEST_CASE(insert_tree_batches_three_thousand_leaves_without_activation)
{
    TabModel model;
    size_t events = 0;
    size_t inserted_count = 0;
    model.set_change_callback([&](auto const& delta) {
        ++events;
        inserted_count = delta.inserted.size();
    });
    Vector<Variant<TabModelStack, TabModelRecord>> items;
    items.ensure_capacity(3001);
    items.append(TabModelStack { .id = { 100 }, .window_id = 1, .name = "bulk"_string });
    for (i64 id = 1; id <= 3000; ++id)
        items.append(TabModelRecord { .id = id, .window_id = 1, .parent_stack = StackId { 100 }, .url = url("https://duplicate.test/"sv) });
    MUST(model.insert_tree(move(items)));
    EXPECT_EQ(events, 1u);
    EXPECT_EQ(inserted_count, 3001u);
    EXPECT_EQ(model.tab_count(), 3000u);
    EXPECT_EQ(model.descendant_count({ 100 }), 3000u);
    EXPECT_EQ(model.tab(1)->url, model.tab(3000)->url);
    EXPECT(!model.selected_tab(1).has_value());
    EXPECT(!model.active_tab(1).has_value());
}

TEST_CASE(insert_tree_invalid_late_input_leaves_entire_model_unchanged)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 5 }, .window_id = 1 }));
    MUST(model.insert_tab({ .id = 7, .window_id = 1, .parent_stack = StackId { 5 }, .url = url("https://existing.test/"sv) }));
    MUST(model.select_tab(7));
    MUST(model.activate_tab(7));
    size_t events = 0;
    model.set_change_callback([&](auto const&) { ++events; });
    auto revision = model.revision();
    auto before_root = model.children(1);
    auto before_children = model.children(1, StackId { 5 });

    Vector<Variant<TabModelStack, TabModelRecord>> late_missing_parent;
    late_missing_parent.append(TabModelStack { .id = { 10 }, .window_id = 1, .parent_stack = StackId { 5 } });
    late_missing_parent.append(TabModelRecord { .id = 11, .window_id = 1, .parent_stack = StackId { 10 } });
    late_missing_parent.append(TabModelRecord { .id = 12, .window_id = 1, .parent_stack = StackId { 99 } });
    EXPECT(model.insert_tree(move(late_missing_parent)).is_error());

    Vector<Variant<TabModelStack, TabModelRecord>> later_parent_cycle;
    later_parent_cycle.append(TabModelStack { .id = { 40 }, .window_id = 1, .parent_stack = StackId { 41 } });
    later_parent_cycle.append(TabModelStack { .id = { 41 }, .window_id = 1, .parent_stack = StackId { 40 } });
    EXPECT(model.insert_tree(move(later_parent_cycle)).is_error());

    Vector<Variant<TabModelStack, TabModelRecord>> duplicate;
    duplicate.append(TabModelStack { .id = { 20 }, .window_id = 1 });
    duplicate.append(TabModelStack { .id = { 20 }, .window_id = 1 });
    EXPECT(model.insert_tree(move(duplicate)).is_error());

    Vector<Variant<TabModelStack, TabModelRecord>> cross_window;
    cross_window.append(TabModelStack { .id = { 30 }, .window_id = 2, .parent_stack = StackId { 5 } });
    EXPECT(model.insert_tree(move(cross_window)).is_error());

    Vector<Variant<TabModelStack, TabModelRecord>> invalid_lifecycle;
    invalid_lifecycle.append(TabModelRecord { .id = 31, .window_id = 1, .lifecycle = static_cast<TabLifecycle>(255) });
    EXPECT(model.insert_tree(move(invalid_lifecycle)).is_error());

    EXPECT_EQ(events, 0u);
    EXPECT_EQ(model.revision(), revision);
    EXPECT_EQ(model.tab_count(), 1u);
    EXPECT_EQ(model.stack_count(), 1u);
    EXPECT_EQ(model.children(1), before_root);
    EXPECT_EQ(model.children(1, StackId { 5 }), before_children);
    EXPECT_EQ(model.selected_tab(1).value(), 7);
    EXPECT_EQ(model.active_tab(1).value(), 7);
}

TEST_CASE(insert_tree_rejects_depth_over_sixty_four_without_mutation)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 1 }, .window_id = 1 }));
    auto revision = model.revision();
    Vector<Variant<TabModelStack, TabModelRecord>> items;
    Optional<StackId> parent = StackId { 1 };
    for (i64 id = 10; id < 75; ++id) {
        items.append(TabModelStack { .id = { id }, .window_id = 1, .parent_stack = parent });
        parent = StackId { id };
    }
    EXPECT(model.insert_tree(move(items)).is_error());
    EXPECT_EQ(model.revision(), revision);
    EXPECT_EQ(model.stack_count(), 1u);
    EXPECT_EQ(model.descendant_count({ 1 }), 0u);
}

TEST_CASE(insert_tree_enforces_sixty_four_edges_for_stacks_and_leaves)
{
    TabModel leaf_at_limit;
    Vector<Variant<TabModelStack, TabModelRecord>> items;
    items.append(TabModelStack { .id = { 1 }, .window_id = 1 });
    Optional<StackId> parent = StackId { 1 };
    for (i64 id = 2; id <= 64; ++id) {
        items.append(TabModelStack { .id = { id }, .window_id = 1, .parent_stack = parent });
        parent = StackId { id };
    }
    items.append(TabModelRecord { .id = 100, .window_id = 1, .parent_stack = parent, .url = url("https://deep.test/"sv) });
    MUST(leaf_at_limit.insert_tree(move(items)));
    EXPECT_EQ(leaf_at_limit.stack_count(), 64u);
    EXPECT_EQ(leaf_at_limit.tab_count(), 1u);
    EXPECT_EQ(leaf_at_limit.descendant_count({ 1 }), 1u);

    TabModel empty_at_limit;
    Vector<Variant<TabModelStack, TabModelRecord>> empty_tree;
    empty_tree.append(TabModelStack { .id = { 1 }, .window_id = 1 });
    parent = StackId { 1 };
    for (i64 id = 2; id <= 65; ++id) {
        empty_tree.append(TabModelStack { .id = { id }, .window_id = 1, .parent_stack = parent });
        parent = StackId { id };
    }
    MUST(empty_at_limit.insert_tree(move(empty_tree)));
    EXPECT_EQ(empty_at_limit.stack_count(), 65u);
    auto revision = empty_at_limit.revision();

    Vector<Variant<TabModelStack, TabModelRecord>> too_deep_leaf;
    too_deep_leaf.append(TabModelRecord { .id = 100, .window_id = 1, .parent_stack = parent, .url = url("https://too-deep.test/"sv) });
    EXPECT(empty_at_limit.insert_tree(move(too_deep_leaf)).is_error());

    Vector<Variant<TabModelStack, TabModelRecord>> too_deep_stack;
    too_deep_stack.append(TabModelStack { .id = { 200 }, .window_id = 1, .parent_stack = parent });
    EXPECT(empty_at_limit.insert_tree(move(too_deep_stack)).is_error());
    EXPECT_EQ(empty_at_limit.revision(), revision);
    EXPECT_EQ(empty_at_limit.stack_count(), 65u);
    EXPECT_EQ(empty_at_limit.descendant_count({ 1 }), 0u);
}

TEST_CASE(create_stack_with_tabs_is_one_atomic_ordered_mutation)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 10 }, .window_id = 1, .name = "parent"_string }));
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1, .url = url("https://one.test/"sv) },
        { .id = 2, .window_id = 1, .url = url("https://two.test/"sv) },
        { .id = 3, .window_id = 1, .url = url("https://three.test/"sv) },
        { .id = 4, .window_id = 1, .parent_stack = StackId { 10 }, .url = url("https://four.test/"sv) },
        { .id = 5, .window_id = 1, .parent_stack = StackId { 10 }, .url = url("https://five.test/"sv) },
    }));
    MUST(model.select_tab(2));
    MUST(model.activate_tab(2));
    auto active_before = model.active_tab(1);
    auto selected_before = model.selected_tab(1);
    auto lifecycle_before = model.lifecycle_counts();
    size_t events = 0;
    TabModelDelta delivered;
    model.set_change_callback([&](auto const& delta) {
        ++events;
        delivered = delta;
    });
    auto old_revision = model.revision();

    MUST(model.create_stack_with_tabs({ .id = { 20 }, .window_id = 1, .name = "group"_string }, { 1, 3 }));
    EXPECT_EQ(events, 1u);
    EXPECT_EQ(model.revision(), old_revision + 1);
    EXPECT_EQ(delivered.inserted, (Vector<ModelItemId> { ModelItemId::stack({ 20 }) }));
    EXPECT_EQ(delivered.moved, (Vector<ModelItemId> { ModelItemId::tab(1), ModelItemId::tab(3) }));
    EXPECT_EQ(model.children(1), (Vector<ModelItemId> { ModelItemId::stack({ 10 }), ModelItemId::stack({ 20 }), ModelItemId::tab(2) }));
    EXPECT_EQ(model.children(1, StackId { 20 }), (Vector<ModelItemId> { ModelItemId::tab(1), ModelItemId::tab(3) }));
    EXPECT_EQ(model.descendant_count({ 20 }), 2u);
    EXPECT_EQ(model.tab(1)->lifecycle, TabLifecycle::Dormant);
    EXPECT_EQ(model.tab(3)->lifecycle, TabLifecycle::Dormant);
    EXPECT_EQ(model.active_tab(1), active_before);
    EXPECT_EQ(model.selected_tab(1), selected_before);
    EXPECT_EQ(model.lifecycle_counts().live_tab_count, lifecycle_before.live_tab_count);
    EXPECT_EQ(model.lifecycle_counts().dormant_tab_count, lifecycle_before.dormant_tab_count);
}

TEST_CASE(create_stack_with_three_thousand_tabs_is_one_bounded_mutation)
{
    TabModel model;
    Vector<TabModelRecord> records;
    Vector<SessionTabId> selected_ids;
    Vector<ModelItemId> expected_moved;
    Vector<ModelItemId> expected_children;
    records.ensure_capacity(3000);
    selected_ids.ensure_capacity(3000);
    expected_moved.ensure_capacity(3000);
    expected_children.ensure_capacity(3000);
    for (i64 id = 1; id <= 3000; ++id) {
        records.append({ .id = id, .window_id = 1, .url = url("https://duplicate.test/"sv) });
        selected_ids.append(id);
        expected_moved.append(ModelItemId::tab(id));
        expected_children.append(ModelItemId::tab(id));
    }
    MUST(model.insert_tabs(move(records)));
    MUST(model.select_tab(1500));
    MUST(model.activate_tab(1500));
    auto active_before = model.active_tab(1);
    auto selected_before = model.selected_tab(1);
    auto lifecycle_before = model.lifecycle_counts();
    auto revision_before = model.revision();

    size_t notifications = 0;
    TabModelDelta delivered;
    model.set_change_callback([&](auto const& delta) {
        ++notifications;
        delivered = delta;
    });

    auto started = std::chrono::steady_clock::now();
    MUST(model.create_stack_with_tabs({ .id = { 4000 }, .window_id = 1, .name = "3,000 selected"_string }, move(selected_ids)));
    auto elapsed = std::chrono::steady_clock::now() - started;

    EXPECT(elapsed < std::chrono::seconds(5));
    outln("create_stack_with_tabs grouped 3,000 leaves in {} ms", std::chrono::duration_cast<std::chrono::milliseconds>(elapsed).count());
    EXPECT_EQ(notifications, 1u);
    EXPECT_EQ(model.revision(), revision_before + 1);
    EXPECT_EQ(delivered.inserted, (Vector<ModelItemId> { ModelItemId::stack({ 4000 }) }));
    EXPECT_EQ(delivered.moved.size(), 3000u);
    EXPECT_EQ(delivered.moved, expected_moved);
    EXPECT_EQ(model.children(1), (Vector<ModelItemId> { ModelItemId::stack({ 4000 }) }));
    EXPECT_EQ(model.children(1, StackId { 4000 }), expected_children);
    EXPECT_EQ(model.descendant_count({ 4000 }), 3000u);
    EXPECT_EQ(model.active_tab(1), active_before);
    EXPECT_EQ(model.selected_tab(1), selected_before);
    EXPECT_EQ(model.lifecycle_counts().live_tab_count, lifecycle_before.live_tab_count);
    EXPECT_EQ(model.lifecycle_counts().dormant_tab_count, lifecycle_before.dormant_tab_count);
}

TEST_CASE(create_stack_with_tabs_rejects_invalid_selection_without_partial_mutation)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 10 }, .window_id = 1 }));
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1 },
        { .id = 2, .window_id = 1 },
        { .id = 3, .window_id = 1, .pinned = true },
        { .id = 4, .window_id = 1, .parent_stack = StackId { 10 } },
        { .id = 5, .window_id = 2 },
    }));
    MUST(model.activate_tab(1));
    auto revision = model.revision();
    auto root_before = model.children(1);
    auto stack_children_before = model.children(1, StackId { 10 });
    auto active_before = model.active_tab(1);
    size_t events = 0;
    model.set_change_callback([&](auto const&) { ++events; });

    EXPECT(model.create_stack_with_tabs({ .id = { 20 }, .window_id = 1 }, { 1 }).is_error());
    EXPECT(model.create_stack_with_tabs({ .id = { 20 }, .window_id = 1 }, { 1, 1 }).is_error());
    EXPECT(model.create_stack_with_tabs({ .id = { 20 }, .window_id = 1 }, { 1, 3 }).is_error());
    EXPECT(model.create_stack_with_tabs({ .id = { 20 }, .window_id = 1 }, { 1, 4 }).is_error());
    EXPECT(model.create_stack_with_tabs({ .id = { 20 }, .window_id = 1 }, { 1, 5 }).is_error());
    EXPECT(model.create_stack_with_tabs({ .id = { 20 }, .window_id = 1 }, { 1, 99 }).is_error());

    EXPECT_EQ(events, 0u);
    EXPECT_EQ(model.revision(), revision);
    EXPECT(!model.stack({ 20 }));
    EXPECT_EQ(model.children(1), root_before);
    EXPECT_EQ(model.children(1, StackId { 10 }), stack_children_before);
    EXPECT_EQ(model.active_tab(1), active_before);
}

TEST_CASE(create_stack_with_dragged_tab_is_atomic_and_preserves_tree_order)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 10 }, .window_id = 1, .name = "outer"_string }));
    MUST(model.create_stack({ .id = { 11 }, .window_id = 1, .parent_stack = StackId { 10 }, .name = "inner"_string }));
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1, .title = {}, .url = url("https://one.test/"sv) },
        { .id = 2, .window_id = 1, .parent_stack = StackId { 11 }, .title = {}, .url = url("https://target.test/"sv) },
        { .id = 3, .window_id = 1, .parent_stack = StackId { 11 }, .title = {}, .url = url("https://sibling.test/"sv) },
        { .id = 4, .window_id = 1, .title = {}, .url = url("https://dragged.test/"sv) },
        { .id = 5, .window_id = 1, .title = {}, .url = url("https://pinned.test/"sv), .pinned = true },
        { .id = 6, .window_id = 2, .title = {}, .url = url("https://foreign.test/"sv) },
    }));
    MUST(model.activate_tab(4));
    auto active_before = model.active_tab(1);
    auto selected_before = model.selected_tab(1);
    auto lifecycle_before = model.lifecycle_counts();
    auto revision_before = model.revision();
    size_t events = 0;
    TabModelDelta delivered;
    model.set_change_callback([&](auto const& delta) {
        ++events;
        delivered = delta;
    });

    MUST(model.create_stack_with_dragged_tab({ .id = { 20 }, .window_id = 1, .parent_stack = StackId { 11 }, .name = "group"_string }, 2, { 4 }));
    EXPECT_EQ(events, 1u);
    EXPECT_EQ(model.revision(), revision_before + 1);
    EXPECT_EQ(delivered.inserted, (Vector<ModelItemId> { ModelItemId::stack({ 20 }) }));
    EXPECT_EQ(delivered.moved, (Vector<ModelItemId> { ModelItemId::tab(2), ModelItemId::tab(4) }));
    EXPECT_EQ(model.children(1), (Vector<ModelItemId> { ModelItemId::stack({ 10 }), ModelItemId::tab(1), ModelItemId::tab(5) }));
    EXPECT_EQ(model.children(1, StackId { 10 }), (Vector<ModelItemId> { ModelItemId::stack({ 11 }) }));
    EXPECT_EQ(model.children(1, StackId { 11 }), (Vector<ModelItemId> { ModelItemId::stack({ 20 }), ModelItemId::tab(3) }));
    EXPECT_EQ(model.children(1, StackId { 20 }), (Vector<ModelItemId> { ModelItemId::tab(2), ModelItemId::tab(4) }));
    EXPECT_EQ(model.descendant_count({ 20 }), 2u);
    EXPECT_EQ(model.descendant_count({ 11 }), 3u);
    EXPECT_EQ(model.descendant_count({ 10 }), 3u);
    EXPECT_EQ(model.stack({ 20 })->last_active_tab, Optional<SessionTabId> { 4 });
    EXPECT_EQ(model.active_tab(1), active_before);
    EXPECT_EQ(model.selected_tab(1), selected_before);
    EXPECT_EQ(model.tab(4)->lifecycle, TabLifecycle::Dormant);
    EXPECT_EQ(model.lifecycle_counts().dormant_tab_count, lifecycle_before.dormant_tab_count);
    EXPECT_EQ(model.lifecycle_counts().live_tab_count, lifecycle_before.live_tab_count);
}

TEST_CASE(create_stack_with_dragged_tab_preserves_same_parent_sibling_order)
{
    TabModel model;
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1, .url = url("https://source.test/"sv) },
        { .id = 2, .window_id = 1, .url = url("https://unrelated-before.test/"sv) },
        { .id = 3, .window_id = 1, .url = url("https://target.test/"sv) },
        { .id = 4, .window_id = 1, .url = url("https://unrelated-after.test/"sv) },
    }));
    MUST(model.select_tab(1));
    MUST(model.activate_tab(1));
    auto revision_before = model.revision();
    size_t events = 0;
    model.set_change_callback([&](auto const&) { ++events; });

    MUST(model.create_stack_with_dragged_tab({ .id = { 20 }, .window_id = 1, .name = "group"_string }, 3, { 1 }));

    EXPECT_EQ(events, 1u);
    EXPECT_EQ(model.revision(), revision_before + 1);
    EXPECT_EQ(model.children(1), (Vector<ModelItemId> { ModelItemId::tab(2), ModelItemId::stack({ 20 }), ModelItemId::tab(4) }));
    EXPECT_EQ(model.children(1, StackId { 20 }), (Vector<ModelItemId> { ModelItemId::tab(3), ModelItemId::tab(1) }));
    EXPECT_EQ(model.stack({ 20 })->last_active_tab, Optional<SessionTabId> { 1 });
    EXPECT_EQ(model.selected_tab(1), Optional<SessionTabId> { 1 });
    EXPECT_EQ(model.active_tab(1), Optional<SessionTabId> { 1 });
}

TEST_CASE(create_stack_with_dragged_tab_repairs_counts_and_last_active_when_moving_nested_descendant_to_root)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 10 }, .window_id = 1, .name = "outer"_string }));
    MUST(model.create_stack({ .id = { 11 }, .window_id = 1, .parent_stack = StackId { 10 }, .name = "inner"_string }));
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1, .url = url("https://target.test/"sv) },
        { .id = 2, .window_id = 1, .parent_stack = StackId { 11 }, .url = url("https://source.test/"sv) },
        { .id = 3, .window_id = 1, .parent_stack = StackId { 11 }, .url = url("https://remaining.test/"sv) },
        { .id = 4, .window_id = 1, .url = url("https://unrelated.test/"sv) },
    }));
    MUST(model.select_tab(2));
    MUST(model.activate_tab(2));
    auto active_before = model.active_tab(1);
    auto selected_before = model.selected_tab(1);
    auto revision_before = model.revision();
    size_t events = 0;
    TabModelDelta delivered;
    model.set_change_callback([&](auto const& delta) {
        ++events;
        delivered = delta;
    });

    MUST(model.create_stack_with_dragged_tab({ .id = { 20 }, .window_id = 1, .name = "root group"_string }, 1, { 2 }));

    EXPECT_EQ(events, 1u);
    EXPECT_EQ(model.revision(), revision_before + 1);
    EXPECT_EQ(model.children(1), (Vector<ModelItemId> { ModelItemId::stack({ 10 }), ModelItemId::stack({ 20 }), ModelItemId::tab(4) }));
    EXPECT_EQ(model.children(1, StackId { 10 }), (Vector<ModelItemId> { ModelItemId::stack({ 11 }) }));
    EXPECT_EQ(model.children(1, StackId { 11 }), (Vector<ModelItemId> { ModelItemId::tab(3) }));
    EXPECT_EQ(model.children(1, StackId { 20 }), (Vector<ModelItemId> { ModelItemId::tab(1), ModelItemId::tab(2) }));
    EXPECT_EQ(model.descendant_count({ 10 }), 1u);
    EXPECT_EQ(model.descendant_count({ 11 }), 1u);
    EXPECT_EQ(model.descendant_count({ 20 }), 2u);
    EXPECT_EQ(model.stack({ 10 })->last_active_tab, Optional<SessionTabId> { 3 });
    EXPECT_EQ(model.stack({ 11 })->last_active_tab, Optional<SessionTabId> { 3 });
    EXPECT_EQ(model.stack({ 20 })->last_active_tab, Optional<SessionTabId> { 2 });
    EXPECT_EQ(delivered.updated.size(), 2u);
    EXPECT(delivered.updated.contains_slow(ModelItemId::stack({ 10 })));
    EXPECT(delivered.updated.contains_slow(ModelItemId::stack({ 11 })));
    EXPECT_EQ(model.active_tab(1), active_before);
    EXPECT_EQ(model.selected_tab(1), selected_before);
}

TEST_CASE(create_stack_with_dragged_tab_moves_group_with_mixed_parents)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 10 }, .window_id = 1, .name = "outer"_string }));
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1, .url = url("https://d1.test/"sv) },
        { .id = 2, .window_id = 1, .url = url("https://d2.test/"sv) },
        { .id = 3, .window_id = 1, .parent_stack = StackId { 10 }, .url = url("https://before.test/"sv) },
        { .id = 4, .window_id = 1, .parent_stack = StackId { 10 }, .url = url("https://target.test/"sv) },
        { .id = 5, .window_id = 1, .parent_stack = StackId { 10 }, .url = url("https://d3.test/"sv) },
        { .id = 6, .window_id = 1, .parent_stack = StackId { 10 }, .url = url("https://after.test/"sv) },
        { .id = 7, .window_id = 1, .url = url("https://root-after.test/"sv) },
    }));
    MUST(model.select_tab(2));
    MUST(model.activate_tab(2));
    auto revision_before = model.revision();
    size_t events = 0;
    TabModelDelta delivered;
    model.set_change_callback([&](auto const& delta) {
        ++events;
        delivered = delta;
    });

    MUST(model.create_stack_with_dragged_tab({ .id = { 20 }, .window_id = 1, .parent_stack = StackId { 10 }, .name = "group"_string }, 4, { 1, 2, 5 }));

    EXPECT_EQ(events, 1u);
    EXPECT_EQ(model.revision(), revision_before + 1);
    EXPECT_EQ(delivered.inserted, (Vector<ModelItemId> { ModelItemId::stack({ 20 }) }));
    EXPECT_EQ(delivered.moved, (Vector<ModelItemId> { ModelItemId::tab(4), ModelItemId::tab(1), ModelItemId::tab(2), ModelItemId::tab(5) }));
    EXPECT_EQ(model.children(1), (Vector<ModelItemId> { ModelItemId::stack({ 10 }), ModelItemId::tab(7) }));
    EXPECT_EQ(model.children(1, StackId { 10 }), (Vector<ModelItemId> { ModelItemId::tab(3), ModelItemId::stack({ 20 }), ModelItemId::tab(6) }));
    EXPECT_EQ(model.children(1, StackId { 20 }), (Vector<ModelItemId> { ModelItemId::tab(4), ModelItemId::tab(1), ModelItemId::tab(2), ModelItemId::tab(5) }));
    EXPECT_EQ(model.descendant_count({ 20 }), 4u);
    EXPECT_EQ(model.descendant_count({ 10 }), 6u);
    EXPECT_EQ(model.stack({ 20 })->last_active_tab, Optional<SessionTabId> { 2 });
    EXPECT_EQ(model.active_tab(1), Optional<SessionTabId> { 2 });
    EXPECT_EQ(model.selected_tab(1), Optional<SessionTabId> { 2 });
}

TEST_CASE(create_stack_with_dragged_tab_rejects_invalid_inputs_atomically)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 10 }, .window_id = 1 }));
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1 },
        { .id = 2, .window_id = 1, .parent_stack = StackId { 10 } },
        { .id = 3, .window_id = 1, .pinned = true },
        { .id = 4, .window_id = 2 },
    }));
    MUST(model.select_tab(1));
    MUST(model.activate_tab(1));
    auto revision = model.revision();
    auto roots = model.children(1);
    auto nested = model.children(1, StackId { 10 });
    auto selected = model.selected_tab(1);
    auto active = model.active_tab(1);
    size_t events = 0;
    model.set_change_callback([&](auto const&) { ++events; });

    EXPECT(model.create_stack_with_dragged_tab({ .id = { 20 }, .window_id = 1 }, 1, { 1 }).is_error());
    EXPECT(model.create_stack_with_dragged_tab({ .id = { 20 }, .window_id = 1 }, 1, { 3 }).is_error());
    EXPECT(model.create_stack_with_dragged_tab({ .id = { 20 }, .window_id = 1 }, 1, { 4 }).is_error());
    EXPECT(model.create_stack_with_dragged_tab({ .id = { 10 }, .window_id = 1 }, 1, { 2 }).is_error());
    EXPECT(model.create_stack_with_dragged_tab({ .id = { 20 }, .window_id = 1, .parent_stack = StackId { 10 } }, 1, { 2 }).is_error());
    EXPECT(model.create_stack_with_dragged_tab({ .id = { 20 }, .window_id = 1 }, 1, { 99 }).is_error());
    EXPECT(model.create_stack_with_dragged_tab({ .id = { 20 }, .window_id = 1 }, 1, {}).is_error());
    EXPECT(model.create_stack_with_dragged_tab({ .id = { 20 }, .window_id = 1 }, 1, { 2, 2 }).is_error());
    EXPECT(model.create_stack_with_dragged_tab({ .id = { 20 }, .window_id = 1 }, 1, { 2, 1 }).is_error());
    EXPECT(model.create_stack_with_dragged_tab({ .id = { 20 }, .window_id = 1 }, 1, { 2, 3 }).is_error());

    EXPECT_EQ(events, 0u);
    EXPECT_EQ(model.revision(), revision);
    EXPECT(!model.stack({ 20 }));
    EXPECT_EQ(model.children(1), roots);
    EXPECT_EQ(model.children(1, StackId { 10 }), nested);
    EXPECT_EQ(model.selected_tab(1), selected);
    EXPECT_EQ(model.active_tab(1), active);
}

TEST_CASE(create_stack_with_dragged_tab_rejects_excessive_depth_before_mutation)
{
    TabModel model;
    Optional<StackId> parent;
    for (i64 id = 1; id <= 64; ++id) {
        MUST(model.create_stack({ .id = { id }, .window_id = 1, .parent_stack = parent }));
        parent = StackId { id };
    }
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1, .parent_stack = parent },
        { .id = 2, .window_id = 1, .parent_stack = parent },
    }));
    auto revision = model.revision();
    auto children_before = model.children(1, parent);
    size_t events = 0;
    model.set_change_callback([&](auto const&) { ++events; });

    EXPECT(model.create_stack_with_dragged_tab({ .id = { 100 }, .window_id = 1, .parent_stack = parent }, 1, { 2 }).is_error());
    EXPECT_EQ(events, 0u);
    EXPECT_EQ(model.revision(), revision);
    EXPECT(!model.stack({ 100 }));
    EXPECT_EQ(model.children(1, parent), children_before);
}

TEST_CASE(invalid_mutations_are_atomic)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 5 }, .window_id = 1 }));
    MUST(model.create_stack({ .id = { 6 }, .window_id = 1, .parent_stack = StackId { 5 } }));
    MUST(model.insert_tab({ .id = 7, .window_id = 1, .parent_stack = StackId { 6 }, .url = url("https://a.test/"sv) }));
    auto revision = model.revision();
    EXPECT(model.create_stack({ .id = { 6 }, .window_id = 1 }).is_error());
    Vector<ModelItemId> cycle;
    cycle.append(ModelItemId::stack({ 5 }));
    EXPECT(model.move_items(cycle, 1, StackId { 6 }, 0).is_error());
    EXPECT_EQ(model.revision(), revision);
    EXPECT_EQ(model.stack({ 5 })->parent_stack.has_value(), false);
    EXPECT_EQ(model.tab(7)->parent_stack.value(), StackId { 6 });
}

TEST_CASE(metadata_and_pin_changes_update_without_reordering)
{
    TabModel model;
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1 },
        { .id = 2, .window_id = 1 },
    }));
    auto before = model.children(1);
    MUST(model.set_tab_metadata(1, "updated title"_string, url("https://updated.test/"sv)));
    MUST(model.set_pinned(1, true));
    EXPECT_EQ(model.tab(1)->title, "updated title"_string);
    EXPECT_EQ(model.tab(1)->url, url("https://updated.test/"sv));
    EXPECT(model.tab(1)->pinned);
    EXPECT_EQ(model.children(1), before);
}

TEST_CASE(nesting_pinning_selection_and_batched_events)
{
    TabModel model;
    size_t events = 0;
    model.set_change_callback([&](auto const&) { ++events; });
    MUST(model.create_stack({ .id = { 1 }, .window_id = 1, .name = "group"_string }));
    MUST(model.insert_tab({ .id = 10, .window_id = 1, .parent_stack = StackId { 1 }, .url = url("https://same.test/"sv), .pinned = true }));
    MUST(model.insert_tab({ .id = 11, .window_id = 1, .parent_stack = StackId { 1 }, .url = url("https://same.test/"sv) }));
    MUST(model.select_tab(11));
    MUST(model.activate_tab(11));
    MUST(model.update_lifecycle(11, TabLifecycle::Loading, 0, 1));
    EXPECT_EQ(model.selected_tab(1).value(), 11);
    EXPECT_EQ(model.active_tab(1).value(), 11);
    EXPECT(model.move_items({ ModelItemId::tab(10) }, 1, {}, 0).is_error());
    MUST(model.move_items({ ModelItemId::tab(10) }, 1, {}, 0, true));
    MUST(model.ungroup_stack({ 1 }));
    auto closed = MUST(model.close_snapshot({ 10, 11 }));
    EXPECT_EQ(closed.size(), 2u);
    EXPECT_EQ(model.tab_count(), 0u);
    EXPECT_EQ(events, 9u);
}

TEST_CASE(ungroup_splices_children_between_existing_siblings)
{
    TabModel model;
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1 },
        { .id = 2, .window_id = 1 },
        { .id = 3, .window_id = 1 },
        { .id = 4, .window_id = 1 },
    }));
    MUST(model.create_stack({ .id = { 20 }, .window_id = 1 }));
    MUST(model.move_items({ ModelItemId::tab(2), ModelItemId::tab(3) }, 1, StackId { 20 }, 0));
    MUST(model.move_items({ ModelItemId::tab(1), ModelItemId::stack({ 20 }), ModelItemId::tab(4) }, 1, {}, 0, true));
    MUST(model.ungroup_stack({ 20 }));
    auto ordered = model.children(1);
    EXPECT_EQ(ordered.size(), 4u);
    EXPECT_EQ(ordered[0], ModelItemId::tab(1));
    EXPECT_EQ(ordered[1], ModelItemId::tab(2));
    EXPECT_EQ(ordered[2], ModelItemId::tab(3));
    EXPECT_EQ(ordered[3], ModelItemId::tab(4));
}

TEST_CASE(cross_window_nested_move_and_ambiguous_selection)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 30 }, .window_id = 1 }));
    MUST(model.create_stack({ .id = { 31 }, .window_id = 1, .parent_stack = StackId { 30 } }));
    MUST(model.insert_tab({ .id = 32, .window_id = 1, .parent_stack = StackId { 31 } }));
    MUST(model.activate_tab(32));
    MUST(model.select_tab(32));
    auto revision = model.revision();
    EXPECT(model.move_items({ ModelItemId::stack({ 30 }), ModelItemId::stack({ 31 }) }, 2, {}, 0).is_error());
    EXPECT_EQ(model.revision(), revision);
    MUST(model.move_items({ ModelItemId::stack({ 30 }) }, 2, {}, 0));
    EXPECT_EQ(model.stack({ 30 })->window_id, 2);
    EXPECT_EQ(model.stack({ 31 })->window_id, 2);
    EXPECT_EQ(model.tab(32)->window_id, 2);
    EXPECT_EQ(model.active_tab(1).has_value(), false);
    EXPECT_EQ(model.active_tab(2).has_value(), false);
    EXPECT_EQ(model.selected_tab(1).has_value(), false);
}

TEST_CASE(root_stack_same_parent_and_cross_window_moves_preserve_last_active_references)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 29 }, .window_id = 1 }));
    MUST(model.create_stack({ .id = { 30 }, .window_id = 1 }));
    MUST(model.create_stack({ .id = { 31 }, .window_id = 1, .parent_stack = StackId { 30 } }));
    MUST(model.create_stack({ .id = { 40 }, .window_id = 2 }));
    MUST(model.insert_tabs({
        { .id = 32, .window_id = 1, .parent_stack = StackId { 31 } },
        { .id = 41, .window_id = 2, .parent_stack = StackId { 40 } },
    }));
    MUST(model.activate_tab(32));
    MUST(model.activate_tab(41));

    auto root_last_active = model.stack({ 30 })->last_active_tab;
    auto nested_last_active = model.stack({ 31 })->last_active_tab;
    auto foreign_last_active = model.stack({ 40 })->last_active_tab;
    EXPECT_EQ(root_last_active, Optional<SessionTabId> { 32 });
    EXPECT_EQ(nested_last_active, Optional<SessionTabId> { 32 });
    EXPECT_EQ(foreign_last_active, Optional<SessionTabId> { 41 });

    // Reordering within the same root parent leaves each descendant relationship intact.
    MUST(model.move_items({ ModelItemId::stack({ 30 }) }, 1, {}, 0));
    EXPECT_EQ(model.stack({ 30 })->last_active_tab, root_last_active);
    EXPECT_EQ(model.stack({ 31 })->last_active_tab, nested_last_active);
    EXPECT_EQ(model.stack({ 40 })->last_active_tab, foreign_last_active);

    // A root-to-root move changes only window ownership. Nested parent links and
    // every stack's valid last-active descendant remain exactly the same.
    MUST(model.move_items({ ModelItemId::stack({ 30 }) }, 2, {}, 0));
    EXPECT_EQ(model.stack({ 30 })->window_id, 2);
    EXPECT_EQ(model.stack({ 31 })->window_id, 2);
    EXPECT_EQ(model.tab(32)->window_id, 2);
    EXPECT_EQ(model.stack({ 30 })->last_active_tab, root_last_active);
    EXPECT_EQ(model.stack({ 31 })->last_active_tab, nested_last_active);
    EXPECT_EQ(model.stack({ 40 })->last_active_tab, foreign_last_active);
}

TEST_CASE(close_repairs_last_active_and_lifecycle_rejects_stale_and_overflow)
{
    TabModel model;
    MUST(model.create_stack({ .id = { 40 }, .window_id = 1 }));
    MUST(model.insert_tab({ .id = 41, .window_id = 1, .parent_stack = StackId { 40 } }));
    MUST(model.insert_tab({ .id = 42, .window_id = 1, .parent_stack = StackId { 40 } }));
    MUST(model.activate_tab(41));
    MUST(model.close_snapshot({ 41 }));
    EXPECT_EQ(model.stack({ 40 })->last_active_tab.value(), 42);
    MUST(model.activate_tab(42));
    MUST(model.move_items({ ModelItemId::tab(42) }, 1, {}, 0));
    EXPECT_EQ(model.stack({ 40 })->last_active_tab.has_value(), false);
    MUST(model.update_lifecycle(42, TabLifecycle::Loading, 0, 1));
    auto revision = model.revision();
    EXPECT(model.update_lifecycle(42, TabLifecycle::Live, 0, 1).is_error());
    EXPECT(model.update_lifecycle(42, TabLifecycle::Live, 1, NumericLimits<u64>::max()).is_error());
    EXPECT_EQ(model.revision(), revision);
    MUST(model.insert_tab({ .id = 43, .window_id = 1, .generation = NumericLimits<u64>::max() }));
    EXPECT(model.update_lifecycle(43, TabLifecycle::Loading, NumericLimits<u64>::max(), 0).is_error());
}

TEST_CASE(lifecycle_counts_distinguish_dormant_and_hibernated_tabs)
{
    TabModel model;
    MUST(model.insert_tabs({
        { .id = 1, .window_id = 1, .lifecycle = TabLifecycle::Dormant },
        { .id = 2, .window_id = 1, .lifecycle = TabLifecycle::Dormant },
        { .id = 3, .window_id = 1, .lifecycle = TabLifecycle::Dormant },
        { .id = 4, .window_id = 1, .lifecycle = TabLifecycle::Dormant },
        { .id = 5, .window_id = 1, .lifecycle = TabLifecycle::Dormant },
        { .id = 6, .window_id = 1, .lifecycle = TabLifecycle::Dormant },
    }));
    MUST(model.create_stack({ .id = { 10 }, .window_id = 1 }));

    MUST(model.update_lifecycle(2, TabLifecycle::Loading, 0, 1));
    MUST(model.update_lifecycle(3, TabLifecycle::Loading, 0, 1));
    MUST(model.update_lifecycle(3, TabLifecycle::Failed, 1, 2));
    MUST(model.update_lifecycle(4, TabLifecycle::Loading, 0, 1));
    MUST(model.update_lifecycle(4, TabLifecycle::Live, 1, 2));
    MUST(model.update_lifecycle(4, TabLifecycle::Hibernating, 2, 3));
    MUST(model.update_lifecycle(4, TabLifecycle::Hibernated, 3, 4));
    MUST(model.update_lifecycle(5, TabLifecycle::Loading, 0, 1));
    MUST(model.update_lifecycle(5, TabLifecycle::Live, 1, 2));
    MUST(model.update_lifecycle(6, TabLifecycle::Loading, 0, 1));
    MUST(model.update_lifecycle(6, TabLifecycle::Live, 1, 2));
    MUST(model.update_lifecycle(6, TabLifecycle::Hibernating, 2, 3));

    auto counts = model.lifecycle_counts();
    EXPECT_EQ(counts.logical_tab_count, 6u);
    EXPECT_EQ(counts.dormant_tab_count, 1u);
    EXPECT_EQ(counts.loading_tab_count, 1u);
    EXPECT_EQ(counts.live_tab_count, 1u);
    EXPECT_EQ(counts.hibernating_tab_count, 1u);
    EXPECT_EQ(counts.hibernated_tab_count, 1u);
    EXPECT_EQ(counts.failed_tab_count, 1u);
    EXPECT_EQ(counts.stack_count, 1u);

    TabModel other_profile;
    auto isolated_counts = other_profile.lifecycle_counts();
    EXPECT_EQ(isolated_counts.logical_tab_count, 0u);
    EXPECT_EQ(isolated_counts.stack_count, 0u);
}

TEST_CASE(change_observers_are_ordered_safe_to_mutate_and_queue_reentrant_deltas)
{
    TabModel model;
    Vector<u64> delivered;
    model.set_change_callback([&](auto const& delta) { delivered.append(100 + delta.revision); });

    TabModel::ChangeObserverId first_observer_id { 0 };
    TabModel::ChangeObserverId second_observer_id { 0 };
    TabModel::ChangeObserverId added_observer_id { 0 };
    u64 revision_seen_after_nested_mutation { 0 };
    first_observer_id = MUST(model.add_change_observer([&](auto const& delta) {
        delivered.append(10 + delta.revision);
        if (delta.revision != 1)
            return;

        model.remove_change_observer(first_observer_id);
        model.remove_change_observer(second_observer_id);
        auto added = model.add_change_observer([&](auto const& next_delta) { delivered.append(30 + next_delta.revision); });
        VERIFY(!added.is_error());
        added_observer_id = added.release_value();
        auto nested = model.insert_tab({ .id = 2, .window_id = 1 });
        VERIFY(!nested.is_error());
        revision_seen_after_nested_mutation = model.revision();
    }));
    second_observer_id = MUST(model.add_change_observer([&](auto const& delta) { delivered.append(20 + delta.revision); }));

    MUST(model.insert_tab({ .id = 1, .window_id = 1 }));
    EXPECT_EQ(model.revision(), 2u);
    EXPECT_EQ(revision_seen_after_nested_mutation, 2u);
    EXPECT_EQ(added_observer_id > second_observer_id, true);
    EXPECT_EQ(delivered, (Vector<u64> { 101, 11, 102, 32 }));
}

TEST_CASE(primary_callback_can_replace_itself_during_reentrant_delivery)
{
    TabModel model;
    Vector<u64> delivered;
    model.set_change_callback([&](auto const& delta) {
        delivered.append(10 + delta.revision);
        if (delta.revision != 1)
            return;
        model.set_change_callback([&](auto const& next_delta) { delivered.append(20 + next_delta.revision); });
        auto nested = model.insert_tab({ .id = 2, .window_id = 1 });
        VERIFY(!nested.is_error());
    });
    MUST(model.insert_tab({ .id = 1, .window_id = 1 }));
    EXPECT_EQ(delivered, (Vector<u64> { 11, 22 }));
}
