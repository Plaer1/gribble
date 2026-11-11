/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/HashMap.h>
#include <AK/Format.h>
#include <AK/Time.h>
#include <UI/Qt/BookmarkStackImport.h>
#include <LibWebView/TabModelSnapshot.h>

#include <stdlib.h>

namespace Ladybird {

using namespace WebView;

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

static ErrorOr<TabModelSnapshot> append_typed_tree_to_snapshot(TabModelSnapshot snapshot, Vector<Variant<TabModelStack, TabModelRecord>> tree)
{
    if (tree.is_empty() || !tree[0].has<TabModelStack>() || tree[0].get<TabModelStack>().parent_stack.has_value())
        return Error::from_string_literal("Invalid appended tab model tree");

    HashMap<i64, size_t> stack_indexes;
    for (size_t index = 0; index < snapshot.stacks.size(); ++index)
        stack_indexes.set(snapshot.stacks[index].stack.id.value, index);

    for (auto& item : tree) {
        if (item.has<TabModelStack>()) {
            auto stack = move(item.get<TabModelStack>());
            if (stack.id.value <= 0 || stack.window_id != snapshot.window_id || stack_indexes.contains(stack.id.value))
                return Error::from_string_literal("Invalid appended stack record");
            if (stack.parent_stack.has_value()) {
                auto parent = stack_indexes.find(stack.parent_stack->value);
                if (parent == stack_indexes.end())
                    return Error::from_string_literal("Appended stack parent is missing");
                snapshot.stacks[parent->value].children.append(ModelItemId::stack(stack.id));
            } else {
                snapshot.root_children.append(ModelItemId::stack(stack.id));
            }
            auto index = snapshot.stacks.size();
            snapshot.stacks.append({ .stack = move(stack), .children = {} });
            stack_indexes.set(snapshot.stacks.last().stack.id.value, index);
            continue;
        }

        auto record = move(item.get<TabModelRecord>());
        if (record.id <= 0 || record.window_id != snapshot.window_id || !record.parent_stack.has_value())
            return Error::from_string_literal("Invalid appended tab record");
        auto parent = stack_indexes.find(record.parent_stack->value);
        if (parent == stack_indexes.end())
            return Error::from_string_literal("Appended tab parent is missing");
        snapshot.stacks[parent->value].children.append(ModelItemId::tab(record.id));
        snapshot.tabs.append({ .record = move(record) });
    }

    // TabModelSnapshot::capture emits direct root tabs first, then visits root stacks in reverse order;
    // within each stack it appends direct tabs and visits child stacks in reverse order. Reproduce that
    // stable representation using indexes so the typed path does not depend on temporary model restore.
    HashMap<i64, size_t> tab_indexes;
    for (size_t index = 0; index < snapshot.tabs.size(); ++index)
        tab_indexes.set(snapshot.tabs[index].record.id, index);

    Vector<size_t> tab_order;
    Vector<size_t> stack_order;
    Vector<StackId> pending_stacks;
    for (auto child : snapshot.root_children) {
        if (child.kind == ModelItemId::Kind::Tab) {
            auto tab = tab_indexes.find(child.value);
            if (tab == tab_indexes.end())
                return Error::from_string_literal("Snapshot root tab is missing");
            tab_order.append(tab->value);
        } else if (child.kind == ModelItemId::Kind::Stack) {
            pending_stacks.append({ child.value });
        } else {
            return Error::from_string_literal("Invalid snapshot root item");
        }
    }
    while (!pending_stacks.is_empty()) {
        auto stack_id = pending_stacks.take_last();
        auto stack_index = stack_indexes.find(stack_id.value);
        if (stack_index == stack_indexes.end())
            return Error::from_string_literal("Snapshot stack is missing");
        stack_order.append(stack_index->value);
        for (auto child : snapshot.stacks[stack_index->value].children) {
            if (child.kind == ModelItemId::Kind::Tab) {
                auto tab = tab_indexes.find(child.value);
                if (tab == tab_indexes.end())
                    return Error::from_string_literal("Snapshot stack tab is missing");
                tab_order.append(tab->value);
            } else if (child.kind == ModelItemId::Kind::Stack) {
                pending_stacks.append({ child.value });
            } else {
                return Error::from_string_literal("Invalid snapshot stack item");
            }
        }
    }
    if (tab_order.size() != snapshot.tabs.size() || stack_order.size() != snapshot.stacks.size())
        return Error::from_string_literal("Snapshot tree does not cover all records");

    auto unordered_tabs = move(snapshot.tabs);
    snapshot.tabs.ensure_capacity(unordered_tabs.size());
    for (auto index : tab_order)
        snapshot.tabs.append(move(unordered_tabs[index]));
    auto unordered_stacks = move(snapshot.stacks);
    snapshot.stacks.ensure_capacity(unordered_stacks.size());
    for (auto index : stack_order)
        snapshot.stacks.append(move(unordered_stacks[index]));
    return snapshot;
}

ErrorOr<BookmarkStackImport::Result> BookmarkStackImport::import_folder(TabModel& model, SessionStore& store, SessionWindowId window_id, BookmarkItem::Folder const& folder, BookmarkStackPlan::OpenMode open_mode, Function<bool()> should_cancel)
{
    if (window_id <= 0)
        return invalid_import();
    auto* profile_environment = getenv("LADYBIRD_BOOKMARK_SCALE_PROFILE");
    auto profile_phases = profile_environment && profile_environment[0] == '1' && profile_environment[1] == '\0';
    auto plan_started_at = profile_phases ? MonotonicTime::now() : MonotonicTime {};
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
    auto plan_build_us = profile_phases ? (MonotonicTime::now() - plan_started_at).to_microseconds() : 0;
    TRY(check_cancel_and_revision());
    if (plan.nodes.is_empty() || plan.nodes[0].kind != BookmarkStackPlan::Node::Kind::Folder)
        return invalid_import();

    auto preparation_started_at = profile_phases ? MonotonicTime::now() : MonotonicTime {};
    // Defer whole-snapshot validation until SessionStore calls encode() on the proposed
    // snapshot inside its transaction, before it writes rows or publishes the snapshot.
    auto initial_snapshot = TRY(TabModelSnapshot::capture_for_import(model, window_id));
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
    auto snapshot_and_ids_urls_us = profile_phases ? (MonotonicTime::now() - preparation_started_at).to_microseconds() : 0;

    auto typed_append_started_at = profile_phases ? MonotonicTime::now() : MonotonicTime {};
    i64 typed_callback_us = 0;
    i64 callback_tree_snapshot_us = 0;
    auto ids = TRY(store.append_tabs_with_typed_stack_snapshot(window_id, move(urls), [&](ReadonlySpan<SessionTabId> new_tab_ids, ReadonlySpan<LogicalTabIdentity> new_tab_identities, ReadonlySpan<SessionTabId> existing_tab_ids, ReadonlySpan<LogicalTabIdentity> existing_tab_identities, Optional<StringView> previous_snapshot) -> ErrorOr<String> {
        auto callback_started_at = profile_phases ? MonotonicTime::now() : MonotonicTime {};
        TRY(check_cancel_and_revision());
        if (existing_tab_ids.size() != existing_tab_identities.size() || new_tab_ids.size() != new_tab_identities.size())
            return invalid_import();

        Vector<LogicalTabIdentity> all_identities;
        all_identities.ensure_capacity(existing_tab_identities.size() + new_tab_identities.size());
        for (auto const& identity : existing_tab_identities)
            all_identities.append(identity);
        for (auto const& identity : new_tab_identities) {
            if (!identity.is_valid())
                return invalid_import();
            all_identities.append(identity);
        }

        auto current_topology = TRY(TabModelStackSnapshot::from_snapshot(initial_snapshot, existing_tab_identities));
        auto current_topology_serialized = TRY(current_topology.encode());
        if (previous_snapshot.has_value()) {
            auto persisted_topology = TRY(TabModelStackSnapshot::decode(previous_snapshot.value()));
            auto canonical_persisted_topology = TRY(persisted_topology.encode());
            if (canonical_persisted_topology != current_topology_serialized)
                return Error::from_string_literal("Current tab topology differs from the saved session topology; synchronize it before importing bookmarks");
        }
        for (auto tab_id : new_tab_ids) {
            if (model.tab(tab_id))
                return allocated_id_collision();
        }
        for (auto stack_id : stack_ids) {
            if (stack_id.value > 0 && model.stack(stack_id))
                return allocated_id_collision();
        }

        auto callback_assembly_started_at = profile_phases ? MonotonicTime::now() : MonotonicTime {};
        auto candidate_tree = TRY(make_import_tree(plan, window_id, stack_ids, new_tab_ids));
        auto proposed_snapshot = TRY(append_typed_tree_to_snapshot(initial_snapshot, move(candidate_tree)));
        if (profile_phases)
            callback_tree_snapshot_us = (MonotonicTime::now() - callback_assembly_started_at).to_microseconds();
        TRY(check_cancel_and_revision());
        for (auto tab_id : new_tab_ids) {
            if (model.tab(tab_id))
                return allocated_id_collision();
        }
        for (auto stack_id : stack_ids) {
            if (stack_id.value > 0 && model.stack(stack_id))
                return allocated_id_collision();
        }
        if (profile_phases)
            typed_callback_us = (MonotonicTime::now() - callback_started_at).to_microseconds();
        auto proposed_topology = TRY(TabModelStackSnapshot::from_snapshot(proposed_snapshot, all_identities));
        return proposed_topology.encode();
    }));
    auto typed_append_us = profile_phases ? (MonotonicTime::now() - typed_append_started_at).to_microseconds() : 0;

    // The callback's reentrancy guard only protects SessionStore. Cancellation callbacks are checked for model
    // mutations before the database commit; no event loop is yielded between commit and publication.
    VERIFY(model.revision() == initial_revision);
    auto publication_started_at = profile_phases ? MonotonicTime::now() : MonotonicTime {};
    auto published_tree = MUST(make_import_tree(plan, window_id, stack_ids, ids));
    MUST(model.insert_tree(move(published_tree)));
    auto publication_us = profile_phases ? (MonotonicTime::now() - publication_started_at).to_microseconds() : 0;

    Result result {
        .root_stack_id = stack_ids[0],
        .created_tab_ids = move(ids),
        .skipped_invalid_urls = plan.skipped_invalid_urls,
        .diagnostics = move(plan.diagnostics),
    };
    if (requested_activation_leaf_ordinal.has_value())
        result.activation_candidate = result.created_tab_ids[*requested_activation_leaf_ordinal];
    if (profile_phases) {
        outln(stderr, "bookmark import phases (microseconds): plan={} snapshot+ids+urls={} typed_append={} typed_callback={} callback_tree+snapshot={} postcommit_publication={}",
            plan_build_us, snapshot_and_ids_urls_us, typed_append_us, typed_callback_us, callback_tree_snapshot_us, publication_us);
    }
    return result;
}

}
