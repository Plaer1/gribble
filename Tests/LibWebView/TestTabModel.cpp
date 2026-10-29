/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibTest/TestCase.h>
#include <LibURL/Parser.h>
#include <LibWebView/BrowsingSession.h>
#include <LibWebView/TabModel.h>

using namespace WebView;

static URL::URL url(StringView value)
{
    auto parsed = URL::Parser::basic_parse(value);
    VERIFY(parsed.has_value());
    return parsed.release_value();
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

TEST_CASE(browsing_sessions_own_independent_models_and_registries)
{
    auto ordinary = BrowsingSession::create(IsPrivate::No);
    auto private_session = BrowsingSession::create(IsPrivate::Yes);
    EXPECT_EQ(ordinary->is_private(), IsPrivate::No);
    EXPECT_EQ(private_session->is_private(), IsPrivate::Yes);
    EXPECT(&ordinary->tab_model() != &private_session->tab_model());
    EXPECT(&ordinary->tab_host_registry() != &private_session->tab_host_registry());

    MUST(ordinary->tab_model().insert_tab({ .id = 1, .window_id = 1 }));
    EXPECT_EQ(ordinary->tab_model().tab_count(), 1u);
    EXPECT_EQ(private_session->tab_model().tab_count(), 0u);
}
