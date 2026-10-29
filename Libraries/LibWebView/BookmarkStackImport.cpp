/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/HashMap.h>
#include <LibWebView/BookmarkStackImport.h>
#include <LibWebView/TabModelSnapshot.h>

namespace WebView {

static Error import_cancelled()
{
    return Error::from_string_literal("Bookmark folder import was cancelled");
}

static Error cancellation_callback_mutated_model()
{
    return Error::from_string_literal("Bookmark import cancellation callback mutated the tab model");
}

static Error allocated_id_collision()
{
    return Error::from_string_literal("Bookmark import allocated an ID already present in the tab model");
}

static Error invalid_import()
{
    return Error::from_string_literal("Unable to prepare bookmark folder import");
}

static bool item_order_matches(Vector<ModelItemId> const& first, Vector<ModelItemId> const& second)
{
    if (first.size() != second.size())
        return false;
    for (size_t i = 0; i < first.size(); ++i) {
        if (first[i] != second[i])
            return false;
    }
    return true;
}

static bool topology_matches(TabModelSnapshot const& first, TabModelSnapshot const& second)
{
    if (first.window_id != second.window_id || !item_order_matches(first.root_children, second.root_children)
        || first.tabs.size() != second.tabs.size() || first.stacks.size() != second.stacks.size())
        return false;

    HashMap<SessionTabId, Optional<StackId>> first_tab_parents;
    for (auto const& row : first.tabs)
        first_tab_parents.set(row.record.id, row.record.parent_stack);
    for (auto const& row : second.tabs) {
        auto it = first_tab_parents.find(row.record.id);
        if (it == first_tab_parents.end() || it->value != row.record.parent_stack)
            return false;
    }

    HashMap<i64, TabModelSnapshotStack const*> first_stacks;
    for (auto const& row : first.stacks)
        first_stacks.set(row.stack.id.value, &row);
    for (auto const& row : second.stacks) {
        auto it = first_stacks.find(row.stack.id.value);
        if (it == first_stacks.end() || it->value->stack.parent_stack != row.stack.parent_stack
            || !item_order_matches(it->value->children, row.children))
            return false;
    }
    return true;
}

static ErrorOr<Vector<Variant<TabModelStack, TabModelRecord>>> make_import_tree(
    BookmarkStackPlan::Plan const& plan,
    SessionWindowId window_id,
    Vector<StackId> const& stack_ids,
    ReadonlySpan<SessionTabId> tab_ids)
{
    Vector<Variant<TabModelStack, TabModelRecord>> items;
    items.ensure_capacity(plan.nodes.size());
    size_t tab_index = 0;

    for (size_t node_index = 0; node_index < plan.nodes.size(); ++node_index) {
        auto const& node = plan.nodes[node_index];
        Optional<StackId> parent_stack;
        if (node.parent_index.has_value()) {
            if (*node.parent_index >= node_index || stack_ids[*node.parent_index].value <= 0)
                return invalid_import();
            parent_stack = stack_ids[*node.parent_index];
        }

        if (node.kind == BookmarkStackPlan::Node::Kind::Folder) {
            auto stack_id = stack_ids[node_index];
            if (stack_id.value <= 0)
                return invalid_import();
            items.append(TabModelStack {
                .id = stack_id,
                .window_id = window_id,
                .parent_stack = parent_stack,
                .name = node.title,
            });
            continue;
        }

        if (tab_index >= tab_ids.size() || !parent_stack.has_value())
            return invalid_import();
        items.append(TabModelRecord {
            .id = tab_ids[tab_index++],
            .window_id = window_id,
            .parent_stack = parent_stack,
            .title = node.title,
            .url = node.url,
            .lifecycle = TabLifecycle::Dormant,
            .generation = 0,
        });
    }

    if (tab_index != tab_ids.size())
        return invalid_import();
    return items;
}

static ErrorOr<Vector<StackId>> allocate_stack_ids(TabModel const& model, BookmarkStackPlan::Plan const& plan)
{
    Vector<StackId> ids;
    ids.ensure_capacity(plan.nodes.size());
    for (size_t i = 0; i < plan.nodes.size(); ++i)
        ids.append({});

    i64 candidate = 1;
    for (size_t i = 0; i < plan.nodes.size(); ++i) {
        if (plan.nodes[i].kind != BookmarkStackPlan::Node::Kind::Folder)
            continue;
        while (model.stack({ candidate })) {
            if (candidate == NumericLimits<i64>::max())
                return Error::from_string_literal("Bookmark folder import exhausted stack identifiers");
            ++candidate;
        }
        ids[i] = StackId { candidate };
        if (candidate == NumericLimits<i64>::max()) {
            for (size_t next = i + 1; next < plan.nodes.size(); ++next) {
                if (plan.nodes[next].kind == BookmarkStackPlan::Node::Kind::Folder)
                    return Error::from_string_literal("Bookmark folder import exhausted stack identifiers");
            }
            break;
        }
        ++candidate;
    }
    return ids;
}

ErrorOr<BookmarkStackImport::Result> BookmarkStackImport::import_folder(TabModel& model, SessionStore& store, SessionWindowId window_id, BookmarkItem::Folder const& folder, BookmarkStackPlan::OpenMode open_mode, Function<bool()> should_cancel)
{
    if (window_id <= 0)
        return invalid_import();
    auto initial_revision = model.revision();
    bool cancellation_requested = false;
    bool cancellation_callback_changed_model = false;
    auto poll_cancel = [&] {
        if (cancellation_requested || cancellation_callback_changed_model)
            return true;
        if (should_cancel && should_cancel())
            cancellation_requested = true;
        cancellation_callback_changed_model = model.revision() != initial_revision;
        return cancellation_requested || cancellation_callback_changed_model;
    };
    auto check_cancel_and_revision = [&]() -> ErrorOr<void> {
        (void)poll_cancel();
        if (cancellation_callback_changed_model)
            return cancellation_callback_mutated_model();
        if (cancellation_requested)
            return import_cancelled();
        if (model.revision() != initial_revision)
            return Error::from_string_literal("Tab model changed during bookmark import preparation");
        return {};
    };

    auto plan_result = BookmarkStackPlan::build(folder, open_mode, [&] { return poll_cancel(); });
    if (cancellation_callback_changed_model)
        return cancellation_callback_mutated_model();
    if (plan_result.is_error())
        return plan_result.release_error();
    auto plan = plan_result.release_value();
    TRY(check_cancel_and_revision());
    if (plan.nodes.is_empty() || plan.nodes[0].kind != BookmarkStackPlan::Node::Kind::Folder)
        return invalid_import();

    auto initial_snapshot = TRY(TabModelSnapshot::capture(model, window_id));
    auto persisted_snapshot = TRY(store.load_tab_model_snapshot(window_id));
    if (persisted_snapshot.has_value()) {
        auto decoded = TRY(TabModelSnapshot::decode(persisted_snapshot->bytes_as_string_view()));
        if (!topology_matches(decoded, initial_snapshot))
            return Error::from_string_literal("Current tab topology differs from the saved session topology; synchronize it before importing bookmarks");
    }
    auto stack_ids = TRY(allocate_stack_ids(model, plan));
    Vector<URL::URL> urls;
    size_t activation_leaf_ordinal = 0;
    Optional<size_t> requested_activation_leaf_ordinal;
    for (size_t i = 0; i < plan.nodes.size(); ++i) {
        if (plan.nodes[i].kind != BookmarkStackPlan::Node::Kind::Bookmark)
            continue;
        if (plan.activation_candidate == i)
            requested_activation_leaf_ordinal = activation_leaf_ordinal;
        ++activation_leaf_ordinal;
        urls.append(plan.nodes[i].url);
    }

    auto ids = TRY(store.append_tabs_with_model_snapshot(window_id, move(urls), [&](ReadonlySpan<SessionTabId> new_tab_ids) -> ErrorOr<String> {
        TRY(check_cancel_and_revision());
        for (auto tab_id : new_tab_ids) {
            if (model.tab(tab_id))
                return allocated_id_collision();
        }
        for (auto stack_id : stack_ids) {
            if (stack_id.value > 0 && model.stack(stack_id))
                return allocated_id_collision();
        }

        auto candidate = TRY(initial_snapshot.restore());
        auto candidate_tree = TRY(make_import_tree(plan, window_id, stack_ids, new_tab_ids));
        TRY(candidate.insert_tree(move(candidate_tree)));
        auto proposed_snapshot = TRY(TabModelSnapshot::capture(candidate, window_id));

        // Snapshot restore deliberately demotes runtime hosts to Dormant. Preserve their current model metadata in
        // this persistence proposal; the temporary candidate is only for validating the atomic insertion.
        HashMap<SessionTabId, TabModelRecord const*> existing_records;
        for (auto const& row : initial_snapshot.tabs)
            existing_records.set(row.record.id, &row.record);
        for (auto& row : proposed_snapshot.tabs) {
            auto existing = existing_records.find(row.record.id);
            if (existing != existing_records.end())
                row.record = *existing->value;
        }
        TRY(check_cancel_and_revision());
        for (auto tab_id : new_tab_ids) {
            if (model.tab(tab_id))
                return allocated_id_collision();
        }
        for (auto stack_id : stack_ids) {
            if (stack_id.value > 0 && model.stack(stack_id))
                return allocated_id_collision();
        }
        return proposed_snapshot.encode();
    }));

    // The callback's reentrancy guard only protects SessionStore. Cancellation callbacks are checked for model
    // mutations before the database commit; no event loop is yielded between commit and publication.
    VERIFY(model.revision() == initial_revision);
    auto published_tree = MUST(make_import_tree(plan, window_id, stack_ids, ids));
    MUST(model.insert_tree(move(published_tree)));

    Result result {
        .root_stack_id = stack_ids[0],
        .created_tab_ids = move(ids),
        .skipped_invalid_urls = plan.skipped_invalid_urls,
        .diagnostics = move(plan.diagnostics),
    };
    if (requested_activation_leaf_ordinal.has_value())
        result.activation_candidate = result.created_tab_ids[*requested_activation_leaf_ordinal];
    return result;
}

}
