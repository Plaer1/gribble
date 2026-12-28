/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/NumericLimits.h>
#include <LibWebView/TabModel.h>

namespace WebView {

Error TabModel::invalid_input()
{
    return Error::from_string_literal("Invalid tab model operation");
}

void TabModel::set_change_callback(ChangeCallback callback)
{
    if (callback)
        m_on_change = adopt_ref(*new ChangeObserverEntry(move(callback)));
    else
        m_on_change.clear();
}

ErrorOr<TabModel::ChangeObserverId> TabModel::add_change_observer(ChangeCallback callback)
{
    if (!callback || m_next_change_observer_id == 0)
        return Error::from_string_literal("Invalid tab model observer");

    auto observer_id = m_next_change_observer_id;
    if (m_next_change_observer_id == NumericLimits<ChangeObserverId>::max())
        m_next_change_observer_id = 0;
    else
        ++m_next_change_observer_id;

    m_change_observers.set(observer_id, adopt_ref(*new ChangeObserverEntry(move(callback))));
    m_change_observer_order.append(observer_id);
    return observer_id;
}

void TabModel::remove_change_observer(ChangeObserverId observer_id)
{
    if (!m_change_observers.contains(observer_id))
        return;
    m_change_observers.remove(observer_id);
    m_change_observer_order.remove_first_matching([&](auto current_id) { return current_id == observer_id; });
}

bool TabModel::parent_is_valid(SessionWindowId window, Optional<StackId> parent, Optional<StackId> ignored) const
{
    if (window <= 0)
        return false;
    if (!parent.has_value())
        return true;
    auto* target = stack(parent.value());
    return target && target->window_id == window && (!ignored.has_value() || target->id != ignored.value());
}

bool TabModel::is_descendant_stack(StackId candidate, StackId ancestor) const
{
    auto* current = stack(candidate);
    while (current && current->parent_stack.has_value()) {
        if (current->parent_stack.value() == ancestor)
            return true;
        current = stack(current->parent_stack.value());
    }
    return false;
}

Vector<StackId> TabModel::ancestors(Optional<StackId> parent) const
{
    Vector<StackId> result;
    while (parent.has_value()) {
        result.append(parent.value());
        auto* item = stack(parent.value());
        if (!item)
            break;
        parent = item->parent_stack;
    }
    return result;
}

Vector<ModelItemId>& TabModel::mutable_children(SessionWindowId window, Optional<StackId> parent)
{
    if (parent.has_value()) {
        auto it = m_children_by_stack.find(parent.value().value);
        VERIFY(it != m_children_by_stack.end());
        return it->value;
    }
    auto it = m_windows.find(window);
    if (it == m_windows.end()) {
        m_windows.set(window, Vector<ModelItemId> {});
        it = m_windows.find(window);
    }
    return it->value;
}

void TabModel::adjust_ancestor_counts(Optional<StackId> parent, i64 delta)
{
    while (parent.has_value()) {
        auto it = m_stacks.find(parent.value().value);
        VERIFY(it != m_stacks.end());
        if (delta < 0)
            it->value.descendant_count -= static_cast<size_t>(-delta);
        else
            it->value.descendant_count += static_cast<size_t>(delta);
        parent = it->value.parent_stack;
    }
}

void TabModel::set_subtree_window(ModelItemId item, SessionWindowId window)
{
    if (item.kind == ModelItemId::Kind::Tab) {
        m_tabs.find(item.value)->value.window_id = window;
        return;
    }
    auto stack_it = m_stacks.find(item.value);
    stack_it->value.window_id = window;
    for (auto child : m_children_by_stack.find(item.value)->value)
        set_subtree_window(child, window);
}

void TabModel::repair_last_active(SessionTabId id)
{
    auto* moved_tab = tab(id);
    Function<Optional<SessionTabId>(StackId)> first_leaf = [&](StackId stack_id) -> Optional<SessionTabId> {
        auto children_it = m_children_by_stack.find(stack_id.value);
        if (children_it == m_children_by_stack.end())
            return {};
        for (auto child : children_it->value) {
            if (child.kind == ModelItemId::Kind::Tab)
                return child.value;
            auto nested_leaf = first_leaf({ child.value });
            if (nested_leaf.has_value())
                return nested_leaf;
        }
        return {};
    };
    for (auto& entry : m_stacks) {
        auto& item = entry.value;
        if (item.last_active_tab != id)
            continue;
        bool remains_descendant = false;
        Optional<StackId> parent;
        if (moved_tab)
            parent = moved_tab->parent_stack;
        while (parent.has_value()) {
            if (parent.value() == item.id) {
                remains_descendant = true;
                break;
            }
            auto parent_it = m_stacks.find(parent.value().value);
            if (parent_it == m_stacks.end())
                break;
            parent = parent_it->value.parent_stack;
        }
        if (remains_descendant)
            continue;
        item.last_active_tab = first_leaf(item.id);
    }
}

void TabModel::notify_change(TabModelDelta&& delta)
{
    delta.revision = ++m_revision;
    m_pending_deltas.append(move(delta));
    if (m_is_dispatching_changes)
        return;

    m_is_dispatching_changes = true;
    while (m_next_pending_delta_index < m_pending_deltas.size()) {
        auto current_delta = move(m_pending_deltas[m_next_pending_delta_index++]);
        auto observer_ids = m_change_observer_order;

        // Keep the active callback alive if it replaces itself or is cleared while running.
        auto primary_callback = m_on_change;
        if (primary_callback)
            primary_callback->callback(current_delta);

        for (auto observer_id : observer_ids) {
            // An observer removed during this delta is skipped when its turn arrives.
            auto observer_it = m_change_observers.find(observer_id);
            if (observer_it == m_change_observers.end())
                continue;
            auto observer = observer_it->value;
            observer->callback(current_delta);
        }
    }
    m_pending_deltas.clear();
    m_next_pending_delta_index = 0;
    m_is_dispatching_changes = false;
}

ErrorOr<void> TabModel::insert_tab(TabModelRecord record)
{
    Vector<TabModelRecord> records;
    records.append(move(record));
    return insert_tabs(move(records));
}

ErrorOr<void> TabModel::insert_tabs(Vector<TabModelRecord> records)
{
    HashMap<i64, bool> seen;
    for (auto const& record : records) {
        if (record.id <= 0 || m_tabs.contains(record.id) || seen.contains(record.id) || !parent_is_valid(record.window_id, record.parent_stack))
            return invalid_input();
        seen.set(record.id, true);
    }
    TabModelDelta delta;
    HashMap<i64, bool> changed_stacks;
    for (auto& record : records) {
        auto id = record.id;
        auto window = record.window_id;
        auto parent = record.parent_stack;
        m_tabs.set(id, move(record));
        mutable_children(window, parent).append(ModelItemId::tab(id));
        adjust_ancestor_counts(parent, 1);
        for (auto ancestor : ancestors(parent)) {
            if (!changed_stacks.contains(ancestor.value)) {
                changed_stacks.set(ancestor.value, true);
                delta.updated.append(ModelItemId::stack(ancestor));
            }
        }
        delta.inserted.append(ModelItemId::tab(id));
    }
    if (!records.is_empty())
        notify_change(move(delta));
    return {};
}

ErrorOr<void> TabModel::insert_tree(Vector<Variant<TabModelStack, TabModelRecord>> items)
{
    constexpr size_t maximum_batch_size = 100'000;
    constexpr size_t maximum_depth = 64;
    if (items.size() > maximum_batch_size)
        return invalid_input();
    if (items.is_empty())
        return {};

    HashMap<i64, bool> seen_tabs;
    HashMap<i64, bool> seen_stacks;
    HashMap<i64, size_t> batch_stack_depths;
    HashMap<i64, SessionWindowId> batch_stack_windows;

    auto existing_stack_depth = [&](StackId parent) -> Optional<size_t> {
        auto* current = stack(parent);
        if (!current)
            return {};
        size_t depth = 0;
        while (current->parent_stack.has_value()) {
            if (depth >= maximum_depth)
                return {};
            current = stack(current->parent_stack.value());
            if (!current)
                return {};
            ++depth;
        }
        return depth;
    };

    auto parent_info = [&](SessionWindowId window, Optional<StackId> parent) -> Optional<size_t> {
        if (window <= 0)
            return {};
        if (!parent.has_value())
            return 0;
        if (batch_stack_depths.contains(parent->value)) {
            auto window_it = batch_stack_windows.find(parent->value);
            if (window_it == batch_stack_windows.end() || window_it->value != window)
                return {};
            auto depth_it = batch_stack_depths.find(parent->value);
            VERIFY(depth_it != batch_stack_depths.end());
            return depth_it->value;
        }
        auto* existing = stack(parent.value());
        if (!existing || existing->window_id != window)
            return {};
        return existing_stack_depth(parent.value());
    };

    // Preflight in input order. Only already-present stacks or earlier batch stacks may be parents.
    for (auto const& item : items) {
        if (item.has<TabModelStack>()) {
            auto const& record = item.get<TabModelStack>();
            if (record.id.value <= 0 || record.window_id <= 0 || m_stacks.contains(record.id.value) || seen_stacks.contains(record.id.value))
                return invalid_input();
            auto parent_depth = parent_info(record.window_id, record.parent_stack);
            if (!parent_depth.has_value())
                return invalid_input();
            auto item_depth = record.parent_stack.has_value() ? parent_depth.value() + 1 : 0;
            if (item_depth > maximum_depth)
                return invalid_input();
            seen_stacks.set(record.id.value, true);
            batch_stack_depths.set(record.id.value, item_depth);
            batch_stack_windows.set(record.id.value, record.window_id);
            continue;
        }

        auto const& record = item.get<TabModelRecord>();
        auto lifecycle = static_cast<u8>(record.lifecycle);
        if (record.id <= 0 || record.window_id <= 0 || lifecycle > static_cast<u8>(TabLifecycle::Failed)
            || m_tabs.contains(record.id) || seen_tabs.contains(record.id))
            return invalid_input();
        auto parent_depth = parent_info(record.window_id, record.parent_stack);
        if (!parent_depth.has_value())
            return invalid_input();
        auto item_depth = record.parent_stack.has_value() ? parent_depth.value() + 1 : 0;
        if (item_depth > maximum_depth)
            return invalid_input();
        seen_tabs.set(record.id, true);
    }

    TabModelDelta delta;
    HashMap<i64, bool> new_stack_ids;
    HashMap<i64, bool> updated_existing_stacks;
    for (auto& item : items) {
        if (item.has<TabModelStack>()) {
            auto& record = item.get<TabModelStack>();
            auto id = record.id;
            auto window = record.window_id;
            auto parent = record.parent_stack;
            record.descendant_count = 0;
            record.last_active_tab = {};
            m_stacks.set(id.value, move(record));
            m_children_by_stack.set(id.value, {});
            mutable_children(window, parent).append(ModelItemId::stack(id));
            new_stack_ids.set(id.value, true);
            delta.inserted.append(ModelItemId::stack(id));
            continue;
        }

        auto& record = item.get<TabModelRecord>();
        auto id = record.id;
        auto window = record.window_id;
        auto parent = record.parent_stack;
        m_tabs.set(id, move(record));
        mutable_children(window, parent).append(ModelItemId::tab(id));
        adjust_ancestor_counts(parent, 1);
        for (auto ancestor : ancestors(parent)) {
            if (new_stack_ids.contains(ancestor.value) || updated_existing_stacks.contains(ancestor.value))
                continue;
            updated_existing_stacks.set(ancestor.value, true);
            delta.updated.append(ModelItemId::stack(ancestor));
        }
        delta.inserted.append(ModelItemId::tab(id));
    }

    notify_change(move(delta));
    return {};
}

ErrorOr<void> TabModel::create_stack(TabModelStack record)
{
    if (record.id.value <= 0 || m_stacks.contains(record.id.value) || !parent_is_valid(record.window_id, record.parent_stack))
        return invalid_input();
    auto id = record.id;
    auto window = record.window_id;
    auto parent = record.parent_stack;
    record.descendant_count = 0;
    record.last_active_tab = {};
    m_stacks.set(id.value, move(record));
    m_children_by_stack.set(id.value, Vector<ModelItemId> {});
    mutable_children(window, parent).append(ModelItemId::stack(id));
    TabModelDelta delta;
    delta.inserted.append(ModelItemId::stack(id));
    notify_change(move(delta));
    return {};
}

ErrorOr<void> TabModel::create_stack_with_tabs(TabModelStack record, Vector<SessionTabId> ordered_tab_ids)
{
    if (record.id.value <= 0 || m_stacks.contains(record.id.value) || record.window_id <= 0
        || ordered_tab_ids.size() < 2 || ordered_tab_ids.size() > 100'000
        || !parent_is_valid(record.window_id, record.parent_stack))
        return invalid_input();

    HashMap<SessionTabId, bool> selected;
    for (auto id : ordered_tab_ids) {
        auto* tab_record = tab(id);
        if (id <= 0 || !tab_record || tab_record->window_id != record.window_id || tab_record->parent_stack != record.parent_stack
            || tab_record->pinned || selected.contains(id))
            return invalid_input();
        selected.set(id, true);
    }

    auto siblings = children(record.window_id, record.parent_stack);
    Optional<size_t> insertion_index;
    size_t found_selected_count = 0;
    for (size_t index = 0; index < siblings.size(); ++index) {
        auto item = siblings[index];
        if (item.kind != ModelItemId::Kind::Tab || !selected.contains(item.value))
            continue;
        insertion_index = insertion_index.has_value() ? min(insertion_index.value(), index) : index;
        ++found_selected_count;
    }
    if (!insertion_index.has_value() || found_selected_count != ordered_tab_ids.size())
        return invalid_input();

    // Construct the exact new sibling order before changing any model state. The stack occupies
    // the first selected row; unselected siblings retain their relative order.
    Vector<ModelItemId> reordered_siblings;
    reordered_siblings.ensure_capacity(siblings.size() - ordered_tab_ids.size() + 1);
    bool inserted_stack = false;
    for (auto item : siblings) {
        if (item.kind == ModelItemId::Kind::Tab && selected.contains(item.value)) {
            if (!inserted_stack) {
                reordered_siblings.append(ModelItemId::stack(record.id));
                inserted_stack = true;
            }
            continue;
        }
        reordered_siblings.append(item);
    }
    if (!inserted_stack)
        return invalid_input();

    record.descendant_count = ordered_tab_ids.size();
    record.last_active_tab = {};
    auto active = m_active_tabs.get(record.window_id);
    if (active.has_value() && selected.contains(active.value()))
        record.last_active_tab = active.value();
    auto stack_id = record.id;
    m_stacks.set(stack_id.value, move(record));
    m_children_by_stack.set(stack_id.value, Vector<ModelItemId> {});
    auto& stack_children = mutable_children(m_stacks.find(stack_id.value)->value.window_id, stack_id);
    stack_children.ensure_capacity(ordered_tab_ids.size());
    for (auto id : ordered_tab_ids) {
        m_tabs.find(id)->value.parent_stack = stack_id;
        stack_children.append(ModelItemId::tab(id));
    }
    mutable_children(m_stacks.find(stack_id.value)->value.window_id, m_stacks.find(stack_id.value)->value.parent_stack) = move(reordered_siblings);

    TabModelDelta delta;
    delta.inserted.append(ModelItemId::stack(stack_id));
    for (auto id : ordered_tab_ids)
        delta.moved.append(ModelItemId::tab(id));
    notify_change(move(delta));
    return {};
}

ErrorOr<void> TabModel::create_stack_with_dragged_tab(TabModelStack record, SessionTabId target_tab_id, Vector<SessionTabId> dragged_tab_ids)
{
    if (record.id.value <= 0 || m_stacks.contains(record.id.value) || record.window_id <= 0 || target_tab_id <= 0 || dragged_tab_ids.is_empty())
        return invalid_input();

    for (size_t i = 0; i < dragged_tab_ids.size(); ++i) {
        auto dragged_tab_id = dragged_tab_ids[i];
        if (dragged_tab_id <= 0 || dragged_tab_id == target_tab_id)
            return invalid_input();
        for (size_t j = 0; j < i; ++j) {
            if (dragged_tab_ids[j] == dragged_tab_id)
                return invalid_input();
        }
    }

    auto* target = tab(target_tab_id);
    if (!target || target->window_id != record.window_id || target->pinned || target->parent_stack != record.parent_stack || !parent_is_valid(record.window_id, record.parent_stack))
        return invalid_input();
    for (auto dragged_tab_id : dragged_tab_ids) {
        auto* dragged = tab(dragged_tab_id);
        if (!dragged || dragged->window_id != record.window_id || dragged->pinned)
            return invalid_input();
    }

    size_t stack_depth = 1;
    auto ancestor = record.parent_stack;
    while (ancestor.has_value()) {
        auto const* parent = stack(ancestor.value());
        if (!parent || parent->window_id != record.window_id || ++stack_depth > 64)
            return invalid_input();
        ancestor = parent->parent_stack;
    }

    auto is_dragged = [&](i64 item_value) {
        return dragged_tab_ids.contains_slow(item_value);
    };

    auto target_parent = target->parent_stack;
    auto target_siblings = children(record.window_id, target_parent);
    if (!target_siblings.find_first_index(ModelItemId::tab(target_tab_id)).has_value())
        return invalid_input();

    // Each dragged tab must actually sit in the row its record names.
    for (auto dragged_tab_id : dragged_tab_ids) {
        auto dragged_row = children(record.window_id, tab(dragged_tab_id)->parent_stack);
        if (!dragged_row.contains_slow(ModelItemId::tab(dragged_tab_id)))
            return invalid_input();
    }

    // The new stack takes the target's row; every dragged tab is dropped from its own old row,
    // whether or not that row is the target's.
    Vector<ModelItemId> new_target_siblings;
    new_target_siblings.ensure_capacity(target_siblings.size());
    bool inserted_stack = false;
    for (auto item : target_siblings) {
        if (item == ModelItemId::tab(target_tab_id)) {
            new_target_siblings.append(ModelItemId::stack(record.id));
            inserted_stack = true;
        } else if (item.kind == ModelItemId::Kind::Tab && is_dragged(item.value)) {
            continue;
        } else {
            new_target_siblings.append(item);
        }
    }
    if (!inserted_stack)
        return invalid_input();

    struct RowRewrite {
        Optional<StackId> parent;
        Vector<ModelItemId> siblings;
    };
    Vector<Optional<StackId>> dragged_rows;
    for (auto dragged_tab_id : dragged_tab_ids) {
        auto row = tab(dragged_tab_id)->parent_stack;
        if (row == target_parent || dragged_rows.contains_slow(row))
            continue;
        dragged_rows.append(row);
    }
    Vector<RowRewrite> other_row_rewrites;
    for (auto const& row : dragged_rows) {
        auto old_siblings = children(record.window_id, row);
        RowRewrite rewrite;
        rewrite.parent = row;
        rewrite.siblings.ensure_capacity(old_siblings.size());
        for (auto item : old_siblings) {
            if (item.kind == ModelItemId::Kind::Tab && is_dragged(item.value))
                continue;
            rewrite.siblings.append(item);
        }
        other_row_rewrites.append(move(rewrite));
    }

    // Preflight cached descendant arithmetic before changing any sibling vector.
    HashMap<i64, i64> count_deltas;
    auto add_ancestor_delta = [&](Optional<StackId> parent, i64 delta) -> bool {
        while (parent.has_value()) {
            auto const* ancestor_stack = stack(parent.value());
            if (!ancestor_stack || ancestor_stack->window_id != record.window_id)
                return false;
            auto existing_delta = count_deltas.get(parent.value().value).value_or(0);
            if ((delta > 0 && existing_delta == NumericLimits<i64>::max()) || (delta < 0 && existing_delta == NumericLimits<i64>::min()))
                return false;
            count_deltas.set(parent.value().value, existing_delta + delta);
            parent = ancestor_stack->parent_stack;
        }
        return true;
    };
    for (auto dragged_tab_id : dragged_tab_ids) {
        auto dragged_parent = tab(dragged_tab_id)->parent_stack;
        if (!add_ancestor_delta(dragged_parent, -1) || !add_ancestor_delta(target_parent, 1))
            return invalid_input();
    }
    for (auto const& entry : count_deltas) {
        auto const* ancestor_stack = stack({ entry.key });
        if (!ancestor_stack || (entry.value < 0 && ancestor_stack->descendant_count < static_cast<size_t>(-entry.value))
            || (entry.value > 0 && ancestor_stack->descendant_count > NumericLimits<size_t>::max() - static_cast<size_t>(entry.value)))
            return invalid_input();
    }

    Vector<StackId> affected_ancestors;
    for (auto const& entry : count_deltas)
        affected_ancestors.append({ entry.key });
    HashMap<i64, Optional<SessionTabId>> previous_last_active;
    for (auto id : affected_ancestors) {
        auto const* ancestor_stack = stack(id);
        previous_last_active.set(id.value, ancestor_stack->last_active_tab);
    }

    record.descendant_count = 1 + dragged_tab_ids.size();
    record.last_active_tab = {};
    auto active = m_active_tabs.get(record.window_id);
    if (active.has_value() && (active.value() == target_tab_id || is_dragged(active.value())))
        record.last_active_tab = active.value();
    auto new_stack_id = record.id;

    Vector<ModelItemId> new_stack_children;
    new_stack_children.ensure_capacity(1 + dragged_tab_ids.size());
    new_stack_children.append(ModelItemId::tab(target_tab_id));
    for (auto dragged_tab_id : dragged_tab_ids)
        new_stack_children.append(ModelItemId::tab(dragged_tab_id));

    // No validation remains after this point. Publish the rewritten sibling vectors and metadata together.
    mutable_children(record.window_id, target_parent) = move(new_target_siblings);
    for (auto& rewrite : other_row_rewrites)
        mutable_children(record.window_id, rewrite.parent) = move(rewrite.siblings);
    m_stacks.set(new_stack_id.value, move(record));
    m_children_by_stack.set(new_stack_id.value, move(new_stack_children));
    m_tabs.find(target_tab_id)->value.parent_stack = new_stack_id;
    for (auto dragged_tab_id : dragged_tab_ids)
        m_tabs.find(dragged_tab_id)->value.parent_stack = new_stack_id;
    for (auto const& entry : count_deltas) {
        auto stack_it = m_stacks.find(entry.key);
        if (entry.value < 0)
            stack_it->value.descendant_count -= static_cast<size_t>(-entry.value);
        else
            stack_it->value.descendant_count += static_cast<size_t>(entry.value);
    }
    for (auto dragged_tab_id : dragged_tab_ids)
        repair_last_active(dragged_tab_id);

    TabModelDelta delta;
    delta.inserted.append(ModelItemId::stack(new_stack_id));
    delta.moved.append(ModelItemId::tab(target_tab_id));
    for (auto dragged_tab_id : dragged_tab_ids)
        delta.moved.append(ModelItemId::tab(dragged_tab_id));
    for (auto const& entry : count_deltas) {
        auto const* ancestor_stack = stack({ entry.key });
        if (entry.value != 0 || ancestor_stack->last_active_tab != previous_last_active.get(entry.key).value())
            delta.updated.append(ModelItemId::stack({ entry.key }));
    }
    notify_change(move(delta));
    return {};
}

ErrorOr<void> TabModel::set_tab_metadata(SessionTabId id, String title, URL::URL url)
{
    auto it = m_tabs.find(id);
    if (it == m_tabs.end())
        return invalid_input();
    if (it->value.title == title && it->value.url == url)
        return {};
    it->value.title = move(title);
    it->value.url = move(url);
    TabModelDelta delta;
    delta.updated.append(ModelItemId::tab(id));
    notify_change(move(delta));
    return {};
}

ErrorOr<void> TabModel::set_display_title_override(SessionTabId id, Optional<String> display_title)
{
    if (display_title.has_value() && display_title->is_empty())
        display_title.clear();
    if (display_title.has_value() && display_title->byte_count() > 1024)
        return invalid_input();
    auto it = m_tabs.find(id);
    if (it == m_tabs.end())
        return invalid_input();
    if (it->value.display_title_override == display_title)
        return {};
    it->value.display_title_override = move(display_title);
    TabModelDelta delta;
    delta.updated.append(ModelItemId::tab(id));
    notify_change(move(delta));
    return {};
}

ErrorOr<void> TabModel::set_muted(SessionTabId id, bool muted)
{
    auto it = m_tabs.find(id);
    if (it == m_tabs.end())
        return invalid_input();
    if (it->value.muted == muted)
        return {};
    it->value.muted = muted;
    TabModelDelta delta;
    delta.updated.append(ModelItemId::tab(id));
    notify_change(move(delta));
    return {};
}

ErrorOr<void> TabModel::set_pinned(SessionTabId id, bool pinned)
{
    auto it = m_tabs.find(id);
    if (it == m_tabs.end())
        return invalid_input();
    if (it->value.pinned == pinned)
        return {};
    it->value.pinned = pinned;
    TabModelDelta delta;
    delta.updated.append(ModelItemId::tab(id));
    notify_change(move(delta));
    return {};
}

bool TabModel::is_pinned(ModelItemId item) const
{
    if (item.kind == ModelItemId::Kind::Tab) {
        auto* record = tab(item.value);
        return record && record->pinned;
    }
    if (item.kind == ModelItemId::Kind::Stack) {
        auto* record = stack({ item.value });
        return record && record->pinned;
    }
    return false;
}

ErrorOr<void> TabModel::set_item_pinned(ModelItemId item, bool pinned, Optional<size_t> position)
{
    SessionWindowId window;
    Optional<StackId> parent;
    bool* pin_flag;
    if (item.kind == ModelItemId::Kind::Tab) {
        auto it = m_tabs.find(item.value);
        if (it == m_tabs.end())
            return invalid_input();
        window = it->value.window_id;
        parent = it->value.parent_stack;
        pin_flag = &it->value.pinned;
    } else if (item.kind == ModelItemId::Kind::Stack) {
        auto it = m_stacks.find(item.value);
        if (it == m_stacks.end())
            return invalid_input();
        window = it->value.window_id;
        parent = it->value.parent_stack;
        pin_flag = &it->value.pinned;
    } else {
        return invalid_input();
    }
    if (*pin_flag == pinned)
        return {};
    if (!parent_is_valid(window, parent))
        return invalid_input();
    auto& siblings = mutable_children(window, parent);
    if (!siblings.remove_first_matching([&](auto sibling) { return sibling == item; }))
        return invalid_input();
    size_t prefix = 0;
    while (prefix < siblings.size() && is_pinned(siblings[prefix]))
        ++prefix;
    auto index = pinned ? min(position.value_or(prefix), prefix) : prefix;
    *pin_flag = pinned;
    siblings.insert(index, item);
    TabModelDelta delta;
    delta.updated.append(item);
    delta.moved.append(item);
    notify_change(move(delta));
    return {};
}

ErrorOr<void> TabModel::set_keep_awake(ModelItemId item, bool keep_awake)
{
    if (item.kind != ModelItemId::Kind::Tab && item.kind != ModelItemId::Kind::Stack)
        return invalid_input();
    if (item.kind == ModelItemId::Kind::Tab) {
        auto it = m_tabs.find(item.value);
        if (it == m_tabs.end())
            return invalid_input();
        if (it->value.keep_awake == keep_awake)
            return {};
        it->value.keep_awake = keep_awake;
    } else {
        auto it = m_stacks.find(item.value);
        if (it == m_stacks.end())
            return invalid_input();
        if (it->value.keep_awake == keep_awake)
            return {};
        it->value.keep_awake = keep_awake;
    }
    TabModelDelta delta;
    delta.updated.append(item);
    notify_change(move(delta));
    return {};
}

ErrorOr<void> TabModel::restore_window_state(SessionWindowId window, Optional<SessionTabId> selected, Optional<SessionTabId> active)
{
    if (window <= 0)
        return invalid_input();
    if (selected.has_value()) {
        auto* record = tab(selected.value());
        if (!record || record->window_id != window)
            return invalid_input();
    }
    if (active.has_value()) {
        auto* record = tab(active.value());
        if (!record || record->window_id != window)
            return invalid_input();
    }
    if (selected.has_value())
        m_selected_tabs.set(window, selected.value());
    else
        m_selected_tabs.remove(window);
    if (active.has_value())
        m_active_tabs.set(window, active.value());
    else
        m_active_tabs.remove(window);
    TabModelDelta delta;
    if (selected.has_value())
        delta.updated.append(ModelItemId::tab(selected.value()));
    if (active.has_value() && active != selected)
        delta.updated.append(ModelItemId::tab(active.value()));
    if (!delta.updated.is_empty())
        notify_change(move(delta));
    return {};
}

ErrorOr<void> TabModel::restore_stack_last_active(StackId id, Optional<SessionTabId> last_active)
{
    auto stack_it = m_stacks.find(id.value);
    if (stack_it == m_stacks.end())
        return invalid_input();
    if (last_active.has_value()) {
        auto* tab_record = tab(last_active.value());
        if (!tab_record || tab_record->window_id != stack_it->value.window_id)
            return invalid_input();
        bool descendant = false;
        auto parent = tab_record->parent_stack;
        for (size_t depth = 0; parent.has_value() && depth < 64; ++depth) {
            if (parent.value() == id) {
                descendant = true;
                break;
            }
            auto* parent_stack = stack(parent.value());
            if (!parent_stack)
                return invalid_input();
            parent = parent_stack->parent_stack;
        }
        if (!descendant)
            return invalid_input();
    }
    if (stack_it->value.last_active_tab == last_active)
        return {};
    stack_it->value.last_active_tab = last_active;
    TabModelDelta delta;
    delta.updated.append(ModelItemId::stack(id));
    notify_change(move(delta));
    return {};
}

ErrorOr<void> TabModel::move_items(Vector<ModelItemId> const& items, SessionWindowId target_window, Optional<StackId> target_parent, size_t index, bool include_pinned)
{
    if (items.is_empty() || !parent_is_valid(target_window, target_parent))
        return invalid_input();
    HashMap<i64, bool> selected_tabs;
    HashMap<i64, bool> selected_stacks;
    for (auto item : items) {
        if (item.kind != ModelItemId::Kind::Tab && item.kind != ModelItemId::Kind::Stack)
            return invalid_input();
        if (item.kind == ModelItemId::Kind::Tab) {
            auto* record = tab(item.value);
            if (!record || (record->pinned && !include_pinned) || selected_tabs.contains(item.value))
                return invalid_input();
            selected_tabs.set(item.value, true);
        } else {
            auto* record = stack({ item.value });
            if (!record || selected_stacks.contains(item.value))
                return invalid_input();
            selected_stacks.set(item.value, true);
        }
    }
    for (auto item : items) {
        if (item.kind != ModelItemId::Kind::Stack)
            continue;
        for (auto other : items) {
            if (other.kind == ModelItemId::Kind::Stack && other.value != item.value && is_descendant_stack({ other.value }, { item.value }))
                return invalid_input();
            if (other.kind == ModelItemId::Kind::Tab) {
                auto* tab_record = tab(other.value);
                auto parent = tab_record->parent_stack;
                while (parent.has_value()) {
                    if (parent.value().value == item.value)
                        return invalid_input();
                    auto* parent_record = stack(parent.value());
                    if (!parent_record)
                        break;
                    parent = parent_record->parent_stack;
                }
            }
        }
        if (target_parent.has_value() && (target_parent.value().value == item.value || is_descendant_stack(target_parent.value(), { item.value })))
            return invalid_input();
    }
    auto target_list = children(target_window, target_parent);
    Vector<ModelItemId> target_order;
    for (auto existing : target_list) {
        bool moving = existing.kind == ModelItemId::Kind::Tab ? selected_tabs.contains(existing.value) : selected_stacks.contains(existing.value);
        if (!moving)
            target_order.append(existing);
    }
    if (index > target_order.size())
        return invalid_input();
    for (size_t i = 0; i < items.size(); ++i)
        target_order.insert(index + i, items[i]);

    TabModelDelta delta;
    HashMap<i64, bool> changed_stacks;
    auto record_changed_ancestors = [&](Optional<StackId> parent) {
        for (auto ancestor : ancestors(parent)) {
            if (!changed_stacks.contains(ancestor.value)) {
                changed_stacks.set(ancestor.value, true);
                delta.updated.append(ModelItemId::stack(ancestor));
            }
        }
    };
    record_changed_ancestors(target_parent);
    for (auto item : items) {
        if (item.kind == ModelItemId::Kind::Tab)
            record_changed_ancestors(tab(item.value)->parent_stack);
        else
            record_changed_ancestors(stack({ item.value })->parent_stack);
    }

    // All validation is complete. Detach selected roots from their source lists.
    Vector<Optional<StackId>> source_parents;
    Vector<SessionWindowId> source_windows;
    Vector<SessionTabId> moved_leaf_tabs;
    bool parent_chain_changed = false;
    Function<void(ModelItemId)> collect_leaves = [&](ModelItemId item) {
        if (item.kind == ModelItemId::Kind::Tab) {
            moved_leaf_tabs.append(item.value);
            return;
        }
        auto nested = m_children_by_stack.find(item.value);
        if (nested != m_children_by_stack.end()) {
            for (auto child : nested->value)
                collect_leaves(child);
        }
    };
    for (auto item : items)
        collect_leaves(item);
    for (auto item : items) {
        SessionWindowId old_window;
        Optional<StackId> old_parent;
        if (item.kind == ModelItemId::Kind::Tab) {
            auto* record = tab(item.value);
            old_window = record->window_id;
            old_parent = record->parent_stack;
        } else {
            auto* record = stack({ item.value });
            old_window = record->window_id;
            old_parent = record->parent_stack;
        }
        parent_chain_changed |= old_parent != target_parent;
        bool known = false;
        for (size_t i = 0; i < source_parents.size(); ++i) {
            if (source_parents[i] == old_parent && source_windows[i] == old_window) {
                known = true;
                break;
            }
        }
        if (!known) {
            source_parents.append(old_parent);
            source_windows.append(old_window);
        }
        auto& source = mutable_children(old_window, old_parent);
        source.remove_first_matching([&](auto value) { return value == item; });
        if (item.kind == ModelItemId::Kind::Tab)
            adjust_ancestor_counts(old_parent, -1);
        else
            adjust_ancestor_counts(old_parent, -static_cast<i64>(stack({ item.value })->descendant_count));
    }
    for (auto item : items) {
        if (item.kind == ModelItemId::Kind::Tab) {
            auto& record = m_tabs.find(item.value)->value;
            record.window_id = target_window;
            record.parent_stack = target_parent;
        } else {
            auto& record = m_stacks.find(item.value)->value;
            auto child_leaves = record.descendant_count;
            record.parent_stack = target_parent;
            set_subtree_window(item, target_window);
            adjust_ancestor_counts(target_parent, static_cast<i64>(child_leaves));
        }
        if (item.kind == ModelItemId::Kind::Tab)
            adjust_ancestor_counts(target_parent, 1);
    }
    // Rebuild destination after detaching when destination was also a source.
    auto& destination = mutable_children(target_window, target_parent);
    destination = move(target_order);
    // Moving an item within the same direct parent preserves its complete stack
    // ancestry. In particular, moving a root stack to another window's root does
    // not invalidate any last-active references inside the subtree: its nested
    // parent links are unchanged and it has no outer stack ancestors. Avoid
    // rescanning every stack once per descendant leaf in that case.
    if (parent_chain_changed) {
        for (auto id : moved_leaf_tabs)
            repair_last_active(id);
    }
    HashMap<i64, bool> moved_leaf_set;
    for (auto id : moved_leaf_tabs)
        moved_leaf_set.set(id, true);
    for (size_t i = 0; i < source_windows.size(); ++i) {
        auto source_window = source_windows[i];
        auto selected = m_selected_tabs.find(source_window);
        if (selected != m_selected_tabs.end() && source_window != target_window && moved_leaf_set.contains(selected->value))
            m_selected_tabs.remove(source_window);
        auto active = m_active_tabs.find(source_window);
        if (active != m_active_tabs.end() && source_window != target_window && moved_leaf_set.contains(active->value))
            m_active_tabs.remove(source_window);
    }
    delta.moved = items;
    notify_change(move(delta));
    return {};
}

ErrorOr<void> TabModel::reorder(ModelItemId item, size_t index)
{
    if (item.kind != ModelItemId::Kind::Tab && item.kind != ModelItemId::Kind::Stack)
        return invalid_input();
    SessionWindowId window;
    Optional<StackId> parent;
    if (item.kind == ModelItemId::Kind::Tab) {
        auto* record = tab(item.value);
        if (!record)
            return invalid_input();
        window = record->window_id;
        parent = record->parent_stack;
    } else {
        auto* record = stack({ item.value });
        if (!record)
            return invalid_input();
        window = record->window_id;
        parent = record->parent_stack;
    }
    if (is_pinned(item)) {
        auto siblings = children(window, parent);
        size_t prefix = 0;
        while (prefix < siblings.size() && is_pinned(siblings[prefix]))
            ++prefix;
        if (index >= prefix)
            return invalid_input();
        return move_items({ item }, window, parent, index, true);
    }
    return move_items({ item }, window, parent, index);
}

ErrorOr<void> TabModel::rename_stack(StackId id, String name, String color)
{
    auto it = m_stacks.find(id.value);
    if (it == m_stacks.end())
        return invalid_input();
    it->value.name = move(name);
    it->value.color = move(color);
    TabModelDelta delta;
    delta.updated.append(ModelItemId::stack(id));
    notify_change(move(delta));
    return {};
}

ErrorOr<void> TabModel::set_collapsed(StackId id, bool collapsed)
{
    auto it = m_stacks.find(id.value);
    if (it == m_stacks.end())
        return invalid_input();
    if (it->value.collapsed == collapsed)
        return {};
    it->value.collapsed = collapsed;
    TabModelDelta delta;
    delta.updated.append(ModelItemId::stack(id));
    notify_change(move(delta));
    return {};
}

ErrorOr<bool> TabModel::set_collapsed_for_window(SessionWindowId window_id, bool collapsed)
{
    if (window_id <= 0)
        return invalid_input();

    TabModelDelta delta;
    for (auto& entry : m_stacks) {
        auto& stack = entry.value;
        if (stack.window_id != window_id || stack.collapsed == collapsed)
            continue;
        stack.collapsed = collapsed;
        delta.updated.append(ModelItemId::stack(stack.id));
    }

    if (delta.updated.is_empty())
        return false;
    notify_change(move(delta));
    return true;
}

ErrorOr<void> TabModel::ungroup_stack(StackId id)
{
    auto* target = stack(id);
    if (!target)
        return invalid_input();
    auto window = target->window_id;
    auto parent = target->parent_stack;
    auto& siblings = mutable_children(window, parent);
    auto position = siblings.find_first_index(ModelItemId::stack(id));
    VERIFY(position.has_value());
    auto& nested = mutable_children(window, id);
    auto grandchildren = nested;
    siblings.remove(position.value());
    for (size_t i = 0; i < grandchildren.size(); ++i)
        siblings.insert(position.value() + i, grandchildren[i]);
    for (auto child : grandchildren) {
        if (child.kind == ModelItemId::Kind::Tab)
            m_tabs.find(child.value)->value.parent_stack = parent;
        else
            m_stacks.find(child.value)->value.parent_stack = parent;
    }
    m_children_by_stack.remove(id.value);
    m_stacks.remove(id.value);
    TabModelDelta delta;
    delta.removed.append(ModelItemId::stack(id));
    delta.moved = move(grandchildren);
    notify_change(move(delta));
    return {};
}

ErrorOr<Vector<TabModelRecord>> TabModel::close_snapshot(Vector<SessionTabId> const& ids)
{
    HashMap<i64, bool> seen;
    for (auto id : ids) {
        if (!tab(id) || seen.contains(id))
            return invalid_input();
        seen.set(id, true);
    }
    Vector<TabModelRecord> snapshot;
    TabModelDelta delta;
    HashMap<i64, bool> changed_stacks;
    for (auto id : ids) {
        auto it = m_tabs.find(id);
        auto record = it->value;
        mutable_children(record.window_id, record.parent_stack).remove_first_matching([&](auto child) { return child == ModelItemId::tab(id); });
        adjust_ancestor_counts(record.parent_stack, -1);
        snapshot.append(move(record));
        m_tabs.remove(id);
        repair_last_active(id);
        auto selected = m_selected_tabs.find(snapshot.last().window_id);
        if (selected != m_selected_tabs.end() && selected->value == id)
            m_selected_tabs.remove(snapshot.last().window_id);
        auto active = m_active_tabs.find(snapshot.last().window_id);
        if (active != m_active_tabs.end() && active->value == id)
            m_active_tabs.remove(snapshot.last().window_id);
        delta.removed.append(ModelItemId::tab(id));
        for (auto ancestor : ancestors(snapshot.last().parent_stack)) {
            if (!changed_stacks.contains(ancestor.value)) {
                changed_stacks.set(ancestor.value, true);
                delta.updated.append(ModelItemId::stack(ancestor));
            }
        }
    }
    if (!ids.is_empty())
        notify_change(move(delta));
    return snapshot;
}

ErrorOr<void> TabModel::select_tab(SessionTabId id)
{
    auto* record = tab(id);
    if (!record)
        return invalid_input();
    m_selected_tabs.set(record->window_id, id);
    TabModelDelta delta;
    delta.updated.append(ModelItemId::tab(id));
    notify_change(move(delta));
    return {};
}

ErrorOr<void> TabModel::activate_tab(SessionTabId id)
{
    auto* record = tab(id);
    if (!record)
        return invalid_input();
    m_active_tabs.set(record->window_id, id);
    auto stack_ids = ancestors(record->parent_stack);
    for (auto stack_id : stack_ids)
        m_stacks.find(stack_id.value)->value.last_active_tab = id;
    TabModelDelta delta;
    delta.updated.append(ModelItemId::tab(id));
    for (auto stack_id : stack_ids)
        delta.updated.append(ModelItemId::stack(stack_id));
    notify_change(move(delta));
    return {};
}

ErrorOr<void> TabModel::update_lifecycle(SessionTabId id, TabLifecycle state, u64 expected, u64 generation)
{
    auto it = m_tabs.find(id);
    if (it == m_tabs.end() || it->value.generation != expected || generation < expected || (expected != NumericLimits<u64>::max() && generation > expected + 1))
        return invalid_input();
    if (expected == NumericLimits<u64>::max() && generation != expected)
        return invalid_input();
    auto current = it->value.lifecycle;
    bool valid_transition = current == state
        || (current == TabLifecycle::Dormant && (state == TabLifecycle::Loading || state == TabLifecycle::Failed))
        || (current == TabLifecycle::Loading && (state == TabLifecycle::Live || state == TabLifecycle::Failed || state == TabLifecycle::Dormant))
        || (current == TabLifecycle::Live && (state == TabLifecycle::Hibernating || state == TabLifecycle::Failed))
        || (current == TabLifecycle::Hibernating && (state == TabLifecycle::Hibernated || state == TabLifecycle::Live || state == TabLifecycle::Failed))
        || (current == TabLifecycle::Hibernated && (state == TabLifecycle::Loading || state == TabLifecycle::Failed))
        || (current == TabLifecycle::Failed && (state == TabLifecycle::Loading || state == TabLifecycle::Dormant));
    if (!valid_transition)
        return invalid_input();
    it->value.lifecycle = state;
    it->value.generation = generation;
    TabModelDelta delta;
    delta.updated.append(ModelItemId::tab(id));
    notify_change(move(delta));
    return {};
}

TabModelRecord const* TabModel::tab(SessionTabId id) const
{
    auto it = m_tabs.find(id);
    return it == m_tabs.end() ? nullptr : &it->value;
}

TabModelStack const* TabModel::stack(StackId id) const
{
    auto it = m_stacks.find(id.value);
    return it == m_stacks.end() ? nullptr : &it->value;
}

Vector<ModelItemId> TabModel::children(SessionWindowId window, Optional<StackId> parent) const
{
    if (parent.has_value()) {
        auto it = m_children_by_stack.find(parent.value().value);
        if (it == m_children_by_stack.end())
            return {};
        return it->value;
    }
    auto it = m_windows.find(window);
    if (it == m_windows.end())
        return {};
    return it->value;
}

TabModelChildPage TabModel::children_page(SessionWindowId window, Optional<StackId> parent, size_t offset, size_t limit) const
{
    Vector<ModelItemId> const* children = nullptr;
    if (parent.has_value()) {
        auto const* parent_record = stack(parent.value());
        if (!parent_record || parent_record->window_id != window)
            return {};
        auto it = m_children_by_stack.find(parent.value().value);
        if (it != m_children_by_stack.end())
            children = &it->value;
    } else {
        auto it = m_windows.find(window);
        if (it != m_windows.end())
            children = &it->value;
    }

    if (!children || offset >= children->size() || limit == 0)
        return { {}, children && offset < children->size() };

    auto end = min(children->size(), offset + min(limit, children->size() - offset));
    TabModelChildPage page;
    page.items.ensure_capacity(end - offset);
    for (size_t i = offset; i < end; ++i)
        page.items.append((*children)[i]);
    page.has_more = end < children->size();
    return page;
}

size_t TabModel::child_count(SessionWindowId window, Optional<StackId> parent) const
{
    if (parent.has_value()) {
        auto const* parent_record = stack(parent.value());
        if (!parent_record || parent_record->window_id != window)
            return 0;
        auto it = m_children_by_stack.find(parent.value().value);
        return it == m_children_by_stack.end() ? 0 : it->value.size();
    }
    auto it = m_windows.find(window);
    return it == m_windows.end() ? 0 : it->value.size();
}

ErrorOr<Optional<SessionTabId>> TabModel::preferred_descendant(StackId id, size_t traversal_limit) const
{
    constexpr size_t maximum_depth = 64;
    auto const* root = stack(id);
    if (!root || root->window_id <= 0 || traversal_limit == 0)
        return invalid_input();

    auto is_descendant = [&](TabModelRecord const& record) {
        if (record.window_id != root->window_id)
            return false;
        auto parent = record.parent_stack;
        for (size_t depth = 0; parent.has_value() && depth < maximum_depth; ++depth) {
            if (parent.value() == id)
                return true;
            auto const* current = stack(parent.value());
            if (!current || current->window_id != root->window_id)
                return false;
            parent = current->parent_stack;
        }
        return false;
    };

    if (root->last_active_tab.has_value()) {
        auto const* last_active = tab(*root->last_active_tab);
        if (last_active && is_descendant(*last_active))
            return root->last_active_tab;
    }

    struct SearchFrame {
        StackId stack;
        size_t next_child { 0 };
        size_t depth { 0 };
    };
    Vector<SearchFrame> pending;
    size_t visited = 0;
    pending.append({ id, 0, 0 });
    while (!pending.is_empty()) {
        auto& frame = pending.last();
        auto page = children_page(root->window_id, frame.stack, frame.next_child, 1);
        if (page.items.is_empty()) {
            pending.take_last();
            continue;
        }
        if (visited >= traversal_limit)
            return Error::from_string_literal("Stack descendant lookup exceeded its traversal limit");
        ++frame.next_child;
        ++visited;
        auto item = page.items[0];
        if (item.kind == ModelItemId::Kind::Tab) {
            auto const* record = tab(item.value);
            if (record && is_descendant(*record))
                return record->id;
            continue;
        }
        if (item.kind != ModelItemId::Kind::Stack)
            continue;
        StackId child_id { item.value };
        auto const* child_stack = stack(child_id);
        if (!child_stack || child_stack->window_id != root->window_id)
            continue;
        if (frame.depth >= maximum_depth && child_count(root->window_id, child_id) > 0)
            return Error::from_string_literal("Stack descendant lookup exceeded its depth limit");
        pending.append({ child_id, 0, frame.depth + 1 });
    }
    return Optional<SessionTabId> {};
}

Optional<SessionTabId> TabModel::selected_tab(SessionWindowId window) const
{
    auto it = m_selected_tabs.find(window);
    if (it == m_selected_tabs.end())
        return {};
    return it->value;
}

Optional<SessionTabId> TabModel::active_tab(SessionWindowId window) const
{
    auto it = m_active_tabs.find(window);
    if (it == m_active_tabs.end())
        return {};
    return it->value;
}

size_t TabModel::descendant_count(StackId id) const
{
    auto* record = stack(id);
    return record ? record->descendant_count : 0;
}

TabLifecycleCounts TabModel::lifecycle_counts() const
{
    TabLifecycleCounts counts;
    counts.logical_tab_count = m_tabs.size();
    counts.stack_count = m_stacks.size();
    for (auto const& [_, record] : m_tabs) {
        switch (record.lifecycle) {
        case TabLifecycle::Dormant:
            ++counts.dormant_tab_count;
            break;
        case TabLifecycle::Loading:
            ++counts.loading_tab_count;
            break;
        case TabLifecycle::Live:
            ++counts.live_tab_count;
            break;
        case TabLifecycle::Hibernating:
            ++counts.hibernating_tab_count;
            break;
        case TabLifecycle::Hibernated:
            ++counts.hibernated_tab_count;
            break;
        case TabLifecycle::Failed:
            ++counts.failed_tab_count;
            break;
        }
    }
    return counts;
}

}
