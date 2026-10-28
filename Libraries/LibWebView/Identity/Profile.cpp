/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/CharacterTypes.h>
#include <AK/Checked.h>
#include <AK/HashTable.h>
#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <AK/StringBuilder.h>
#include <LibWebView/Identity/Profile.h>
#include <LibWebView/UserAgent.h>

namespace WebView {

static constexpr u32 PROFILE_DOCUMENT_VERSION = 1;
static constexpr size_t MAX_DOCUMENT_BYTES = 8 * 1024 * 1024;
static constexpr size_t MAX_PROFILE_BYTES = 64 * 1024;
static constexpr size_t MAX_PROFILES = 4096;
static constexpr size_t MAX_ID_BYTES = 128;
static constexpr size_t MAX_LABEL_BYTES = 256;
static constexpr size_t MAX_GROUP_BYTES = 128;
static constexpr size_t MAX_BADGE_BYTES = 128;
static constexpr size_t MAX_USER_AGENT_BYTES = 4096;
static constexpr size_t MAX_PROPERTY_BYTES = 1024;
static constexpr size_t MAX_BRANDS = 32;
static constexpr size_t MAX_BRAND_NAME_BYTES = 256;
static constexpr size_t MAX_BRAND_VERSION_BYTES = 128;

static Error invalid_profile_document()
{
    return Error::from_string_literal("Invalid identity profile document");
}

static bool has_forbidden_controls(StringView value)
{
    for (auto byte : value.bytes()) {
        if (byte < 0x20 || byte == 0x7f)
            return true;
    }
    return false;
}

static bool valid_text(StringView value, size_t maximum_bytes)
{
    return value.bytes().size() <= maximum_bytes && !has_forbidden_controls(value);
}

static bool valid_id(StringView id)
{
    auto is_lowercase = [](u8 byte) { return byte >= 'a' && byte <= 'z'; };
    if (id.is_empty() || id.bytes().size() > MAX_ID_BYTES || (!is_lowercase(id[0]) && !is_ascii_digit(id[0])))
        return false;
    for (auto byte : id.bytes()) {
        if (!is_lowercase(byte) && !is_ascii_digit(byte) && byte != '-')
            return false;
    }
    return true;
}

static ErrorOr<void> reject_unknown_fields(JsonObject const& object, ReadonlySpan<StringView> allowed)
{
    bool unknown = false;
    object.for_each_member([&](String const& key, JsonValue const&) {
        if (!allowed.contains_slow(key))
            unknown = true;
    });
    if (unknown)
        return invalid_profile_document();
    return {};
}

static ErrorOr<String> required_string(JsonObject const& object, StringView key, size_t maximum_bytes, bool require_nonempty = true)
{
    auto value = object.get_string(key);
    if (!value.has_value() || (require_nonempty && value->is_empty()) || !valid_text(*value, maximum_bytes))
        return invalid_profile_document();
    return *value;
}

static ErrorOr<Optional<String>> optional_string(JsonObject const& object, StringView key, size_t maximum_bytes)
{
    if (!object.has(key))
        return Optional<String> {};
    auto value = object.get_string(key);
    if (!value.has_value() || !valid_text(*value, maximum_bytes))
        return invalid_profile_document();
    return Optional<String> { *value };
}

static ErrorOr<Optional<bool>> optional_bool(JsonObject const& object, StringView key)
{
    if (!object.has(key))
        return Optional<bool> {};
    auto value = object.get_bool(key);
    if (!value.has_value())
        return invalid_profile_document();
    return Optional<bool> { value.value() };
}

static Optional<StringView> mode_to_string(IdentityProfileMode mode)
{
    switch (mode) {
    case IdentityProfileMode::Native: return "native"sv;
    case IdentityProfileMode::Replace: return "replace"sv;
    case IdentityProfileMode::Append: return "append"sv;
    case IdentityProfileMode::Empty: return "empty"sv;
    }
    return {};
}

static Optional<IdentityProfileMode> mode_from_string(StringView mode)
{
    if (mode == "native"sv) return IdentityProfileMode::Native;
    if (mode == "replace"sv) return IdentityProfileMode::Replace;
    if (mode == "append"sv) return IdentityProfileMode::Append;
    if (mode == "empty"sv) return IdentityProfileMode::Empty;
    return {};
}

static Optional<StringView> compatibility_mode_to_string(Web::NavigatorCompatibilityMode mode)
{
    switch (mode) {
    case Web::NavigatorCompatibilityMode::Chrome: return "chrome"sv;
    case Web::NavigatorCompatibilityMode::Gecko: return "gecko"sv;
    case Web::NavigatorCompatibilityMode::WebKit: return "webkit"sv;
    }
    return {};
}

static Optional<Web::NavigatorCompatibilityMode> compatibility_mode_from_string(StringView mode)
{
    if (mode == "chrome"sv) return Web::NavigatorCompatibilityMode::Chrome;
    if (mode == "gecko"sv) return Web::NavigatorCompatibilityMode::Gecko;
    if (mode == "webkit"sv) return Web::NavigatorCompatibilityMode::WebKit;
    return {};
}

static void serialize_brand_array(JsonObject& object, StringView key, Optional<Vector<IdentityProfileBrand>> const& brands)
{
    if (!brands.has_value())
        return;
    JsonArray array;
    for (auto const& brand : *brands) {
        JsonObject value;
        value.set("name"sv, brand.name);
        value.set("version"sv, brand.version);
        array.must_append(JsonValue(move(value)));
    }
    object.set(key, JsonValue(move(array)));
}

static ErrorOr<Optional<Vector<IdentityProfileBrand>>> parse_brand_array(JsonObject const& object, StringView key)
{
    if (!object.has(key))
        return Optional<Vector<IdentityProfileBrand>> {};
    auto array = object.get_array(key);
    if (!array.has_value() || array->size() > MAX_BRANDS)
        return invalid_profile_document();

    Vector<IdentityProfileBrand> brands;
    brands.ensure_capacity(array->size());
    for (auto const& value : array->values()) {
        if (!value.is_object())
            return invalid_profile_document();
        auto const& brand_object = value.as_object();
        static constexpr StringView allowed[] = { "name"sv, "version"sv };
        TRY(reject_unknown_fields(brand_object, allowed));
        auto name = required_string(brand_object, "name"sv, MAX_BRAND_NAME_BYTES);
        auto version = required_string(brand_object, "version"sv, MAX_BRAND_VERSION_BYTES);
        if (name.is_error() || version.is_error())
            return invalid_profile_document();
        brands.append({ name.release_value(), version.release_value() });
    }
    return Optional<Vector<IdentityProfileBrand>> { move(brands) };
}

static void set_optional_string(JsonObject& object, StringView key, Optional<String> const& value)
{
    if (value.has_value())
        object.set(key, JsonValue(*value));
}

static void set_optional_bool(JsonObject& object, StringView key, Optional<bool> value)
{
    if (value.has_value())
        object.set(key, JsonValue(value.value()));
}

static JsonObject serialize_profile(IdentityProfile const& profile)
{
    JsonObject object;
    object.set("id"sv, JsonValue(profile.id));
    object.set("label"sv, JsonValue(profile.label));
    object.set("group"sv, JsonValue(profile.group));
    if (profile.badge.has_value())
        object.set("badge"sv, JsonValue(*profile.badge));
    object.set("mode"sv, JsonValue(*mode_to_string(profile.mode)));
    set_optional_string(object, "userAgent"sv, profile.user_agent);

    if (profile.navigator.has_value()) {
        JsonObject navigator;
        set_optional_string(navigator, "appVersion"sv, profile.navigator->app_version);
        set_optional_string(navigator, "platform"sv, profile.navigator->platform);
        set_optional_string(navigator, "vendor"sv, profile.navigator->vendor);
        set_optional_string(navigator, "product"sv, profile.navigator->product);
        set_optional_string(navigator, "oscpu"sv, profile.navigator->oscpu);
        object.set("navigator"sv, JsonValue(move(navigator)));
    }
    if (profile.client_hints.has_value()) {
        JsonObject hints;
        serialize_brand_array(hints, "brands"sv, profile.client_hints->brands);
        serialize_brand_array(hints, "fullVersionList"sv, profile.client_hints->full_version_list);
        set_optional_bool(hints, "mobile"sv, profile.client_hints->mobile);
        set_optional_string(hints, "platform"sv, profile.client_hints->platform);
        set_optional_string(hints, "platformVersion"sv, profile.client_hints->platform_version);
        set_optional_string(hints, "architecture"sv, profile.client_hints->architecture);
        set_optional_string(hints, "bitness"sv, profile.client_hints->bitness);
        set_optional_string(hints, "model"sv, profile.client_hints->model);
        set_optional_bool(hints, "wow64"sv, profile.client_hints->wow64);
        object.set("clientHints"sv, JsonValue(move(hints)));
    }
    if (profile.compatibility_mode.has_value())
        object.set("compatibilityMode"sv, JsonValue(*compatibility_mode_to_string(*profile.compatibility_mode)));
    return object;
}

static ErrorOr<IdentityProfile> parse_profile(JsonValue const& value)
{
    if (!value.is_object())
        return invalid_profile_document();
    auto const& object = value.as_object();
    static constexpr StringView allowed[] = { "id"sv, "label"sv, "group"sv, "badge"sv, "mode"sv, "userAgent"sv, "navigator"sv, "clientHints"sv, "compatibilityMode"sv };
    TRY(reject_unknown_fields(object, allowed));

    IdentityProfile profile;
    profile.id = TRY(required_string(object, "id"sv, MAX_ID_BYTES));
    profile.label = TRY(required_string(object, "label"sv, MAX_LABEL_BYTES));
    profile.group = TRY(required_string(object, "group"sv, MAX_GROUP_BYTES));
    if (!valid_id(profile.id))
        return invalid_profile_document();
    profile.badge = TRY(optional_string(object, "badge"sv, MAX_BADGE_BYTES));
    auto mode_text = TRY(required_string(object, "mode"sv, 16));
    auto mode = mode_from_string(mode_text);
    if (!mode.has_value())
        return invalid_profile_document();
    profile.mode = mode.value();
    profile.user_agent = TRY(optional_string(object, "userAgent"sv, MAX_USER_AGENT_BYTES));
    if ((profile.mode == IdentityProfileMode::Native || profile.mode == IdentityProfileMode::Empty) && profile.user_agent.has_value())
        return invalid_profile_document();
    if ((profile.mode == IdentityProfileMode::Replace || profile.mode == IdentityProfileMode::Append) && !profile.user_agent.has_value())
        return invalid_profile_document();

    if (object.has("navigator"sv)) {
        auto navigator_object = object.get_object("navigator"sv);
        if (!navigator_object.has_value())
            return invalid_profile_document();
        static constexpr StringView navigator_allowed[] = { "appVersion"sv, "platform"sv, "vendor"sv, "product"sv, "oscpu"sv };
        TRY(reject_unknown_fields(*navigator_object, navigator_allowed));
        IdentityNavigatorProperties properties;
        properties.app_version = TRY(optional_string(*navigator_object, "appVersion"sv, MAX_PROPERTY_BYTES));
        properties.platform = TRY(optional_string(*navigator_object, "platform"sv, MAX_PROPERTY_BYTES));
        properties.vendor = TRY(optional_string(*navigator_object, "vendor"sv, MAX_PROPERTY_BYTES));
        properties.product = TRY(optional_string(*navigator_object, "product"sv, MAX_PROPERTY_BYTES));
        properties.oscpu = TRY(optional_string(*navigator_object, "oscpu"sv, MAX_PROPERTY_BYTES));
        profile.navigator = move(properties);
    }

    if (object.has("clientHints"sv)) {
        auto hints_object = object.get_object("clientHints"sv);
        if (!hints_object.has_value())
            return invalid_profile_document();
        static constexpr StringView hints_allowed[] = { "brands"sv, "fullVersionList"sv, "mobile"sv, "platform"sv, "platformVersion"sv, "architecture"sv, "bitness"sv, "model"sv, "wow64"sv };
        TRY(reject_unknown_fields(*hints_object, hints_allowed));
        IdentityClientHints hints;
        hints.brands = TRY(parse_brand_array(*hints_object, "brands"sv));
        hints.full_version_list = TRY(parse_brand_array(*hints_object, "fullVersionList"sv));
        hints.mobile = TRY(optional_bool(*hints_object, "mobile"sv));
        hints.platform = TRY(optional_string(*hints_object, "platform"sv, MAX_PROPERTY_BYTES));
        hints.platform_version = TRY(optional_string(*hints_object, "platformVersion"sv, MAX_PROPERTY_BYTES));
        hints.architecture = TRY(optional_string(*hints_object, "architecture"sv, MAX_PROPERTY_BYTES));
        hints.bitness = TRY(optional_string(*hints_object, "bitness"sv, MAX_PROPERTY_BYTES));
        hints.model = TRY(optional_string(*hints_object, "model"sv, MAX_PROPERTY_BYTES));
        hints.wow64 = TRY(optional_bool(*hints_object, "wow64"sv));
        profile.client_hints = move(hints);
    }

    if (object.has("compatibilityMode"sv)) {
        auto mode_value = object.get_string("compatibilityMode"sv);
        if (!mode_value.has_value())
            return invalid_profile_document();
        profile.compatibility_mode = compatibility_mode_from_string(*mode_value);
        if (!profile.compatibility_mode.has_value())
            return invalid_profile_document();
    }
    return profile;
}

static ErrorOr<void> validate_profile(IdentityProfile const& profile)
{
    if (!valid_id(profile.id) || !valid_text(profile.label, MAX_LABEL_BYTES) || profile.label.is_empty()
        || !valid_text(profile.group, MAX_GROUP_BYTES) || profile.group.is_empty())
        return invalid_profile_document();
    if (profile.badge.has_value() && !valid_text(*profile.badge, MAX_BADGE_BYTES))
        return invalid_profile_document();
    if (!mode_to_string(profile.mode).has_value())
        return invalid_profile_document();
    if ((profile.mode == IdentityProfileMode::Native || profile.mode == IdentityProfileMode::Empty) && profile.user_agent.has_value())
        return invalid_profile_document();
    if ((profile.mode == IdentityProfileMode::Replace || profile.mode == IdentityProfileMode::Append) && !profile.user_agent.has_value())
        return invalid_profile_document();
    if (profile.user_agent.has_value() && !valid_text(*profile.user_agent, MAX_USER_AGENT_BYTES))
        return invalid_profile_document();
    if (profile.compatibility_mode.has_value() && !compatibility_mode_to_string(*profile.compatibility_mode).has_value())
        return invalid_profile_document();

    auto validate_optional_property = [](Optional<String> const& value) {
        return !value.has_value() || valid_text(*value, MAX_PROPERTY_BYTES);
    };
    if (profile.navigator.has_value()) {
        auto const& navigator = *profile.navigator;
        if (!validate_optional_property(navigator.app_version) || !validate_optional_property(navigator.platform)
            || !validate_optional_property(navigator.vendor) || !validate_optional_property(navigator.product) || !validate_optional_property(navigator.oscpu))
            return invalid_profile_document();
    }
    if (profile.client_hints.has_value()) {
        auto const& hints = *profile.client_hints;
        if (!validate_optional_property(hints.platform) || !validate_optional_property(hints.platform_version)
            || !validate_optional_property(hints.architecture) || !validate_optional_property(hints.bitness) || !validate_optional_property(hints.model))
            return invalid_profile_document();
        auto validate_brands = [](Optional<Vector<IdentityProfileBrand>> const& brands) {
            if (!brands.has_value())
                return true;
            if (brands->size() > MAX_BRANDS)
                return false;
            for (auto const& brand : *brands) {
                if (brand.name.is_empty() || !valid_text(brand.name, MAX_BRAND_NAME_BYTES) || brand.version.is_empty() || !valid_text(brand.version, MAX_BRAND_VERSION_BYTES))
                    return false;
            }
            return true;
        };
        if (!validate_brands(hints.brands) || !validate_brands(hints.full_version_list))
            return invalid_profile_document();
    }
    auto encoded = serialize_profile(profile).serialized();
    if (encoded.bytes().size() > MAX_PROFILE_BYTES)
        return invalid_profile_document();
    return {};
}

static String stable_id_for_preset(StringView label)
{
    StringBuilder builder;
    bool pending_separator = false;
    for (auto byte : label.bytes()) {
        if (is_ascii_alphanumeric(byte)) {
            if (pending_separator && !builder.is_empty())
                builder.append('-');
            builder.append(to_ascii_lowercase(byte));
            pending_separator = false;
        } else {
            pending_separator = true;
        }
    }
    return MUST(builder.to_string());
}

Vector<IdentityProfile> seed_identity_profiles()
{
    Vector<IdentityProfile> profiles;
    profiles.ensure_capacity(user_agents.size());
    for (auto const& user_agent : user_agents) {
        auto label = MUST(String::from_utf8(user_agent.key));
        profiles.append({
            .id = stable_id_for_preset(user_agent.key),
            .label = move(label),
            .group = MUST(String::from_utf8(user_agent.key.substring_view(0, user_agent.key.find(' ').value_or(user_agent.key.length())))),
            .badge = {},
            .mode = IdentityProfileMode::Replace,
            .user_agent = MUST(String::from_utf8(user_agent.value)),
            .navigator = {},
            .client_hints = {},
            .compatibility_mode = {},
        });
    }
    return profiles;
}

ErrorOr<String> serialize_identity_profiles(ReadonlySpan<IdentityProfile> profiles)
{
    if (profiles.size() > MAX_PROFILES)
        return invalid_profile_document();
    JsonArray array;
    HashTable<String> seen_ids;
    Checked<size_t> estimated_document_size = 64;
    for (auto const& profile : profiles) {
        TRY(validate_profile(profile));
        if (seen_ids.contains(profile.id))
            return invalid_profile_document();
        TRY(seen_ids.try_set(profile.id));
        auto serialized_profile = serialize_profile(profile);
        auto encoded_profile = serialized_profile.serialized();
        estimated_document_size += encoded_profile.bytes().size() + 1;
        if (estimated_document_size.has_overflow() || estimated_document_size.value() > MAX_DOCUMENT_BYTES)
            return invalid_profile_document();
        TRY(array.append(JsonValue(move(serialized_profile))));
    }
    JsonObject root;
    root.set("version"sv, PROFILE_DOCUMENT_VERSION);
    root.set("profiles"sv, JsonValue(move(array)));
    auto serialized = root.serialized();
    if (serialized.bytes().size() > MAX_DOCUMENT_BYTES)
        return invalid_profile_document();
    return serialized;
}

ErrorOr<Vector<IdentityProfile>> parse_identity_profiles(StringView serialized)
{
    if (serialized.bytes().size() > MAX_DOCUMENT_BYTES)
        return invalid_profile_document();
    auto root_value = TRY(JsonValue::from_string(serialized));
    if (!root_value.is_object())
        return invalid_profile_document();
    auto const& root = root_value.as_object();
    static constexpr StringView root_allowed[] = { "version"sv, "profiles"sv };
    TRY(reject_unknown_fields(root, root_allowed));
    auto version = root.get_integer<u32>("version"sv);
    auto profiles_array = root.get_array("profiles"sv);
    if (!version.has_value() || version.value() != PROFILE_DOCUMENT_VERSION || !profiles_array.has_value() || profiles_array->size() > MAX_PROFILES)
        return invalid_profile_document();

    Vector<IdentityProfile> profiles;
    profiles.ensure_capacity(profiles_array->size());
    HashTable<String> seen_ids;
    for (auto const& value : profiles_array->values()) {
        auto profile_serialized = value.serialized();
        if (profile_serialized.bytes().size() > MAX_PROFILE_BYTES)
            return invalid_profile_document();
        auto profile = TRY(parse_profile(value));
        TRY(validate_profile(profile));
        if (seen_ids.contains(profile.id))
            return invalid_profile_document();
        TRY(seen_ids.try_set(profile.id));
        profiles.append(move(profile));
    }
    return profiles;
}

}
