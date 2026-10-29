/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/HashTable.h>
#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <AK/StringBuilder.h>
#include <LibWebView/Identity/NavigatorOverrides.h>

namespace WebView::Identity {

static Error invalid_override_map()
{
    return Error::from_string_literal("Invalid or unsupported navigator override map");
}

static bool has_forbidden_controls(StringView value)
{
    for (auto byte : value.bytes()) {
        if (byte < 0x20 || byte == 0x7f)
            return true;
    }
    return false;
}

static Optional<NavigatorOverrideProperty> property_from_name(StringView name)
{
    if (name == "userAgent"sv)
        return NavigatorOverrideProperty::UserAgent;
    if (name == "appVersion"sv)
        return NavigatorOverrideProperty::AppVersion;
    if (name == "platform"sv)
        return NavigatorOverrideProperty::Platform;
    if (name == "vendor"sv)
        return NavigatorOverrideProperty::Vendor;
    if (name == "product"sv)
        return NavigatorOverrideProperty::Product;
    if (name == "oscpu"sv)
        return NavigatorOverrideProperty::Oscpu;
    if (name == "productSub"sv)
        return NavigatorOverrideProperty::ProductSub;
    if (name == "buildID"sv)
        return NavigatorOverrideProperty::BuildID;
    if (name == "userAgentData"sv)
        return NavigatorOverrideProperty::UserAgentData;
    return {};
}

static Optional<StringView> property_name(NavigatorOverrideProperty property)
{
    switch (property) {
    case NavigatorOverrideProperty::UserAgent:
        return "userAgent"sv;
    case NavigatorOverrideProperty::AppVersion:
        return "appVersion"sv;
    case NavigatorOverrideProperty::Platform:
        return "platform"sv;
    case NavigatorOverrideProperty::Vendor:
        return "vendor"sv;
    case NavigatorOverrideProperty::Product:
        return "product"sv;
    case NavigatorOverrideProperty::Oscpu:
        return "oscpu"sv;
    case NavigatorOverrideProperty::ProductSub:
        return "productSub"sv;
    case NavigatorOverrideProperty::BuildID:
        return "buildID"sv;
    case NavigatorOverrideProperty::UserAgentData:
        return "userAgentData"sv;
    }
    return {};
}

static bool is_header_reserved_key(StringView key)
{
    return key == "__proto__"sv || key == "prototype"sv || key == "constructor"sv || key == "type"sv || key == "protected"sv;
}

// JsonObject stores one value per key, so reject duplicate JSON member names
// before parsing instead of allowing last-value-wins behavior to hide them.
static ErrorOr<void> reject_duplicate_json_object_keys(StringView input)
{
    Vector<HashTable<String>> object_keys;
    size_t cursor = 0;
    while (cursor < input.bytes().size()) {
        auto byte = input[cursor];
        if (byte == '"') {
            auto start = cursor++;
            bool escaped = false;
            while (cursor < input.bytes().size()) {
                auto current = input[cursor++];
                if (escaped) {
                    escaped = false;
                    continue;
                }
                if (current == '\\') {
                    escaped = true;
                    continue;
                }
                if (current == '"')
                    break;
            }
            auto token_end = cursor;
            auto after = cursor;
            while (after < input.bytes().size() && (input[after] == ' ' || input[after] == '\n' || input[after] == '\r' || input[after] == '\t'))
                ++after;
            if (!object_keys.is_empty() && after < input.bytes().size() && input[after] == ':') {
                auto token = input.substring_view(start, token_end - start);
                auto parsed_key = TRY(JsonValue::from_string(token));
                if (!parsed_key.is_string() || parsed_key.as_string().bytes().size() > 4096)
                    return invalid_override_map();
                auto& keys = object_keys.last();
                auto key = parsed_key.as_string();
                if (keys.contains(key))
                    return invalid_override_map();
                TRY(keys.try_set(move(key)));
            }
            cursor = after;
            continue;
        }
        if (byte == '{') {
            if (object_keys.size() >= 16)
                return invalid_override_map();
            object_keys.append(HashTable<String> {});
        } else if (byte == '}' && !object_keys.is_empty()) {
            object_keys.take_last();
        }
        ++cursor;
    }
    return {};
}

static ErrorOr<NavigatorOverride> parse_override(StringView key, JsonValue const& value)
{
    if (is_header_reserved_key(key))
        return invalid_override_map();
    auto property = property_from_name(key);
    if (!property.has_value() || !value.is_string())
        return invalid_override_map();
    auto text = value.as_string();
    if (text.bytes().size() > NavigatorOverrides::maximum_value_bytes || has_forbidden_controls(text.bytes_as_string_view()))
        return invalid_override_map();

    NavigatorOverrideKind kind = NavigatorOverrideKind::Value;
    if (text == "[delete]"sv)
        kind = NavigatorOverrideKind::Delete;
    else if (text == "empty"sv)
        kind = NavigatorOverrideKind::Empty;
    if (*property == NavigatorOverrideProperty::UserAgentData && kind != NavigatorOverrideKind::Delete)
        return invalid_override_map();
    if (kind != NavigatorOverrideKind::Value)
        text = {};
    return NavigatorOverride { .property = *property, .kind = kind, .value = move(text) };
}

ErrorOr<Vector<NavigatorOverrideEntry>> NavigatorOverrides::parse(StringView input)
{
    if (input.bytes().size() > maximum_document_bytes)
        return invalid_override_map();
    TRY(String::from_utf8(input));
    TRY(reject_duplicate_json_object_keys(input));
    auto root_value = TRY(JsonValue::from_string(input));
    if (!root_value.is_object() || root_value.as_object().size() > maximum_entries)
        return invalid_override_map();

    Vector<NavigatorOverrideEntry> entries;
    entries.ensure_capacity(root_value.as_object().size());
    root_value.as_object().for_each_member([&](String const&, JsonValue const&) { });
    Optional<Error> parse_error;
    root_value.as_object().for_each_member([&](String const& user_agent, JsonValue const& object_value) {
        if (parse_error.has_value())
            return;
        auto user_agent_view = user_agent.bytes_as_string_view();
        if (user_agent_view.is_empty() || user_agent_view.bytes().size() > maximum_user_agent_bytes || has_forbidden_controls(user_agent_view) || !object_value.is_object() || object_value.as_object().size() > maximum_properties_per_entry) {
            parse_error = invalid_override_map();
            return;
        }
        NavigatorOverrideEntry entry {
            .user_agent = user_agent,
            .overrides = {},
        };
        object_value.as_object().for_each_member([&](String const& key, JsonValue const& property_value) {
            if (parse_error.has_value())
                return;
            auto parsed = parse_override(key.bytes_as_string_view(), property_value);
            if (parsed.is_error()) {
                parse_error = parsed.release_error();
                return;
            }
            entry.overrides.append(parsed.release_value());
        });
        if (!parse_error.has_value())
            entries.append(move(entry));
    });
    if (parse_error.has_value())
        return parse_error.release_value();
    return entries;
}

ErrorOr<String> NavigatorOverrides::serialize(ReadonlySpan<NavigatorOverrideEntry> entries)
{
    if (entries.size() > maximum_entries)
        return invalid_override_map();
    JsonObject root;
    HashTable<String> seen_user_agents;
    for (auto const& entry : entries) {
        auto user_agent = entry.user_agent.bytes_as_string_view();
        if (user_agent.is_empty() || user_agent.bytes().size() > maximum_user_agent_bytes || has_forbidden_controls(user_agent) || entry.overrides.size() > maximum_properties_per_entry || seen_user_agents.contains(entry.user_agent))
            return invalid_override_map();
        TRY(seen_user_agents.try_set(entry.user_agent));
        JsonObject properties;
        HashTable<u8> seen_properties;
        for (auto const& override : entry.overrides) {
            auto name = property_name(override.property);
            if (!name.has_value() || seen_properties.contains(static_cast<u8>(override.property)))
                return invalid_override_map();
            TRY(seen_properties.try_set(static_cast<u8>(override.property)));
            String value;
            switch (override.kind) {
            case NavigatorOverrideKind::Value:
                if (override.value == "empty"sv || override.value == "[delete]"sv)
                    return invalid_override_map();
                value = override.value;
                break;
            case NavigatorOverrideKind::Empty:
                if (!override.value.is_empty())
                    return invalid_override_map();
                value = "empty"_string;
                break;
            case NavigatorOverrideKind::Delete:
                if (!override.value.is_empty())
                    return invalid_override_map();
                value = "[delete]"_string;
                break;
            default:
                return invalid_override_map();
            }
            auto value_view = value.bytes_as_string_view();
            if (value_view.bytes().size() > maximum_value_bytes || has_forbidden_controls(value_view))
                return invalid_override_map();
            if (override.property == NavigatorOverrideProperty::UserAgentData && override.kind != NavigatorOverrideKind::Delete)
                return invalid_override_map();
            properties.set(*name, JsonValue(move(value)));
        }
        root.set(entry.user_agent, JsonValue(move(properties)));
    }
    auto serialized = root.serialized();
    if (serialized.bytes().size() > maximum_document_bytes)
        return invalid_override_map();
    return serialized;
}

}
