/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/HashTable.h>
#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <LibWebCommon/Loader/DocumentIdentity.h>

namespace Web::Identity {

static Error invalid_document_identity()
{
    return Error::from_string_literal("Invalid document identity snapshot");
}

static ErrorOr<void> reject_duplicate_json_keys(StringView input)
{
    Vector<HashTable<String>> objects;
    size_t cursor = 0;
    while (cursor < input.bytes().size()) {
        if (input[cursor] == '"') {
            auto start = cursor++;
            bool escaped = false;
            while (cursor < input.bytes().size()) {
                auto byte = input[cursor++];
                if (escaped) {
                    escaped = false;
                    continue;
                }
                if (byte == '\\') {
                    escaped = true;
                    continue;
                }
                if (byte == '"')
                    break;
            }
            auto token_end = cursor;
            auto after = cursor;
            while (after < input.bytes().size() && (input[after] == ' ' || input[after] == '\n' || input[after] == '\r' || input[after] == '\t'))
                ++after;
            if (!objects.is_empty() && after < input.bytes().size() && input[after] == ':') {
                auto parsed_key = TRY(JsonValue::from_string(input.substring_view(start, token_end - start)));
                if (!parsed_key.is_string())
                    return invalid_document_identity();
                auto key = parsed_key.as_string();
                auto& keys = objects.last();
                if (keys.contains(key))
                    return invalid_document_identity();
                TRY(keys.try_set(move(key)));
            }
            cursor = after;
            continue;
        }
        if (input[cursor] == '{') {
            if (objects.size() >= 8)
                return invalid_document_identity();
            objects.append(HashTable<String> {});
        } else if (input[cursor] == '}' && !objects.is_empty()) {
            objects.take_last();
        }
        ++cursor;
    }
    return {};
}

static bool has_forbidden_controls(StringView value)
{
    for (auto byte : value.bytes()) {
        if (byte < 0x20 || byte == 0x7f)
            return true;
    }
    return false;
}

static Optional<StringView> mode_name(DocumentIdentityMode mode)
{
    switch (mode) {
    case DocumentIdentityMode::Native:
        return "native"sv;
    case DocumentIdentityMode::Resolved:
        return "resolved"sv;
    case DocumentIdentityMode::Fallback:
        return "fallback"sv;
    }
    return {};
}

static Optional<DocumentIdentityMode> parse_mode(StringView name)
{
    if (name == "native"sv)
        return DocumentIdentityMode::Native;
    if (name == "resolved"sv)
        return DocumentIdentityMode::Resolved;
    if (name == "fallback"sv)
        return DocumentIdentityMode::Fallback;
    return {};
}

static Optional<StringView> property_name(NavigatorScalarProperty property)
{
    switch (property) {
    case NavigatorScalarProperty::AppVersion:
        return "appVersion"sv;
    case NavigatorScalarProperty::Platform:
        return "platform"sv;
    case NavigatorScalarProperty::Vendor:
        return "vendor"sv;
    case NavigatorScalarProperty::Product:
        return "product"sv;
    case NavigatorScalarProperty::Oscpu:
        return "oscpu"sv;
    case NavigatorScalarProperty::ProductSub:
        return "productSub"sv;
    case NavigatorScalarProperty::BuildID:
        return "buildID"sv;
    }
    return {};
}

static Optional<NavigatorScalarProperty> parse_property(StringView name)
{
    if (name == "appVersion"sv)
        return NavigatorScalarProperty::AppVersion;
    if (name == "platform"sv)
        return NavigatorScalarProperty::Platform;
    if (name == "vendor"sv)
        return NavigatorScalarProperty::Vendor;
    if (name == "product"sv)
        return NavigatorScalarProperty::Product;
    if (name == "oscpu"sv)
        return NavigatorScalarProperty::Oscpu;
    if (name == "productSub"sv)
        return NavigatorScalarProperty::ProductSub;
    if (name == "buildID"sv)
        return NavigatorScalarProperty::BuildID;
    return {};
}

static Optional<StringView> action_name(NavigatorScalarAction action)
{
    switch (action) {
    case NavigatorScalarAction::Set:
        return "set"sv;
    case NavigatorScalarAction::Delete:
        return "delete"sv;
    }
    return {};
}

static Optional<NavigatorScalarAction> parse_action(StringView action)
{
    if (action == "set"sv)
        return NavigatorScalarAction::Set;
    if (action == "delete"sv)
        return NavigatorScalarAction::Delete;
    return {};
}

ErrorOr<void> DocumentIdentityCodec::validate(DocumentIdentity const& identity)
{
    if (identity.policy_revision == 0 || identity.policy_revision > 0x7fffffffffffffffULL || identity.navigator_overrides.size() > maximum_navigator_overrides)
        return invalid_document_identity();
    if (identity.user_agent.has_value()) {
        auto ua = identity.user_agent->bytes_as_string_view();
        if (ua.bytes().size() > maximum_user_agent_bytes || has_forbidden_controls(ua))
            return invalid_document_identity();
    }

    switch (identity.mode) {
    case DocumentIdentityMode::Native:
    case DocumentIdentityMode::Fallback:
        if (identity.user_agent.has_value() || !identity.navigator_overrides.is_empty())
            return invalid_document_identity();
        break;
    case DocumentIdentityMode::Resolved:
        if (!identity.user_agent.has_value())
            return invalid_document_identity();
        break;
    default:
        return invalid_document_identity();
    }

    HashTable<u8> seen_properties;
    for (auto const& override : identity.navigator_overrides) {
        if (!property_name(override.property).has_value() || seen_properties.contains(static_cast<u8>(override.property)))
            return invalid_document_identity();
        TRY(seen_properties.try_set(static_cast<u8>(override.property)));
        if (override.value.bytes().size() > maximum_property_value_bytes || has_forbidden_controls(override.value.bytes_as_string_view()))
            return invalid_document_identity();
        switch (override.action) {
        case NavigatorScalarAction::Set:
            break;
        case NavigatorScalarAction::Delete:
            if (!override.value.is_empty())
                return invalid_document_identity();
            break;
        default:
            return invalid_document_identity();
        }
    }
    return {};
}

ErrorOr<String> DocumentIdentityCodec::encode(DocumentIdentity const& identity)
{
    TRY(validate(identity));
    JsonObject root;
    root.set("version"sv, 1);
    root.set("policyRevision"sv, static_cast<i64>(identity.policy_revision));
    root.set("mode"sv, *mode_name(identity.mode));
    if (identity.user_agent.has_value())
        root.set("userAgent"sv, *identity.user_agent);
    JsonArray overrides;
    for (auto const& override : identity.navigator_overrides) {
        JsonObject item;
        item.set("property"sv, *property_name(override.property));
        item.set("action"sv, *action_name(override.action));
        if (override.action == NavigatorScalarAction::Set)
            item.set("value"sv, override.value);
        TRY(overrides.append(move(item)));
    }
    root.set("navigator"sv, move(overrides));
    auto serialized = root.serialized();
    if (serialized.bytes().size() > maximum_document_bytes)
        return invalid_document_identity();
    return serialized;
}

ErrorOr<DocumentIdentity> DocumentIdentityCodec::decode(StringView serialized)
{
    if (serialized.is_empty() || serialized.bytes().size() > maximum_document_bytes)
        return invalid_document_identity();
    TRY(String::from_utf8(serialized));
    TRY(reject_duplicate_json_keys(serialized));
    auto parsed = TRY(JsonValue::from_string(serialized));
    if (!parsed.is_object())
        return invalid_document_identity();
    auto const& root = parsed.as_object();
    bool unknown_root_field = false;
    root.for_each_member([&](String const& key, JsonValue const&) {
        if (!key.is_one_of("version"sv, "policyRevision"sv, "mode"sv, "userAgent"sv, "navigator"sv))
            unknown_root_field = true;
    });
    auto version = root.get_integer<i64>("version"sv);
    auto revision = root.get_integer<i64>("policyRevision"sv);
    auto mode_text = root.get_string("mode"sv);
    auto navigator = root.get_array("navigator"sv);
    auto mode = mode_text.has_value() ? parse_mode(mode_text->bytes_as_string_view()) : Optional<DocumentIdentityMode> {};
    if (unknown_root_field || !version.has_value() || version.value() != 1 || !revision.has_value() || revision.value() <= 0 || !mode.has_value() || !navigator.has_value() || navigator->size() > maximum_navigator_overrides)
        return invalid_document_identity();

    DocumentIdentity identity;
    identity.policy_revision = static_cast<u64>(revision.value());
    identity.mode = *mode;
    if (root.has("userAgent"sv)) {
        auto user_agent = root.get_string("userAgent"sv);
        if (!user_agent.has_value())
            return invalid_document_identity();
        identity.user_agent = *user_agent;
    }
    identity.navigator_overrides.ensure_capacity(navigator->size());
    for (auto const& value : navigator->values()) {
        if (!value.is_object())
            return invalid_document_identity();
        auto const& item = value.as_object();
        bool unknown_item_field = false;
        item.for_each_member([&](String const& key, JsonValue const&) {
            if (!key.is_one_of("property"sv, "action"sv, "value"sv))
                unknown_item_field = true;
        });
        auto property_text = item.get_string("property"sv);
        auto action_text = item.get_string("action"sv);
        auto property = property_text.has_value() ? parse_property(property_text->bytes_as_string_view()) : Optional<NavigatorScalarProperty> {};
        auto action = action_text.has_value() ? parse_action(action_text->bytes_as_string_view()) : Optional<NavigatorScalarAction> {};
        if (unknown_item_field || !property.has_value() || !action.has_value())
            return invalid_document_identity();
        String property_value;
        if (*action == NavigatorScalarAction::Set) {
            auto value_text = item.get_string("value"sv);
            if (!value_text.has_value())
                return invalid_document_identity();
            property_value = *value_text;
        } else if (item.has("value"sv)) {
            return invalid_document_identity();
        }
        identity.navigator_overrides.append({ *property, *action, move(property_value) });
    }
    TRY(validate(identity));
    return identity;
}

}
