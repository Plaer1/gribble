/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <LibURL/Parser.h>
#include <LibWebView/TabModelSnapshot.h>

namespace WebView {

static Error invalid_snapshot()
{
    return Error::from_string_literal("Invalid tab model snapshot");
}

static ErrorOr<String> decimal_string(i64 value)
{
    return String::formatted("{}", value);
}

static ErrorOr<String> decimal_string(u64 value)
{
    return String::formatted("{}", value);
}

static ErrorOr<i64> parse_decimal(JsonObject const& object, StringView key, bool positive = false)
{
    auto text = object.get_string(key);
    if (!text.has_value() || text->is_empty())
        return invalid_snapshot();
    auto value = text->bytes_as_string_view().to_number<i64>();
    if (!value.has_value() || (positive && value.value() <= 0))
        return invalid_snapshot();
    auto canonical = TRY(decimal_string(value.value()));
    if (canonical != text.value())
        return invalid_snapshot();
    return value.value();
}

static ErrorOr<Optional<i64>> parse_optional_decimal(JsonObject const& object, StringView key, bool positive = false)
{
    if (!object.has(key))
        return Optional<i64> {};
    auto value = TRY(parse_decimal(object, key, positive));
    return Optional<i64> { value };
}

static ErrorOr<u64> parse_unsigned_decimal(JsonObject const& object, StringView key)
{
    auto text = object.get_string(key);
    if (!text.has_value() || text->is_empty())
        return invalid_snapshot();
    auto value = text->bytes_as_string_view().to_number<u64>();
    if (!value.has_value())
        return invalid_snapshot();
    auto canonical = TRY(decimal_string(value.value()));
    if (canonical != text.value())
        return invalid_snapshot();
    return value.value();
}

static StringView lifecycle_name(TabLifecycle lifecycle)
{
    switch (lifecycle) {
    case TabLifecycle::Dormant:
        return "dormant"sv;
    case TabLifecycle::Loading:
        return "loading"sv;
    case TabLifecycle::Live:
        return "live"sv;
    case TabLifecycle::Hibernating:
        return "hibernating"sv;
    case TabLifecycle::Hibernated:
        return "hibernated"sv;
    case TabLifecycle::Failed:
        return "failed"sv;
    }
    VERIFY_NOT_REACHED();
}

static Optional<TabLifecycle> parse_lifecycle(StringView value)
{
    if (value == "dormant"sv)
        return TabLifecycle::Dormant;
    if (value == "loading"sv)
        return TabLifecycle::Loading;
    if (value == "live"sv)
        return TabLifecycle::Live;
    if (value == "hibernating"sv)
        return TabLifecycle::Hibernating;
    if (value == "hibernated"sv)
        return TabLifecycle::Hibernated;
    if (value == "failed"sv)
        return TabLifecycle::Failed;
    return {};
}

static bool is_valid_lifecycle(TabLifecycle lifecycle)
{
    switch (lifecycle) {
    case TabLifecycle::Dormant:
    case TabLifecycle::Loading:
    case TabLifecycle::Live:
    case TabLifecycle::Hibernating:
    case TabLifecycle::Hibernated:
    case TabLifecycle::Failed:
        return true;
    }
    return false;
}

static ErrorOr<void> append_item(JsonArray& array, ModelItemId item)
{
    JsonObject object;
    object.set("type"sv, item.kind == ModelItemId::Kind::Tab ? "tab"sv : "stack"sv);
    object.set("id"sv, TRY(decimal_string(item.value)));
    TRY(array.append(move(object)));
    return {};
}

static ErrorOr<Vector<ModelItemId>> decode_items(JsonObject const& object, StringView key)
{
    auto array = object.get_array(key);
    if (!array.has_value())
        return invalid_snapshot();
    Vector<ModelItemId> items;
    if (array->size() > TabModelSnapshot::maximum_nodes)
        return invalid_snapshot();
    items.ensure_capacity(array->size());
    for (auto const& value : array->values()) {
        if (!value.is_object())
            return invalid_snapshot();
        auto const& item_object = value.as_object();
        auto type = item_object.get_string("type"sv);
        auto id = TRY(parse_decimal(item_object, "id"sv, true));
        if (!type.has_value())
            return invalid_snapshot();
        if (type.value() == "tab"sv)
            items.append(ModelItemId::tab(id));
        else if (type.value() == "stack"sv)
            items.append(ModelItemId::stack({ id }));
        else
            return invalid_snapshot();
    }
    return items;
}

static ErrorOr<void> validate_snapshot(TabModelSnapshot const& snapshot)
{
    if (snapshot.version != TabModelSnapshot::current_version || snapshot.window_id <= 0)
        return invalid_snapshot();
    if (snapshot.tabs.size() + snapshot.stacks.size() > TabModelSnapshot::maximum_nodes)
        return invalid_snapshot();

    HashMap<i64, size_t> tab_indexes;
    HashMap<i64, size_t> stack_indexes;
    for (size_t index = 0; index < snapshot.tabs.size(); ++index) {
        auto const& tab = snapshot.tabs[index];
        auto const& record = tab.record;
        if (record.id <= 0 || record.window_id != snapshot.window_id || tab_indexes.contains(record.id))
            return invalid_snapshot();
        if (!is_valid_lifecycle(record.lifecycle))
            return invalid_snapshot();
        tab_indexes.set(record.id, index);
    }
    for (size_t index = 0; index < snapshot.stacks.size(); ++index) {
        auto const& stack = snapshot.stacks[index];
        auto const& item = stack.stack;
        if (item.id.value <= 0 || item.window_id != snapshot.window_id || stack_indexes.contains(item.id.value))
            return invalid_snapshot();
        stack_indexes.set(item.id.value, index);
    }
    for (auto const& row : snapshot.stacks) {
        HashMap<i64, bool> chain;
        auto parent = row.stack.parent_stack;
        size_t depth = 0;
        while (parent.has_value()) {
            if (++depth > TabModelSnapshot::maximum_depth || chain.contains(parent->value))
                return invalid_snapshot();
            chain.set(parent->value, true);
            auto parent_index = stack_indexes.find(parent->value);
            if (parent_index == stack_indexes.end())
                return invalid_snapshot();
            parent = snapshot.stacks[parent_index->value].stack.parent_stack;
        }
    }

    HashMap<i64, bool> placed_tabs;
    HashMap<i64, bool> placed_stacks;
    size_t placement_count = 0;
    auto validate_child_list = [&](Vector<ModelItemId> const& children, Optional<StackId> parent) -> ErrorOr<void> {
        HashMap<i64, bool> local_tabs;
        HashMap<i64, bool> local_stacks;
        for (auto child : children) {
            if (child.kind != ModelItemId::Kind::Tab && child.kind != ModelItemId::Kind::Stack)
                return invalid_snapshot();
            ++placement_count;
            if (placement_count > TabModelSnapshot::maximum_nodes)
                return invalid_snapshot();
            if (child.kind == ModelItemId::Kind::Tab) {
                auto it = tab_indexes.find(child.value);
                if (it == tab_indexes.end() || placed_tabs.contains(child.value) || local_tabs.contains(child.value))
                    return invalid_snapshot();
                auto const& tab_record = snapshot.tabs[it->value];
                if (tab_record.record.parent_stack != parent)
                    return invalid_snapshot();
                placed_tabs.set(child.value, true);
                local_tabs.set(child.value, true);
            } else {
                if (!stack_indexes.contains(child.value) || placed_stacks.contains(child.value) || local_stacks.contains(child.value))
                    return invalid_snapshot();
                auto stack_index = stack_indexes.find(child.value);
                auto const& stack_record = snapshot.stacks[stack_index->value];
                if (stack_record.stack.parent_stack != parent)
                    return invalid_snapshot();
                placed_stacks.set(child.value, true);
                local_stacks.set(child.value, true);
            }
        }
        return {};
    };
    TRY(validate_child_list(snapshot.root_children, {}));
    for (auto const& row : snapshot.stacks) {
        TRY(validate_child_list(row.children, row.stack.id));
    }
    if (placed_tabs.size() != tab_indexes.size() || placed_stacks.size() != stack_indexes.size())
        return invalid_snapshot();

    for (auto const& row : snapshot.tabs) {
        auto const& record = row.record;
        if (record.parent_stack.has_value() && !stack_indexes.contains(record.parent_stack->value))
            return invalid_snapshot();
        if (!URL::Parser::basic_parse(record.url.serialize()).has_value())
            return invalid_snapshot();
    }

    // Last-active tab references must point to a leaf below the stack.
    for (auto const& row : snapshot.stacks) {
        if (row.stack.last_active_tab.has_value()) {
            auto tab_index = tab_indexes.find(row.stack.last_active_tab.value());
            if (tab_index == tab_indexes.end() || snapshot.tabs[tab_index->value].record.window_id != snapshot.window_id)
                return invalid_snapshot();
            bool is_descendant = false;
            auto tab_parent = snapshot.tabs[tab_index->value].record.parent_stack;
            size_t tab_depth = 0;
            while (tab_parent.has_value()) {
                if (++tab_depth > TabModelSnapshot::maximum_depth)
                    return invalid_snapshot();
                if (tab_parent.value() == row.stack.id) {
                    is_descendant = true;
                    break;
                }
                auto parent_index = stack_indexes.find(tab_parent.value().value);
                if (parent_index == stack_indexes.end())
                    return invalid_snapshot();
                tab_parent = snapshot.stacks[parent_index->value].stack.parent_stack;
            }
            if (!is_descendant)
                return invalid_snapshot();
        }
    }
    for (auto id : { snapshot.selected_tab, snapshot.active_tab }) {
        if (id.has_value() && !tab_indexes.contains(id.value()))
            return invalid_snapshot();
    }
    return {};
}

ErrorOr<TabModelSnapshot> TabModelSnapshot::capture(TabModel const& model, SessionWindowId window)
{
    if (window <= 0)
        return invalid_snapshot();
    TabModelSnapshot snapshot;
    snapshot.window_id = window;
    snapshot.root_children = model.children(window);
    if (snapshot.root_children.size() > maximum_nodes)
        return invalid_snapshot();
    snapshot.selected_tab = model.selected_tab(window);
    snapshot.active_tab = model.active_tab(window);
    size_t discovered_nodes = 0;
    struct PendingStack {
        StackId id;
        size_t depth;
    };
    Vector<PendingStack> pending;
    for (auto item : snapshot.root_children) {
        if (++discovered_nodes > maximum_nodes)
            return invalid_snapshot();
        if (item.kind != ModelItemId::Kind::Tab && item.kind != ModelItemId::Kind::Stack)
            return invalid_snapshot();
        if (item.kind == ModelItemId::Kind::Stack)
            pending.append({ { item.value }, 1 });
        else {
            auto* record = model.tab(item.value);
            if (!record)
                return invalid_snapshot();
            snapshot.tabs.append({ *record });
        }
    }
    while (!pending.is_empty()) {
        auto current = pending.take_last();
        if (current.depth > maximum_depth || snapshot.tabs.size() + snapshot.stacks.size() >= maximum_nodes)
            return invalid_snapshot();
        auto* stack = model.stack(current.id);
        if (!stack)
            return invalid_snapshot();
        auto children = model.children(window, current.id);
        snapshot.stacks.append({ *stack, children });
        for (auto child : children) {
            if (++discovered_nodes > maximum_nodes)
                return invalid_snapshot();
            if (child.kind != ModelItemId::Kind::Tab && child.kind != ModelItemId::Kind::Stack)
                return invalid_snapshot();
            if (child.kind == ModelItemId::Kind::Stack)
                pending.append({ { child.value }, current.depth + 1 });
            else {
                auto* record = model.tab(child.value);
                if (!record)
                    return invalid_snapshot();
                snapshot.tabs.append({ *record });
            }
        }
    }
    TRY(validate_snapshot(snapshot));
    return snapshot;
}

ErrorOr<String> TabModelSnapshot::encode() const
{
    TRY(validate_snapshot(*this));
    JsonObject root;
    root.set("version"sv, version);
    root.set("window"sv, TRY(decimal_string(window_id)));
    if (selected_tab.has_value())
        root.set("selected"sv, TRY(decimal_string(selected_tab.value())));
    if (active_tab.has_value())
        root.set("active"sv, TRY(decimal_string(active_tab.value())));

    JsonArray root_children;
    for (auto item : this->root_children)
        TRY(append_item(root_children, item));
    root.set("children"sv, move(root_children));

    JsonArray tabs_array;
    tabs_array.ensure_capacity(tabs.size());
    for (auto const& row : tabs) {
        auto const& record = row.record;
        JsonObject object;
        object.set("id"sv, TRY(decimal_string(record.id)));
        object.set("window"sv, TRY(decimal_string(record.window_id)));
        if (record.parent_stack.has_value())
            object.set("parent"sv, TRY(decimal_string(record.parent_stack->value)));
        object.set("title"sv, record.title);
        object.set("url"sv, record.url.serialize());
        object.set("pinned"sv, record.pinned);
        object.set("keepAwake"sv, record.keep_awake);
        object.set("lifecycle"sv, lifecycle_name(record.lifecycle));
        object.set("generation"sv, TRY(decimal_string(record.generation)));
        object.set("lastActive"sv, TRY(decimal_string(record.last_active.milliseconds_since_epoch())));
        TRY(tabs_array.append(move(object)));
    }
    root.set("tabs"sv, move(tabs_array));

    JsonArray stacks_array;
    stacks_array.ensure_capacity(stacks.size());
    for (auto const& row : stacks) {
        auto const& item = row.stack;
        JsonObject object;
        object.set("id"sv, TRY(decimal_string(item.id.value)));
        object.set("window"sv, TRY(decimal_string(item.window_id)));
        if (item.parent_stack.has_value())
            object.set("parent"sv, TRY(decimal_string(item.parent_stack->value)));
        object.set("name"sv, item.name);
        object.set("color"sv, item.color);
        object.set("collapsed"sv, item.collapsed);
        object.set("keepAwake"sv, item.keep_awake);
        if (item.last_active_tab.has_value())
            object.set("lastActiveTab"sv, TRY(decimal_string(item.last_active_tab.value())));
        JsonArray children;
        for (auto child : row.children)
            TRY(append_item(children, child));
        object.set("children"sv, move(children));
        TRY(stacks_array.append(move(object)));
    }
    root.set("stacks"sv, move(stacks_array));
    auto serialized = root.serialized();
    if (serialized.byte_count() > maximum_serialized_bytes)
        return invalid_snapshot();
    return serialized;
}

ErrorOr<TabModelSnapshot> TabModelSnapshot::decode(StringView serialized)
{
    if (serialized.is_empty() || serialized.length() > maximum_serialized_bytes)
        return invalid_snapshot();
    size_t nesting_depth = 0;
    bool in_string = false;
    bool escaped = false;
    for (auto ch : serialized) {
        if (in_string) {
            if (escaped)
                escaped = false;
            else if (ch == '\\')
                escaped = true;
            else if (ch == '"')
                in_string = false;
            continue;
        }
        if (ch == '"')
            in_string = true;
        else if (ch == '{' || ch == '[') {
            if (++nesting_depth > maximum_depth)
                return invalid_snapshot();
        } else if ((ch == '}' || ch == ']') && nesting_depth > 0) {
            --nesting_depth;
        }
    }
    auto json = TRY(JsonValue::from_string(serialized));
    if (!json.is_object())
        return invalid_snapshot();
    auto const& root = json.as_object();
    auto version = root.get_integer<u32>("version"sv);
    auto window = TRY(parse_decimal(root, "window"sv, true));
    if (!version.has_value() || version.value() != current_version)
        return invalid_snapshot();
    TabModelSnapshot snapshot;
    snapshot.version = version.value();
    snapshot.window_id = window;
    if (auto selected = TRY(parse_optional_decimal(root, "selected"sv, true)); selected.has_value())
        snapshot.selected_tab = selected.value();
    if (auto active = TRY(parse_optional_decimal(root, "active"sv, true)); active.has_value())
        snapshot.active_tab = active.value();
    snapshot.root_children = TRY(decode_items(root, "children"sv));

    auto tabs_array = root.get_array("tabs"sv);
    auto stacks_array = root.get_array("stacks"sv);
    if (!tabs_array.has_value() || !stacks_array.has_value() || tabs_array->size() + stacks_array->size() > maximum_nodes)
        return invalid_snapshot();
    snapshot.tabs.ensure_capacity(tabs_array->size());
    for (auto const& value : tabs_array->values()) {
        if (!value.is_object())
            return invalid_snapshot();
        auto const& object = value.as_object();
        TabModelRecord record;
        record.id = TRY(parse_decimal(object, "id"sv, true));
        record.window_id = TRY(parse_decimal(object, "window"sv, true));
        if (auto parent = TRY(parse_optional_decimal(object, "parent"sv, true)); parent.has_value())
            record.parent_stack = StackId { parent.value() };
        auto title = object.get_string("title"sv);
        auto serialized_url = object.get_string("url"sv);
        auto pinned = object.get_bool("pinned"sv);
        auto keep_awake = object.get_bool("keepAwake"sv);
        auto lifecycle = object.get_string("lifecycle"sv);
        auto generation = TRY(parse_unsigned_decimal(object, "generation"sv));
        auto last_active = TRY(parse_decimal(object, "lastActive"sv));
        if (!title.has_value() || !serialized_url.has_value() || !pinned.has_value() || !keep_awake.has_value() || !lifecycle.has_value())
            return invalid_snapshot();
        auto parsed_lifecycle = parse_lifecycle(lifecycle.value());
        auto url = URL::Parser::basic_parse(serialized_url.value());
        if (!parsed_lifecycle.has_value() || !url.has_value())
            return invalid_snapshot();
        record.title = title.value();
        record.url = url.release_value();
        record.pinned = pinned.value();
        record.keep_awake = keep_awake.value();
        record.lifecycle = parsed_lifecycle.value();
        record.generation = generation;
        record.last_active = UnixDateTime::from_milliseconds_since_epoch(last_active);
        snapshot.tabs.append({ move(record) });
    }

    snapshot.stacks.ensure_capacity(stacks_array->size());
    for (auto const& value : stacks_array->values()) {
        if (!value.is_object())
            return invalid_snapshot();
        auto const& object = value.as_object();
        TabModelStack stack;
        stack.id = { TRY(parse_decimal(object, "id"sv, true)) };
        stack.window_id = TRY(parse_decimal(object, "window"sv, true));
        if (auto parent = TRY(parse_optional_decimal(object, "parent"sv, true)); parent.has_value())
            stack.parent_stack = StackId { parent.value() };
        auto name = object.get_string("name"sv);
        auto color = object.get_string("color"sv);
        auto collapsed = object.get_bool("collapsed"sv);
        auto keep_awake = object.get_bool("keepAwake"sv);
        auto last_active_tab = TRY(parse_optional_decimal(object, "lastActiveTab"sv, true));
        auto children = decode_items(object, "children"sv);
        if (!name.has_value() || !color.has_value() || !collapsed.has_value() || !keep_awake.has_value() || children.is_error())
            return invalid_snapshot();
        stack.name = name.value();
        stack.color = color.value();
        stack.collapsed = collapsed.value();
        stack.keep_awake = keep_awake.value();
        if (last_active_tab.has_value())
            stack.last_active_tab = last_active_tab.value();
        snapshot.stacks.append({ move(stack), children.release_value() });
    }
    TRY(validate_snapshot(snapshot));
    return snapshot;
}

ErrorOr<TabModel> TabModelSnapshot::restore() const
{
    TRY(validate_snapshot(*this));
    TabModel candidate;
    HashMap<i64, bool> created_stacks;
    size_t remaining = stacks.size();
    while (remaining > 0) {
        bool made_progress = false;
        for (auto const& row : stacks) {
            auto const& source = row.stack;
            if (created_stacks.contains(source.id.value))
                continue;
            if (source.parent_stack.has_value() && !created_stacks.contains(source.parent_stack->value))
                continue;
            TRY(candidate.create_stack(source));
            created_stacks.set(source.id.value, true);
            --remaining;
            made_progress = true;
        }
        if (!made_progress)
            return invalid_snapshot();
    }
    Vector<TabModelRecord> records;
    records.ensure_capacity(tabs.size());
    for (auto const& row : tabs) {
        auto record = row.record;
        switch (record.lifecycle) {
        case TabLifecycle::Live:
        case TabLifecycle::Loading:
        case TabLifecycle::Hibernating:
            record.lifecycle = TabLifecycle::Dormant;
            break;
        case TabLifecycle::Dormant:
        case TabLifecycle::Hibernated:
        case TabLifecycle::Failed:
            break;
        }
        records.append(move(record));
    }
    TRY(candidate.insert_tabs(move(records)));

    if (!root_children.is_empty())
        TRY(candidate.move_items(root_children, window_id, {}, 0, true));
    for (auto const& row : stacks) {
        if (!row.children.is_empty())
            TRY(candidate.move_items(row.children, window_id, row.stack.id, 0, true));
    }
    for (auto const& row : stacks)
        TRY(candidate.restore_stack_last_active(row.stack.id, row.stack.last_active_tab));
    TRY(candidate.restore_window_state(window_id, selected_tab, active_tab));
    return candidate;
}

}
