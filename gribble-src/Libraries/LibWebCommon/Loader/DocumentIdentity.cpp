/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/AllOf.h>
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
    size_t nesting_depth = 0;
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
        if (input[cursor] == '{' || input[cursor] == '[') {
            if (++nesting_depth > DocumentIdentityCodec::maximum_custom_navigator_json_depth + 3)
                return invalid_document_identity();
            if (input[cursor] == '{')
                objects.append(HashTable<String> {});
        } else if (input[cursor] == '}' || input[cursor] == ']') {
            if (nesting_depth > 0)
                --nesting_depth;
            if (input[cursor] == '}' && !objects.is_empty())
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
    case NavigatorScalarProperty::UserAgent:
        return "userAgent"sv;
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
    if (name == "userAgent"sv)
        return NavigatorScalarProperty::UserAgent;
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

static Optional<StringView> custom_action_name(NavigatorCustomPropertyAction action)
{
    switch (action) {
    case NavigatorCustomPropertyAction::Set:
        return "set"sv;
    case NavigatorCustomPropertyAction::Empty:
        return "empty"sv;
    case NavigatorCustomPropertyAction::Delete:
        return "delete"sv;
    }
    return {};
}

static Optional<NavigatorCustomPropertyAction> parse_custom_action(StringView action)
{
    if (action == "set"sv)
        return NavigatorCustomPropertyAction::Set;
    if (action == "empty"sv)
        return NavigatorCustomPropertyAction::Empty;
    if (action == "delete"sv)
        return NavigatorCustomPropertyAction::Delete;
    return {};
}

static bool valid_custom_json_value(JsonValue const& value, size_t depth)
{
    if (depth > DocumentIdentityCodec::maximum_custom_navigator_json_depth)
        return false;
    if (value.is_array()) {
        return all_of(value.as_array().values(), [&](auto const& item) { return valid_custom_json_value(item, depth + 1); });
    }
    if (value.is_object()) {
        bool valid = true;
        value.as_object().for_each_member([&](String const&, JsonValue const& member) {
            if (!valid_custom_json_value(member, depth + 1))
                valid = false;
        });
        return valid;
    }
    return value.is_null() || value.is_bool() || value.is_number() || value.is_string();
}

static bool is_reserved_custom_navigator_property(StringView property)
{
    return property.is_one_of("appVersion"sv, "platform"sv, "vendor"sv, "product"sv, "oscpu"sv, "productSub"sv, "buildID"sv, "userAgent"sv,
        "userAgentData"sv, "type"sv, "protected"sv, "userAgentDataBuilder"sv);
}

ErrorOr<void> DocumentIdentityCodec::validate_custom_navigator_properties(ReadonlySpan<NavigatorCustomPropertyOverride> properties)
{
    if (properties.size() > maximum_custom_navigator_properties)
        return invalid_document_identity();
    HashTable<String> seen;
    JsonArray encoded_properties;
    for (auto const& property : properties) {
        auto name = property.property.bytes_as_string_view();
        if (name.is_empty() || name.bytes().size() > maximum_custom_navigator_property_name_bytes || has_forbidden_controls(name) || is_reserved_custom_navigator_property(name) || seen.contains(property.property))
            return invalid_document_identity();
        TRY(seen.try_set(property.property));
        auto action_name = custom_action_name(property.action);
        if (!action_name.has_value())
            return invalid_document_identity();
        JsonObject encoded_property;
        encoded_property.set("property"sv, property.property);
        encoded_property.set("action"sv, *action_name);
        switch (property.action) {
        case NavigatorCustomPropertyAction::Set:
            if (!valid_custom_json_value(property.value, 1))
                return invalid_document_identity();
            encoded_property.set("value"sv, property.value);
            break;
        case NavigatorCustomPropertyAction::Empty:
        case NavigatorCustomPropertyAction::Delete:
            if (!property.value.is_null())
                return invalid_document_identity();
            break;
        default:
            return invalid_document_identity();
        }
        TRY(encoded_properties.append(move(encoded_property)));
    }
    auto serialized_properties = encoded_properties.serialized();
    if (serialized_properties.bytes().size() > maximum_custom_navigator_properties_bytes)
        return invalid_document_identity();
    return {};
}


static Optional<StringView> compatibility_mode_name(NavigatorCompatibilityMode mode)
{
    switch (mode) {
    case NavigatorCompatibilityMode::Chrome:
        return "chrome"sv;
    case NavigatorCompatibilityMode::Gecko:
        return "gecko"sv;
    case NavigatorCompatibilityMode::WebKit:
        return "webkit"sv;
    }
    return {};
}

static Optional<NavigatorCompatibilityMode> parse_compatibility_mode(StringView name)
{
    if (name == "chrome"sv)
        return NavigatorCompatibilityMode::Chrome;
    if (name == "gecko"sv)
        return NavigatorCompatibilityMode::Gecko;
    if (name == "webkit"sv)
        return NavigatorCompatibilityMode::WebKit;
    return {};
}

static Optional<StringView> client_hints_mode_name(ClientHintsMode mode)
{
    switch (mode) {
    case ClientHintsMode::Derive:
        return "derive"sv;
    case ClientHintsMode::Omit:
        return "omit"sv;
    case ClientHintsMode::Explicit:
        return "explicit"sv;
    }
    return {};
}

static Optional<ClientHintsMode> parse_client_hints_mode(StringView name)
{
    if (name == "derive"sv)
        return ClientHintsMode::Derive;
    if (name == "omit"sv)
        return ClientHintsMode::Omit;
    if (name == "explicit"sv)
        return ClientHintsMode::Explicit;
    return {};
}

static bool is_valid_client_hint_value(String const& value)
{
    // Client hint values are serialized into structured header strings, so they never carry quotes or backslashes.
    if (value.bytes().size() > DocumentIdentityCodec::maximum_client_hint_value_bytes || has_forbidden_controls(value.bytes_as_string_view()))
        return false;
    for (auto byte : value.bytes()) {
        if (byte == '"' || byte == '\\')
            return false;
    }
    return true;
}

static ErrorOr<void> validate_client_hints(DocumentClientHints const& hints)
{
    auto has_values = !hints.brands.is_empty() || !hints.full_version_list.is_empty() || hints.mobile || hints.wow64
        || !hints.platform.is_empty() || !hints.platform_version.is_empty() || !hints.architecture.is_empty() || !hints.bitness.is_empty() || !hints.model.is_empty() || hints.form_factors.has_value();
    switch (hints.mode) {
    case ClientHintsMode::Derive:
    case ClientHintsMode::Omit:
        if (has_values)
            return invalid_document_identity();
        return {};
    case ClientHintsMode::Explicit:
        break;
    default:
        return invalid_document_identity();
    }
    if (hints.brands.size() > DocumentIdentityCodec::maximum_client_hint_brands || hints.full_version_list.size() > DocumentIdentityCodec::maximum_client_hint_brands)
        return invalid_document_identity();
    for (auto const* list : { &hints.brands, &hints.full_version_list }) {
        for (auto const& brand : *list) {
            if (brand.brand.is_empty() || !is_valid_client_hint_value(brand.brand) || !is_valid_client_hint_value(brand.version))
                return invalid_document_identity();
        }
    }
    for (auto const* value : { &hints.platform, &hints.platform_version, &hints.architecture, &hints.bitness, &hints.model }) {
        if (!is_valid_client_hint_value(*value))
            return invalid_document_identity();
    }
    if (hints.form_factors.has_value()) {
        if (hints.brands.is_empty() || hints.form_factors->size() > DocumentIdentityCodec::maximum_form_factors)
            return invalid_document_identity();
        for (auto const& factor : *hints.form_factors) {
            if (factor.is_empty() || !is_valid_client_hint_value(factor))
                return invalid_document_identity();
        }
    }
    return {};
}

static JsonArray serialize_brands(Vector<ClientHintBrand> const& brands)
{
    JsonArray array;
    for (auto const& brand : brands) {
        JsonObject item;
        item.set("brand"sv, brand.brand);
        item.set("version"sv, brand.version);
        array.must_append(move(item));
    }
    return array;
}

static ErrorOr<Vector<ClientHintBrand>> parse_brands(JsonValue const& value)
{
    if (!value.is_array() || value.as_array().size() > DocumentIdentityCodec::maximum_client_hint_brands)
        return invalid_document_identity();
    Vector<ClientHintBrand> brands;
    for (auto const& item_value : value.as_array().values()) {
        if (!item_value.is_object())
            return invalid_document_identity();
        auto const& item = item_value.as_object();
        bool unknown = false;
        item.for_each_member([&](String const& key, JsonValue const&) {
            if (!key.is_one_of("brand"sv, "version"sv))
                unknown = true;
        });
        auto brand = item.get_string("brand"sv);
        auto version = item.get_string("version"sv);
        if (unknown || !brand.has_value() || !version.has_value())
            return invalid_document_identity();
        brands.append({ *brand, *version });
    }
    return brands;
}

static JsonObject serialize_client_hints(DocumentClientHints const& hints)
{
    JsonObject object;
    object.set("mode"sv, *client_hints_mode_name(hints.mode));
    if (hints.mode != ClientHintsMode::Explicit)
        return object;
    object.set("brands"sv, serialize_brands(hints.brands));
    object.set("fullVersionList"sv, serialize_brands(hints.full_version_list));
    object.set("mobile"sv, hints.mobile);
    object.set("platform"sv, hints.platform);
    object.set("platformVersion"sv, hints.platform_version);
    object.set("architecture"sv, hints.architecture);
    object.set("bitness"sv, hints.bitness);
    object.set("model"sv, hints.model);
    object.set("wow64"sv, hints.wow64);
    if (hints.form_factors.has_value()) {
        JsonArray factors;
        for (auto const& factor : *hints.form_factors)
            factors.must_append(JsonValue(factor));
        object.set("formFactors"sv, JsonValue(move(factors)));
    }
    return object;
}

static ErrorOr<DocumentClientHints> parse_client_hints(JsonValue const& value)
{
    if (!value.is_object())
        return invalid_document_identity();
    auto const& object = value.as_object();
    bool unknown = false;
    object.for_each_member([&](String const& key, JsonValue const&) {
        if (!key.is_one_of("mode"sv, "brands"sv, "fullVersionList"sv, "mobile"sv, "platform"sv, "platformVersion"sv, "architecture"sv, "bitness"sv, "model"sv, "wow64"sv, "formFactors"sv))
            unknown = true;
    });
    auto mode_text = object.get_string("mode"sv);
    auto mode = mode_text.has_value() ? parse_client_hints_mode(mode_text->bytes_as_string_view()) : Optional<ClientHintsMode> {};
    if (unknown || !mode.has_value())
        return invalid_document_identity();

    DocumentClientHints hints;
    hints.mode = *mode;
    if (*mode != ClientHintsMode::Explicit) {
        if (object.size() != 1)
            return invalid_document_identity();
        return hints;
    }

    auto brands = object.get("brands"sv);
    auto full_version_list = object.get("fullVersionList"sv);
    auto mobile = object.get_bool("mobile"sv);
    auto wow64 = object.get_bool("wow64"sv);
    if (!brands.has_value() || !full_version_list.has_value() || !mobile.has_value() || !wow64.has_value())
        return invalid_document_identity();
    hints.brands = TRY(parse_brands(*brands));
    hints.full_version_list = TRY(parse_brands(*full_version_list));
    hints.mobile = *mobile;
    hints.wow64 = *wow64;
    auto read_string = [&](StringView key, String& out) -> ErrorOr<void> {
        auto text = object.get_string(key);
        if (!text.has_value())
            return invalid_document_identity();
        out = *text;
        return {};
    };
    TRY(read_string("platform"sv, hints.platform));
    TRY(read_string("platformVersion"sv, hints.platform_version));
    TRY(read_string("architecture"sv, hints.architecture));
    TRY(read_string("bitness"sv, hints.bitness));
    TRY(read_string("model"sv, hints.model));
    if (object.has("formFactors"sv)) {
        auto factors = object.get_array("formFactors"sv);
        if (!factors.has_value() || factors->size() > DocumentIdentityCodec::maximum_form_factors)
            return invalid_document_identity();
        Vector<String> parsed_factors;
        parsed_factors.ensure_capacity(factors->size());
        for (auto const& factor : factors->values()) {
            if (!factor.is_string())
                return invalid_document_identity();
            parsed_factors.append(factor.as_string());
        }
        hints.form_factors = move(parsed_factors);
    }
    return hints;
}

Optional<String> DocumentIdentity::navigator_override(NavigatorScalarProperty property) const
{
    for (auto const& override : navigator_overrides) {
        if (override.property == property && override.action == NavigatorScalarAction::Set)
            return override.value;
    }
    return {};
}

bool DocumentIdentity::deletes_navigator_property(NavigatorScalarProperty property) const
{
    for (auto const& override : navigator_overrides) {
        if (override.property == property && override.action == NavigatorScalarAction::Delete)
            return true;
    }
    return false;
}

ErrorOr<void> DocumentIdentityCodec::validate(DocumentIdentity const& identity)
{
    if (identity.policy_revision == 0 || identity.policy_revision > 0x7fffffffffffffffULL || identity.navigator_overrides.size() > maximum_navigator_overrides)
        return invalid_document_identity();
    TRY(validate_custom_navigator_properties(identity.navigator_custom_properties));
    if (identity.user_agent.has_value()) {
        auto ua = identity.user_agent->bytes_as_string_view();
        if (ua.bytes().size() > maximum_user_agent_bytes || has_forbidden_controls(ua))
            return invalid_document_identity();
    }

    switch (identity.mode) {
    case DocumentIdentityMode::Native:
    case DocumentIdentityMode::Fallback:
        if (identity.user_agent.has_value() || !identity.navigator_overrides.is_empty() || !identity.navigator_custom_properties.is_empty() || identity.compatibility_mode.has_value() || identity.client_hints.mode != ClientHintsMode::Derive)
            return invalid_document_identity();
        break;
    case DocumentIdentityMode::Resolved:
        if (!identity.user_agent.has_value())
            return invalid_document_identity();
        break;
    default:
        return invalid_document_identity();
    }

    if (identity.compatibility_mode.has_value() && !compatibility_mode_name(*identity.compatibility_mode).has_value())
        return invalid_document_identity();
    TRY(validate_client_hints(identity.client_hints));

    HashTable<u8> seen_properties;
    for (auto const& override : identity.navigator_overrides) {
        if (!property_name(override.property).has_value() || seen_properties.contains(static_cast<u8>(override.property)))
            return invalid_document_identity();
        TRY(seen_properties.try_set(static_cast<u8>(override.property)));
        auto maximum_value_bytes = override.property == NavigatorScalarProperty::UserAgent ? maximum_user_agent_bytes : maximum_property_value_bytes;
        if (override.value.bytes().size() > maximum_value_bytes || has_forbidden_controls(override.value.bytes_as_string_view()))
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
    root.set("version"sv, 2);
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
    if (!identity.navigator_custom_properties.is_empty()) {
        JsonArray custom_properties;
        for (auto const& property : identity.navigator_custom_properties) {
            JsonObject item;
            item.set("property"sv, property.property);
            item.set("action"sv, *custom_action_name(property.action));
            if (property.action == NavigatorCustomPropertyAction::Set)
                item.set("value"sv, property.value);
            TRY(custom_properties.append(move(item)));
        }
        root.set("navigatorCustomProperties"sv, move(custom_properties));
    }
    if (identity.compatibility_mode.has_value())
        root.set("compatibilityMode"sv, *compatibility_mode_name(*identity.compatibility_mode));
    if (identity.client_hints.mode != ClientHintsMode::Derive)
        root.set("clientHints"sv, serialize_client_hints(identity.client_hints));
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
        if (!key.is_one_of("version"sv, "policyRevision"sv, "mode"sv, "userAgent"sv, "navigator"sv, "compatibilityMode"sv, "clientHints"sv, "navigatorCustomProperties"sv))
            unknown_root_field = true;
    });
    auto version = root.get_integer<i64>("version"sv);
    auto revision = root.get_integer<i64>("policyRevision"sv);
    auto mode_text = root.get_string("mode"sv);
    auto navigator = root.get_array("navigator"sv);
    auto custom_properties = root.get_array("navigatorCustomProperties"sv);
    auto mode = mode_text.has_value() ? parse_mode(mode_text->bytes_as_string_view()) : Optional<DocumentIdentityMode> {};
    if (unknown_root_field || !version.has_value() || (version.value() != 1 && version.value() != 2) || !revision.has_value() || revision.value() <= 0 || !mode.has_value() || !navigator.has_value() || navigator->size() > maximum_navigator_overrides
        || (version.value() == 1 && root.has("navigatorCustomProperties"sv))
        || (root.has("navigatorCustomProperties"sv) && (!custom_properties.has_value() || custom_properties->size() > maximum_custom_navigator_properties)))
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
    if (custom_properties.has_value()) {
        identity.navigator_custom_properties.ensure_capacity(custom_properties->size());
        for (auto const& value : custom_properties->values()) {
            if (!value.is_object())
                return invalid_document_identity();
            auto const& item = value.as_object();
            bool unknown_item_field = false;
            item.for_each_member([&](String const& key, JsonValue const&) {
                if (!key.is_one_of("property"sv, "action"sv, "value"sv))
                    unknown_item_field = true;
            });
            auto property_name = item.get_string("property"sv);
            auto action_text = item.get_string("action"sv);
            auto action = action_text.has_value() ? parse_custom_action(action_text->bytes_as_string_view()) : Optional<NavigatorCustomPropertyAction> {};
            if (unknown_item_field || !property_name.has_value() || !action.has_value())
                return invalid_document_identity();
            if (*action == NavigatorCustomPropertyAction::Set) {
                auto property_value = item.get("value"sv);
                if (!property_value.has_value())
                    return invalid_document_identity();
                identity.navigator_custom_properties.append({ *property_name, *action, *property_value });
            } else {
                if (item.has("value"sv))
                    return invalid_document_identity();
                identity.navigator_custom_properties.append({ *property_name, *action, JsonValue {} });
            }
        }
    }
    if (root.has("compatibilityMode"sv)) {
        auto text = root.get_string("compatibilityMode"sv);
        auto mode = text.has_value() ? parse_compatibility_mode(text->bytes_as_string_view()) : Optional<NavigatorCompatibilityMode> {};
        if (!mode.has_value())
            return invalid_document_identity();
        identity.compatibility_mode = *mode;
    }
    if (auto client_hints = root.get("clientHints"sv); client_hints.has_value()) {
        identity.client_hints = TRY(parse_client_hints(*client_hints));
        if (identity.client_hints.mode == ClientHintsMode::Derive)
            return invalid_document_identity();
    }
    TRY(validate(identity));
    return identity;
}

}
