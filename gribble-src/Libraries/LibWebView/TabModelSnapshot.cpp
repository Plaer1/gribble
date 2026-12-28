/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Checked.h>
#include <AK/Format.h>
#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <AK/StringBuilder.h>
#include <AK/Time.h>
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

static ErrorOr<void> append_json_string(StringBuilder& builder, StringView value)
{
    TRY(builder.try_append('"'));
    bool needs_escaping = false;
    for (auto byte : value.bytes()) {
        if (byte < 0x20 || byte == '"' || byte == '\\') {
            needs_escaping = true;
            break;
        }
    }
    if (needs_escaping)
        TRY(builder.try_append_escaped_for_json(value));
    else
        TRY(builder.try_append(value));
    TRY(builder.try_append('"'));
    return {};
}

static ErrorOr<void> append_json_field_prefix(StringBuilder& builder, StringView key, bool& is_first)
{
    if (!is_first)
        TRY(builder.try_append(','));
    is_first = false;
    // Every caller passes a fixed ASCII schema key (never model/user data), so these bytes need
    // no JSON escaping. Keep arbitrary values on append_json_string().
    TRY(builder.try_append('"'));
    TRY(builder.try_append(key));
    TRY(builder.try_append('"'));
    return builder.try_append(':');
}

static ErrorOr<void> append_json_unsigned_digits(StringBuilder& builder, u64 value)
{
    char digits[20];
    size_t length = 0;
    do {
        digits[length++] = static_cast<char>('0' + value % 10);
        value /= 10;
    } while (value != 0);
    for (size_t index = 0; index < length / 2; ++index)
        swap(digits[index], digits[length - index - 1]);
    return builder.try_append(StringView { digits, length });
}

static ErrorOr<void> append_json_signed_digits(StringBuilder& builder, i64 value)
{
    if (value >= 0)
        return append_json_unsigned_digits(builder, static_cast<u64>(value));
    TRY(builder.try_append('-'));
    // Avoid negating INT64_MIN directly.
    auto magnitude = static_cast<u64>(-(value + 1)) + 1;
    return append_json_unsigned_digits(builder, magnitude);
}

static ErrorOr<void> append_json_string_field(StringBuilder& builder, StringView key, StringView value, bool& is_first)
{
    TRY(append_json_field_prefix(builder, key, is_first));
    return append_json_string(builder, value);
}

static ErrorOr<void> append_json_signed_decimal_field(StringBuilder& builder, StringView key, i64 value, bool& is_first)
{
    TRY(append_json_field_prefix(builder, key, is_first));
    TRY(builder.try_append('"'));
    TRY(append_json_signed_digits(builder, value));
    return builder.try_append('"');
}

static ErrorOr<void> append_json_unsigned_decimal_field(StringBuilder& builder, StringView key, u64 value, bool& is_first)
{
    TRY(append_json_field_prefix(builder, key, is_first));
    TRY(builder.try_append('"'));
    TRY(append_json_unsigned_digits(builder, value));
    return builder.try_append('"');
}

static ErrorOr<void> append_json_unsigned_number_field(StringBuilder& builder, StringView key, u64 value, bool& is_first)
{
    TRY(append_json_field_prefix(builder, key, is_first));
    return append_json_unsigned_digits(builder, value);
}

static ErrorOr<void> append_json_boolean_field(StringBuilder& builder, StringView key, bool value, bool& is_first)
{
    TRY(append_json_field_prefix(builder, key, is_first));
    return builder.try_append(value ? "true"sv : "false"sv);
}

static ErrorOr<void> append_item_json(StringBuilder& builder, ModelItemId item)
{
    TRY(builder.try_append('{'));
    bool is_first = true;
    TRY(append_json_string_field(builder, "type"sv, item.kind == ModelItemId::Kind::Tab ? "tab"sv : "stack"sv, is_first));
    TRY(append_json_signed_decimal_field(builder, "id"sv, item.value, is_first));
    return builder.try_append('}');
}

static ErrorOr<void> append_items_array_json(StringBuilder& builder, ReadonlySpan<ModelItemId> items)
{
    TRY(builder.try_append('['));
    bool is_first = true;
    for (auto item : items) {
        if (!is_first)
            TRY(builder.try_append(','));
        is_first = false;
        TRY(append_item_json(builder, item));
    }
    return builder.try_append(']');
}

// Keep this byte counter in step with JsonObjectSerializer/StringBuilder's compact JSON output.
// String escaping is counted byte-for-byte: multibyte UTF-8 passes through unchanged, the five
// short escapes take two bytes, and other C0 controls take six bytes as "\\u00xx".
class SnapshotJsonSizeCounter {
public:
    ErrorOr<void> raw(StringView text)
    {
        return add(text.length());
    }

    ErrorOr<void> quoted(StringView text)
    {
        TRY(add(2)); // surrounding quotes
        for (char ch : text) {
            switch (ch) {
            case '\b':
            case '\n':
            case '\t':
            case '"':
            case '\\':
                TRY(add(2));
                break;
            default:
                TRY(add(static_cast<unsigned char>(ch) < 0x20 ? 6 : 1));
                break;
            }
        }
        return {};
    }

    ErrorOr<void> quoted_signed(i64 value)
    {
        return add(2 + signed_decimal_digits(value));
    }

    ErrorOr<void> quoted_unsigned(u64 value)
    {
        return add(2 + unsigned_decimal_digits(value));
    }

    ErrorOr<void> number_unsigned(u64 value)
    {
        return add(unsigned_decimal_digits(value));
    }

    ErrorOr<void> boolean(bool value)
    {
        return raw(value ? "true"sv : "false"sv);
    }

    ErrorOr<void> field_prefix(StringView key, bool& is_first)
    {
        if (!is_first)
            TRY(raw(","sv));
        is_first = false;
        TRY(quoted(key));
        return raw(":"sv);
    }

    ErrorOr<void> field_string(StringView key, StringView value, bool& is_first)
    {
        TRY(field_prefix(key, is_first));
        return quoted(value);
    }

    ErrorOr<void> field_signed_decimal(StringView key, i64 value, bool& is_first)
    {
        TRY(field_prefix(key, is_first));
        return quoted_signed(value);
    }

    ErrorOr<void> field_unsigned_decimal(StringView key, u64 value, bool& is_first)
    {
        TRY(field_prefix(key, is_first));
        return quoted_unsigned(value);
    }

    ErrorOr<void> field_unsigned_number(StringView key, u64 value, bool& is_first)
    {
        TRY(field_prefix(key, is_first));
        return number_unsigned(value);
    }

    ErrorOr<void> field_boolean(StringView key, bool value, bool& is_first)
    {
        TRY(field_prefix(key, is_first));
        return boolean(value);
    }

    size_t size() const { return m_size; }

private:
    ErrorOr<void> add(size_t amount)
    {
        if (amount > TabModelSnapshot::maximum_serialized_bytes - m_size)
            return invalid_snapshot();
        Checked<size_t> checked { m_size };
        checked += amount;
        if (checked.has_overflow())
            return invalid_snapshot();
        m_size = checked.value();
        return {};
    }

    static size_t unsigned_decimal_digits(u64 value)
    {
        size_t digits = 1;
        while (value >= 10) {
            value /= 10;
            ++digits;
        }
        return digits;
    }

    static size_t signed_decimal_digits(i64 value)
    {
        if (value >= 0)
            return unsigned_decimal_digits(static_cast<u64>(value));
        // Avoid negating INT64_MIN directly.
        auto magnitude_minus_one = static_cast<u64>(-(value + 1));
        return 1 + unsigned_decimal_digits(magnitude_minus_one + 1);
    }

    size_t m_size { 0 };
};

static ErrorOr<void> count_item_json(SnapshotJsonSizeCounter& counter, ModelItemId item)
{
    TRY(counter.raw("{"sv));
    bool is_first = true;
    TRY(counter.field_string("type"sv, item.kind == ModelItemId::Kind::Tab ? "tab"sv : "stack"sv, is_first));
    TRY(counter.field_signed_decimal("id"sv, item.value, is_first));
    return counter.raw("}"sv);
}

static ErrorOr<void> count_items_array_json(SnapshotJsonSizeCounter& counter, ReadonlySpan<ModelItemId> items)
{
    TRY(counter.raw("["sv));
    bool is_first = true;
    for (auto item : items) {
        if (!is_first)
            TRY(counter.raw(","sv));
        is_first = false;
        TRY(count_item_json(counter, item));
    }
    return counter.raw("]"sv);
}

static ErrorOr<size_t> encoded_json_size(TabModelSnapshot const& snapshot)
{
    SnapshotJsonSizeCounter counter;
    TRY(counter.raw("{"sv));
    bool is_first = true;
    TRY(counter.field_unsigned_number("version"sv, snapshot.version, is_first));
    TRY(counter.field_signed_decimal("window"sv, snapshot.window_id, is_first));
    if (snapshot.selected_tab.has_value())
        TRY(counter.field_signed_decimal("selected"sv, snapshot.selected_tab.value(), is_first));
    if (snapshot.active_tab.has_value())
        TRY(counter.field_signed_decimal("active"sv, snapshot.active_tab.value(), is_first));

    TRY(counter.field_prefix("children"sv, is_first));
    TRY(count_items_array_json(counter, snapshot.root_children));

    TRY(counter.field_prefix("tabs"sv, is_first));
    TRY(counter.raw("["sv));
    bool first_tab = true;
    for (auto const& row : snapshot.tabs) {
        if (!first_tab)
            TRY(counter.raw(","sv));
        first_tab = false;
        auto const& record = row.record;
        TRY(counter.raw("{"sv));
        bool first_field = true;
        TRY(counter.field_signed_decimal("id"sv, record.id, first_field));
        TRY(counter.field_signed_decimal("window"sv, record.window_id, first_field));
        if (record.parent_stack.has_value())
            TRY(counter.field_signed_decimal("parent"sv, record.parent_stack->value, first_field));
        TRY(counter.field_string("title"sv, record.title.bytes_as_string_view(), first_field));
        if (record.display_title_override.has_value())
            TRY(counter.field_string("displayTitle"sv, record.display_title_override->bytes_as_string_view(), first_field));
        TRY(counter.field_string("url"sv, record.url.serialize().bytes_as_string_view(), first_field));
        TRY(counter.field_boolean("pinned"sv, record.pinned, first_field));
        TRY(counter.field_boolean("keepAwake"sv, record.keep_awake, first_field));
        if (record.muted)
            TRY(counter.field_boolean("muted"sv, record.muted, first_field));
        TRY(counter.field_string("lifecycle"sv, lifecycle_name(record.lifecycle), first_field));
        TRY(counter.field_unsigned_decimal("generation"sv, record.generation, first_field));
        TRY(counter.field_signed_decimal("lastActive"sv, record.last_active.milliseconds_since_epoch(), first_field));
        TRY(counter.raw("}"sv));
    }
    TRY(counter.raw("]"sv));

    TRY(counter.field_prefix("stacks"sv, is_first));
    TRY(counter.raw("["sv));
    bool first_stack = true;
    for (auto const& row : snapshot.stacks) {
        if (!first_stack)
            TRY(counter.raw(","sv));
        first_stack = false;
        auto const& stack = row.stack;
        TRY(counter.raw("{"sv));
        bool first_field = true;
        TRY(counter.field_signed_decimal("id"sv, stack.id.value, first_field));
        TRY(counter.field_signed_decimal("window"sv, stack.window_id, first_field));
        if (stack.parent_stack.has_value())
            TRY(counter.field_signed_decimal("parent"sv, stack.parent_stack->value, first_field));
        TRY(counter.field_string("name"sv, stack.name.bytes_as_string_view(), first_field));
        TRY(counter.field_string("color"sv, stack.color.bytes_as_string_view(), first_field));
        TRY(counter.field_boolean("collapsed"sv, stack.collapsed, first_field));
        TRY(counter.field_boolean("keepAwake"sv, stack.keep_awake, first_field));
        TRY(counter.field_boolean("pinned"sv, stack.pinned, first_field));
        if (stack.last_active_tab.has_value())
            TRY(counter.field_signed_decimal("lastActiveTab"sv, stack.last_active_tab.value(), first_field));
        TRY(counter.field_prefix("children"sv, first_field));
        TRY(count_items_array_json(counter, row.children));
        TRY(counter.raw("}"sv));
    }
    TRY(counter.raw("]}"sv));
    return counter.size();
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
        for (auto child : children) {
            if (child.kind != ModelItemId::Kind::Tab && child.kind != ModelItemId::Kind::Stack)
                return invalid_snapshot();
            ++placement_count;
            if (placement_count > TabModelSnapshot::maximum_nodes)
                return invalid_snapshot();
            if (child.kind == ModelItemId::Kind::Tab) {
                auto it = tab_indexes.find(child.value);
                if (it == tab_indexes.end() || placed_tabs.contains(child.value))
                    return invalid_snapshot();
                auto const& tab_record = snapshot.tabs[it->value];
                if (tab_record.record.parent_stack != parent)
                    return invalid_snapshot();
                placed_tabs.set(child.value, true);
            } else {
                if (!stack_indexes.contains(child.value) || placed_stacks.contains(child.value))
                    return invalid_snapshot();
                auto stack_index = stack_indexes.find(child.value);
                auto const& stack_record = snapshot.stacks[stack_index->value];
                if (stack_record.stack.parent_stack != parent)
                    return invalid_snapshot();
                placed_stacks.set(child.value, true);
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
        if (record.display_title_override.has_value() && (record.display_title_override->is_empty() || record.display_title_override->byte_count() > 1024))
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

static ErrorOr<void> validate_stack_snapshot(TabModelStackSnapshot const& snapshot)
{
    if ((snapshot.version != 1 && snapshot.version != TabModelStackSnapshot::current_version) || snapshot.window_id <= 0
        || snapshot.tabs.size() + snapshot.stacks.size() > TabModelSnapshot::maximum_nodes
        || snapshot.root_children.size() > TabModelSnapshot::maximum_nodes)
        return invalid_snapshot();

    HashMap<SessionTabId, TabModelStackSnapshotTab const*> tabs;
    HashMap<String, bool> incarnations;
    HashMap<i64, TabModelStackSnapshotStack const*> stacks;
    for (auto const& tab : snapshot.tabs) {
        if (!tab.identity.is_valid() || tab.identity.tab_id <= 0 || tabs.contains(tab.identity.tab_id) || incarnations.contains(tab.identity.incarnation)
            || (tab.display_title_override.has_value() && (tab.display_title_override->is_empty() || tab.display_title_override->byte_count() > 1024)))
            return invalid_snapshot();
        tabs.set(tab.identity.tab_id, &tab);
        incarnations.set(tab.identity.incarnation, true);
    }
    for (auto const& stack : snapshot.stacks) {
        if (stack.id.value <= 0 || stacks.contains(stack.id.value)
            || stack.name.byte_count() > 4096 || stack.color.byte_count() > 256
            || stack.children.size() > TabModelSnapshot::maximum_nodes)
            return invalid_snapshot();
        stacks.set(stack.id.value, &stack);
    }

    for (auto const& stack : snapshot.stacks) {
        HashMap<i64, bool> seen;
        auto parent = stack.parent_stack;
        size_t depth = 0;
        while (parent.has_value()) {
            if (++depth > TabModelSnapshot::maximum_depth || seen.contains(parent->value))
                return invalid_snapshot();
            seen.set(parent->value, true);
            auto parent_stack = stacks.find(parent->value);
            if (parent_stack == stacks.end())
                return invalid_snapshot();
            parent = parent_stack->value->parent_stack;
        }
    }

    HashMap<SessionTabId, bool> placed_tabs;
    HashMap<i64, bool> placed_stacks;
    size_t placement_count = 0;
    auto validate_children = [&](ReadonlySpan<ModelItemId> children, Optional<StackId> parent) -> ErrorOr<void> {
        for (auto child : children) {
            if (++placement_count > TabModelSnapshot::maximum_nodes)
                return invalid_snapshot();
            if (child.kind == ModelItemId::Kind::Tab) {
                auto tab = tabs.find(child.value);
                if (tab == tabs.end() || placed_tabs.contains(child.value) || tab->value->parent_stack != parent)
                    return invalid_snapshot();
                placed_tabs.set(child.value, true);
            } else if (child.kind == ModelItemId::Kind::Stack) {
                auto stack = stacks.find(child.value);
                if (stack == stacks.end() || placed_stacks.contains(child.value) || stack->value->parent_stack != parent)
                    return invalid_snapshot();
                placed_stacks.set(child.value, true);
            } else {
                return invalid_snapshot();
            }
        }
        return {};
    };
    TRY(validate_children(snapshot.root_children, {}));
    for (auto const& stack : snapshot.stacks)
        TRY(validate_children(stack.children, stack.id));
    if (placed_tabs.size() != tabs.size() || placed_stacks.size() != stacks.size())
        return invalid_snapshot();

    for (auto const& stack : snapshot.stacks) {
        if (!stack.last_active_tab.has_value())
            continue;
        auto tab = tabs.find(stack.last_active_tab.value());
        if (tab == tabs.end())
            return invalid_snapshot();
        auto parent = tab->value->parent_stack;
        bool descendant = false;
        size_t depth = 0;
        while (parent.has_value()) {
            if (++depth > TabModelSnapshot::maximum_depth)
                return invalid_snapshot();
            if (parent.value() == stack.id) {
                descendant = true;
                break;
            }
            auto ancestor = stacks.find(parent->value);
            if (ancestor == stacks.end())
                return invalid_snapshot();
            parent = ancestor->value->parent_stack;
        }
        if (!descendant)
            return invalid_snapshot();
    }

    if (snapshot.tiling.has_value()) {
        auto const& tiling = snapshot.tiling.value();
        if (snapshot.version < 2 || tiling.version != TabModelStackSnapshotTiling::current_version
            || tiling.nodes.size() < 3 || tiling.nodes.size() > TabModelStackSnapshotTiling::maximum_nodes || tiling.root_node >= tiling.nodes.size())
            return invalid_snapshot();
        struct PendingTileNode {
            u32 index;
            size_t depth;
        };
        Vector<PendingTileNode> pending { { tiling.root_node, 0 } };
        HashMap<u32, bool> visited_nodes;
        HashMap<SessionTabId, bool> tiled_tabs;
        while (!pending.is_empty()) {
            auto current = pending.take_last();
            if (current.index >= tiling.nodes.size() || current.depth > TabModelStackSnapshotTiling::maximum_depth || visited_nodes.contains(current.index))
                return invalid_snapshot();
            visited_nodes.set(current.index, true);
            auto const& node = tiling.nodes[current.index];
            if (node.tab.has_value()) {
                if (node.axis.has_value() || node.first_child.has_value() || node.second_child.has_value()
                    || !tabs.contains(node.tab.value()) || tiled_tabs.contains(node.tab.value()))
                    return invalid_snapshot();
                tiled_tabs.set(node.tab.value(), true);
                continue;
            }
            if (!node.axis.has_value()
                || (node.axis.value() != TabModelStackSnapshotTileAxis::Horizontal && node.axis.value() != TabModelStackSnapshotTileAxis::Vertical)
                || !node.first_child.has_value() || !node.second_child.has_value()
                || node.ratio_basis_points < 100 || node.ratio_basis_points > 9900)
                return invalid_snapshot();
            pending.append({ node.second_child.value(), current.depth + 1 });
            pending.append({ node.first_child.value(), current.depth + 1 });
        }
        if (visited_nodes.size() != tiling.nodes.size() || tiled_tabs.size() < 2 || tiled_tabs.size() > TabModelStackSnapshotTiling::maximum_panes || !tiled_tabs.contains(tiling.focused_tab))
            return invalid_snapshot();
    }
    return {};
}

ErrorOr<TabModelStackSnapshot> TabModelStackSnapshot::from_snapshot(TabModelSnapshot const& snapshot, ReadonlySpan<LogicalTabIdentity> identities)
{
    TRY(validate_snapshot(snapshot));
    if (identities.size() != snapshot.tabs.size())
        return invalid_snapshot();

    HashMap<SessionTabId, LogicalTabIdentity> identity_by_id;
    for (auto const& identity : identities) {
        if (!identity.is_valid() || identity_by_id.contains(identity.tab_id))
            return invalid_snapshot();
        identity_by_id.set(identity.tab_id, identity);
    }

    TabModelStackSnapshot result;
    result.window_id = snapshot.window_id;
    result.root_children = snapshot.root_children;
    result.tabs.ensure_capacity(snapshot.tabs.size());
    for (auto const& row : snapshot.tabs) {
        auto identity = identity_by_id.find(row.record.id);
        if (identity == identity_by_id.end())
            return invalid_snapshot();
        result.tabs.append({ .identity = identity->value, .parent_stack = row.record.parent_stack, .keep_awake = row.record.keep_awake, .muted = row.record.muted, .display_title_override = row.record.display_title_override });
    }
    result.stacks.ensure_capacity(snapshot.stacks.size());
    for (auto const& row : snapshot.stacks) {
        auto const& stack = row.stack;
        result.stacks.append({
            .id = stack.id,
            .parent_stack = stack.parent_stack,
            .name = stack.name,
            .color = stack.color,
            .collapsed = stack.collapsed,
            .keep_awake = stack.keep_awake,
            .last_active_tab = stack.last_active_tab,
            .children = row.children,
            .pinned = stack.pinned,
        });
    }
    TRY(validate_stack_snapshot(result));
    return result;
}

ErrorOr<String> TabModelStackSnapshot::encode() const
{
    TRY(validate_stack_snapshot(*this));
    StringBuilder builder;
    TRY(builder.try_append('{'));
    bool first_root_field = true;
    TRY(append_json_unsigned_number_field(builder, "version"sv, version, first_root_field));
    TRY(append_json_signed_decimal_field(builder, "window"sv, window_id, first_root_field));
    TRY(append_json_field_prefix(builder, "children"sv, first_root_field));
    TRY(append_items_array_json(builder, root_children));
    TRY(append_json_field_prefix(builder, "tabs"sv, first_root_field));
    TRY(builder.try_append('['));
    bool first_tab = true;
    for (auto const& tab : tabs) {
        if (!first_tab)
            TRY(builder.try_append(','));
        first_tab = false;
        TRY(builder.try_append('{'));
        bool first_field = true;
        TRY(append_json_signed_decimal_field(builder, "id"sv, tab.identity.tab_id, first_field));
        TRY(append_json_string_field(builder, "incarnation"sv, tab.identity.incarnation.bytes_as_string_view(), first_field));
        if (tab.parent_stack.has_value())
            TRY(append_json_signed_decimal_field(builder, "parent"sv, tab.parent_stack->value, first_field));
        TRY(append_json_boolean_field(builder, "keepAwake"sv, tab.keep_awake, first_field));
        if (tab.muted)
            TRY(append_json_boolean_field(builder, "muted"sv, tab.muted, first_field));
        if (tab.display_title_override.has_value())
            TRY(append_json_string_field(builder, "displayTitle"sv, tab.display_title_override->bytes_as_string_view(), first_field));
        TRY(builder.try_append('}'));
    }
    TRY(builder.try_append(']'));
    TRY(append_json_field_prefix(builder, "stacks"sv, first_root_field));
    TRY(builder.try_append('['));
    bool first_stack = true;
    for (auto const& stack : stacks) {
        if (!first_stack)
            TRY(builder.try_append(','));
        first_stack = false;
        TRY(builder.try_append('{'));
        bool first_field = true;
        TRY(append_json_signed_decimal_field(builder, "id"sv, stack.id.value, first_field));
        if (stack.parent_stack.has_value())
            TRY(append_json_signed_decimal_field(builder, "parent"sv, stack.parent_stack->value, first_field));
        TRY(append_json_string_field(builder, "name"sv, stack.name.bytes_as_string_view(), first_field));
        TRY(append_json_string_field(builder, "color"sv, stack.color.bytes_as_string_view(), first_field));
        TRY(append_json_boolean_field(builder, "collapsed"sv, stack.collapsed, first_field));
        TRY(append_json_boolean_field(builder, "keepAwake"sv, stack.keep_awake, first_field));
        TRY(append_json_boolean_field(builder, "pinned"sv, stack.pinned, first_field));
        if (stack.last_active_tab.has_value())
            TRY(append_json_signed_decimal_field(builder, "lastActiveTab"sv, stack.last_active_tab.value(), first_field));
        TRY(append_json_field_prefix(builder, "children"sv, first_field));
        TRY(append_items_array_json(builder, stack.children));
        TRY(builder.try_append('}'));
        if (builder.length() > maximum_serialized_bytes)
            return invalid_snapshot();
    }
    TRY(builder.try_append(']'));
    if (tiling.has_value()) {
        TRY(append_json_field_prefix(builder, "tiling"sv, first_root_field));
        auto append_node = [&](auto&& self, u32 node_index) -> ErrorOr<void> {
            auto const& node = tiling->nodes[node_index];
            TRY(builder.try_append('{'));
            bool first_field = true;
            if (node.tab.has_value()) {
                TRY(append_json_signed_decimal_field(builder, "tab"sv, node.tab.value(), first_field));
            } else {
                auto axis = node.axis.value() == TabModelStackSnapshotTileAxis::Horizontal ? "horizontal"sv : "vertical"sv;
                TRY(append_json_string_field(builder, "axis"sv, axis, first_field));
                TRY(append_json_unsigned_number_field(builder, "ratio"sv, node.ratio_basis_points, first_field));
                TRY(append_json_field_prefix(builder, "first"sv, first_field));
                TRY(self(self, node.first_child.value()));
                TRY(append_json_field_prefix(builder, "second"sv, first_field));
                TRY(self(self, node.second_child.value()));
            }
            return builder.try_append('}');
        };
        TRY(builder.try_append('{'));
        bool first_tiling_field = true;
        TRY(append_json_unsigned_number_field(builder, "version"sv, tiling->version, first_tiling_field));
        TRY(append_json_signed_decimal_field(builder, "focusedTab"sv, tiling->focused_tab, first_tiling_field));
        TRY(append_json_field_prefix(builder, "root"sv, first_tiling_field));
        TRY(append_node(append_node, tiling->root_node));
        TRY(builder.try_append('}'));
    }
    TRY(builder.try_append('}'));
    if (builder.length() > maximum_serialized_bytes)
        return invalid_snapshot();
    return builder.to_string();
}

ErrorOr<TabModelStackSnapshot> TabModelStackSnapshot::decode(StringView serialized)
{
    if (serialized.is_empty() || serialized.length() > maximum_serialized_bytes)
        return invalid_snapshot();
    // A tile leaf sits inside the snapshot, the tiling object, and its own node.
    constexpr auto maximum_json_depth = max(TabModelSnapshot::maximum_depth, TabModelStackSnapshotTiling::maximum_depth + 3);
    size_t depth = 0;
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
            if (++depth > maximum_json_depth)
                return invalid_snapshot();
        } else if ((ch == '}' || ch == ']') && depth > 0) {
            --depth;
        }
    }
    auto json = TRY(JsonValue::from_string(serialized));
    if (!json.is_object())
        return invalid_snapshot();
    auto const& root = json.as_object();
    auto version = root.get_integer<u32>("version"sv);
    if (!version.has_value() || (version.value() != 1 && version.value() != current_version))
        return invalid_snapshot();

    TabModelStackSnapshot snapshot;
    // Decode older stack metadata without display-title overrides, then upgrade on the next write.
    snapshot.version = current_version;
    snapshot.window_id = TRY(parse_decimal(root, "window"sv, true));
    snapshot.root_children = TRY(decode_items(root, "children"sv));
    auto tabs = root.get_array("tabs"sv);
    auto stacks = root.get_array("stacks"sv);
    if (!tabs.has_value() || !stacks.has_value() || tabs->size() + stacks->size() > TabModelSnapshot::maximum_nodes)
        return invalid_snapshot();
    snapshot.tabs.ensure_capacity(tabs->size());
    for (auto const& value : tabs->values()) {
        if (!value.is_object())
            return invalid_snapshot();
        auto const& object = value.as_object();
        TabModelStackSnapshotTab tab;
        tab.identity.tab_id = TRY(parse_decimal(object, "id"sv, true));
        auto incarnation = object.get_string("incarnation"sv);
        auto keep_awake = object.get_bool("keepAwake"sv);
        if (!incarnation.has_value() || !keep_awake.has_value())
            return invalid_snapshot();
        tab.identity.incarnation = incarnation.value();
        tab.keep_awake = keep_awake.value();
        tab.muted = object.get_bool("muted"sv).value_or(false);
        if (auto display_title = object.get_string("displayTitle"sv); display_title.has_value())
            tab.display_title_override = display_title.value();
        if (auto parent = TRY(parse_optional_decimal(object, "parent"sv, true)); parent.has_value())
            tab.parent_stack = StackId { parent.value() };
        snapshot.tabs.append(move(tab));
    }
    snapshot.stacks.ensure_capacity(stacks->size());
    for (auto const& value : stacks->values()) {
        if (!value.is_object())
            return invalid_snapshot();
        auto const& object = value.as_object();
        TabModelStackSnapshotStack stack;
        stack.id = { TRY(parse_decimal(object, "id"sv, true)) };
        if (auto parent = TRY(parse_optional_decimal(object, "parent"sv, true)); parent.has_value())
            stack.parent_stack = StackId { parent.value() };
        auto name = object.get_string("name"sv);
        auto color = object.get_string("color"sv);
        auto collapsed = object.get_bool("collapsed"sv);
        auto keep_awake = object.get_bool("keepAwake"sv);
        if (!name.has_value() || !color.has_value() || !collapsed.has_value() || !keep_awake.has_value())
            return invalid_snapshot();
        stack.name = name.value();
        stack.color = color.value();
        stack.collapsed = collapsed.value();
        stack.keep_awake = keep_awake.value();
        stack.pinned = object.get_bool("pinned"sv).value_or(false);
        if (auto last_active = TRY(parse_optional_decimal(object, "lastActiveTab"sv, true)); last_active.has_value())
            stack.last_active_tab = last_active.value();
        stack.children = TRY(decode_items(object, "children"sv));
        snapshot.stacks.append(move(stack));
    }
    if (root.has("tiling"sv)) {
        if (version.value() < 2)
            return invalid_snapshot();
        auto tiling_object = root.get_object("tiling"sv);
        if (!tiling_object.has_value() || tiling_object->size() != 3)
            return invalid_snapshot();
        auto tiling_version = tiling_object->get_integer<u32>("version"sv);
        auto focused_tab = TRY(parse_decimal(*tiling_object, "focusedTab"sv, true));
        auto root_value = tiling_object->get("root"sv);
        if (!tiling_version.has_value() || !root_value.has_value() || !root_value->is_object())
            return invalid_snapshot();
        TabModelStackSnapshotTiling tiling;
        tiling.version = tiling_version.value();
        tiling.focused_tab = focused_tab;
        auto decode_node = [&](auto&& self, JsonValue const& value, size_t depth) -> ErrorOr<u32> {
            if (!value.is_object() || depth > TabModelStackSnapshotTiling::maximum_depth || tiling.nodes.size() >= TabModelStackSnapshotTiling::maximum_nodes)
                return invalid_snapshot();
            auto const& object = value.as_object();
            auto node_index = static_cast<u32>(tiling.nodes.size());
            tiling.nodes.append({});
            if (object.has("tab"sv)) {
                if (object.size() != 1)
                    return invalid_snapshot();
                auto tab_text = object.get_string("tab"sv);
                if (!tab_text.has_value())
                    return invalid_snapshot();
                auto tab_id = tab_text->bytes_as_string_view().to_number<i64>();
                if (!tab_id.has_value() || tab_id.value() <= 0 || TRY(decimal_string(tab_id.value())) != tab_text.value())
                    return invalid_snapshot();
                tiling.nodes[node_index].tab = tab_id.value();
                return node_index;
            }
            if (object.size() != 4)
                return invalid_snapshot();
            auto axis = object.get_string("axis"sv);
            auto ratio = object.get_integer<u32>("ratio"sv);
            auto first = object.get("first"sv);
            auto second = object.get("second"sv);
            if (!axis.has_value() || !ratio.has_value() || !first.has_value() || !second.has_value())
                return invalid_snapshot();
            Optional<TabModelStackSnapshotTileAxis> parsed_axis;
            if (axis.value() == "horizontal"sv)
                parsed_axis = TabModelStackSnapshotTileAxis::Horizontal;
            else if (axis.value() == "vertical"sv)
                parsed_axis = TabModelStackSnapshotTileAxis::Vertical;
            if (!parsed_axis.has_value())
                return invalid_snapshot();
            if (ratio.value() > NumericLimits<u16>::max())
                return invalid_snapshot();
            if (!first->is_object() || !second->is_object())
                return invalid_snapshot();
            auto first_index = TRY(self(self, first.value(), depth + 1));
            auto second_index = TRY(self(self, second.value(), depth + 1));
            tiling.nodes[node_index].axis = parsed_axis.value();
            tiling.nodes[node_index].ratio_basis_points = static_cast<u16>(ratio.value());
            tiling.nodes[node_index].first_child = first_index;
            tiling.nodes[node_index].second_child = second_index;
            return node_index;
        };
        tiling.root_node = TRY(decode_node(decode_node, root_value.value(), 0));
        snapshot.tiling = move(tiling);
    }
    TRY(validate_stack_snapshot(snapshot));
    return snapshot;
}

ErrorOr<Vector<SessionTabId>> TabModelStackSnapshot::ordered_tab_ids() const
{
    TRY(validate_stack_snapshot(*this));
    HashMap<i64, TabModelStackSnapshotStack const*> stacks_by_id;
    for (auto const& stack : stacks)
        stacks_by_id.set(stack.id.value, &stack);

    struct Frame {
        ReadonlySpan<ModelItemId> children;
        size_t index { 0 };
    };
    Vector<Frame> frames;
    frames.append({ root_children, 0 });
    Vector<SessionTabId> tab_ids;
    tab_ids.ensure_capacity(tabs.size());
    while (!frames.is_empty()) {
        auto& frame = frames.last();
        if (frame.index == frame.children.size()) {
            frames.take_last();
            continue;
        }
        auto child = frame.children[frame.index++];
        if (child.kind == ModelItemId::Kind::Tab) {
            tab_ids.append(child.value);
            continue;
        }
        auto stack = stacks_by_id.find(child.value);
        if (stack == stacks_by_id.end())
            return invalid_snapshot();
        frames.append({ stack->value->children, 0 });
    }
    if (tab_ids.size() != tabs.size())
        return invalid_snapshot();
    return tab_ids;
}

ErrorOr<TabModelSnapshot> TabModelStackSnapshot::apply_to(TabModelSnapshot native_snapshot, ReadonlySpan<LogicalTabIdentity> native_identities) const
{
    TRY(validate_stack_snapshot(*this));
    TRY(validate_snapshot(native_snapshot));
    if (native_snapshot.window_id != window_id || native_snapshot.tabs.size() != tabs.size() || native_identities.size() != tabs.size())
        return invalid_snapshot();
    if (tiling.has_value() && (!native_snapshot.active_tab.has_value() || native_snapshot.active_tab.value() != tiling->focused_tab))
        return invalid_snapshot();

    HashMap<SessionTabId, LogicalTabIdentity> expected_identities;
    for (auto const& tab : tabs)
        expected_identities.set(tab.identity.tab_id, tab.identity);
    HashMap<SessionTabId, bool> seen_native_identities;
    for (auto const& identity : native_identities) {
        auto expected = expected_identities.find(identity.tab_id);
        if (!identity.is_valid() || expected == expected_identities.end() || expected->value != identity || seen_native_identities.contains(identity.tab_id))
            return invalid_snapshot();
        seen_native_identities.set(identity.tab_id, true);
    }
    if (seen_native_identities.size() != expected_identities.size())
        return invalid_snapshot();

    HashMap<SessionTabId, TabModelStackSnapshotTab const*> metadata_by_tab;
    for (auto const& tab : tabs)
        metadata_by_tab.set(tab.identity.tab_id, &tab);
    for (auto& tab : native_snapshot.tabs) {
        auto metadata = metadata_by_tab.find(tab.record.id);
        if (metadata == metadata_by_tab.end())
            return invalid_snapshot();
        tab.record.parent_stack = metadata->value->parent_stack;
        tab.record.keep_awake = metadata->value->keep_awake;
        tab.record.muted = metadata->value->muted;
        tab.record.display_title_override = metadata->value->display_title_override;
    }

    native_snapshot.root_children = root_children;
    native_snapshot.stacks.clear_with_capacity();
    native_snapshot.stacks.ensure_capacity(stacks.size());
    for (auto const& stack : stacks) {
        native_snapshot.stacks.append({
            .stack = {
                .id = stack.id,
                .window_id = window_id,
                .parent_stack = stack.parent_stack,
                .name = stack.name,
                .color = stack.color,
                .collapsed = stack.collapsed,
                .keep_awake = stack.keep_awake,
                .last_active_tab = stack.last_active_tab,
                .pinned = stack.pinned,
            },
            .children = stack.children,
        });
    }
    TRY(validate_snapshot(native_snapshot));
    return native_snapshot;
}

ErrorOr<TabModelSnapshot> TabModelSnapshot::capture(TabModel const& model, SessionWindowId window)
{
    auto snapshot = TRY(capture_for_import(model, window));
    TRY(validate_snapshot(snapshot));
    return snapshot;
}

ErrorOr<TabModelSnapshot> TabModelSnapshot::capture_for_import(TabModel const& model, SessionWindowId window)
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
            if (!record || record->window_id != window)
                return invalid_snapshot();
            snapshot.tabs.append({ *record });
        }
    }
    while (!pending.is_empty()) {
        auto current = pending.take_last();
        if (current.depth > maximum_depth || snapshot.tabs.size() + snapshot.stacks.size() >= maximum_nodes)
            return invalid_snapshot();
        auto* stack = model.stack(current.id);
        if (!stack || stack->window_id != window)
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
                if (!record || record->window_id != window)
                    return invalid_snapshot();
                snapshot.tabs.append({ *record });
            }
        }
    }
    return snapshot;
}

ErrorOr<String> TabModelSnapshot::encode() const
{
    TRY(validate_snapshot(*this));
    // Count the exact serialized form before allocating the output string. The same schema order
    // and Json serializer escaping are used below, without building an intermediate Json tree.
    auto expected_size = TRY(encoded_json_size(*this));
    StringBuilder builder(expected_size);
    TRY(builder.try_append('{'));
    bool first_root_field = true;
    TRY(append_json_unsigned_number_field(builder, "version"sv, version, first_root_field));
    TRY(append_json_signed_decimal_field(builder, "window"sv, window_id, first_root_field));
    if (selected_tab.has_value())
        TRY(append_json_signed_decimal_field(builder, "selected"sv, selected_tab.value(), first_root_field));
    if (active_tab.has_value())
        TRY(append_json_signed_decimal_field(builder, "active"sv, active_tab.value(), first_root_field));

    TRY(append_json_field_prefix(builder, "children"sv, first_root_field));
    TRY(append_items_array_json(builder, root_children));

    TRY(append_json_field_prefix(builder, "tabs"sv, first_root_field));
    TRY(builder.try_append('['));
    bool first_tab = true;
    for (auto const& row : tabs) {
        if (!first_tab)
            TRY(builder.try_append(','));
        first_tab = false;
        auto const& record = row.record;
        TRY(builder.try_append('{'));
        bool first_field = true;
        TRY(append_json_signed_decimal_field(builder, "id"sv, record.id, first_field));
        TRY(append_json_signed_decimal_field(builder, "window"sv, record.window_id, first_field));
        if (record.parent_stack.has_value())
            TRY(append_json_signed_decimal_field(builder, "parent"sv, record.parent_stack->value, first_field));
        TRY(append_json_string_field(builder, "title"sv, record.title.bytes_as_string_view(), first_field));
        if (record.display_title_override.has_value())
            TRY(append_json_string_field(builder, "displayTitle"sv, record.display_title_override->bytes_as_string_view(), first_field));
        TRY(append_json_string_field(builder, "url"sv, record.url.serialize().bytes_as_string_view(), first_field));
        TRY(append_json_boolean_field(builder, "pinned"sv, record.pinned, first_field));
        TRY(append_json_boolean_field(builder, "keepAwake"sv, record.keep_awake, first_field));
        if (record.muted)
            TRY(append_json_boolean_field(builder, "muted"sv, record.muted, first_field));
        TRY(append_json_string_field(builder, "lifecycle"sv, lifecycle_name(record.lifecycle), first_field));
        TRY(append_json_unsigned_decimal_field(builder, "generation"sv, record.generation, first_field));
        TRY(append_json_signed_decimal_field(builder, "lastActive"sv, record.last_active.milliseconds_since_epoch(), first_field));
        TRY(builder.try_append('}'));
    }
    TRY(builder.try_append(']'));

    TRY(append_json_field_prefix(builder, "stacks"sv, first_root_field));
    TRY(builder.try_append('['));
    bool first_stack = true;
    for (auto const& row : stacks) {
        if (!first_stack)
            TRY(builder.try_append(','));
        first_stack = false;
        auto const& item = row.stack;
        TRY(builder.try_append('{'));
        bool first_field = true;
        TRY(append_json_signed_decimal_field(builder, "id"sv, item.id.value, first_field));
        TRY(append_json_signed_decimal_field(builder, "window"sv, item.window_id, first_field));
        if (item.parent_stack.has_value())
            TRY(append_json_signed_decimal_field(builder, "parent"sv, item.parent_stack->value, first_field));
        TRY(append_json_string_field(builder, "name"sv, item.name.bytes_as_string_view(), first_field));
        TRY(append_json_string_field(builder, "color"sv, item.color.bytes_as_string_view(), first_field));
        TRY(append_json_boolean_field(builder, "collapsed"sv, item.collapsed, first_field));
        TRY(append_json_boolean_field(builder, "keepAwake"sv, item.keep_awake, first_field));
        TRY(append_json_boolean_field(builder, "pinned"sv, item.pinned, first_field));
        if (item.last_active_tab.has_value())
            TRY(append_json_signed_decimal_field(builder, "lastActiveTab"sv, item.last_active_tab.value(), first_field));
        TRY(append_json_field_prefix(builder, "children"sv, first_field));
        TRY(append_items_array_json(builder, row.children));
        TRY(builder.try_append('}'));
    }
    TRY(builder.try_append("]}"sv));
    auto serialized = TRY(builder.to_string());
    if (serialized.byte_count() != expected_size || serialized.byte_count() > maximum_serialized_bytes)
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
        if (auto display_title = object.get_string("displayTitle"sv); display_title.has_value())
            record.display_title_override = display_title.value();
        record.url = url.release_value();
        record.pinned = pinned.value();
        record.keep_awake = keep_awake.value();
        record.muted = object.get_bool("muted"sv).value_or(false);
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
        stack.pinned = object.get_bool("pinned"sv).value_or(false);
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
