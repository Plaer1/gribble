/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/CharacterTypes.h>
#include <AK/HashTable.h>
#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <AK/StringBuilder.h>
#include <LibURL/Parser.h>
#include <LibWebView/Identity/GoogleConfiguration.h>

namespace WebView {

static Error invalid_google_configuration()
{
    return Error::from_string_literal("Invalid Google identity configuration");
}

// JsonObject stores one value per key, so reject duplicate member names before parsing
// the full document. Decode each candidate key token so escaped-equivalent names collide.
static ErrorOr<void> reject_duplicate_json_keys(StringView input)
{
    Vector<HashTable<String>> object_keys;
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
            if (!object_keys.is_empty() && after < input.bytes().size() && input[after] == ':') {
                // Valid decoded member names are capped at 256 bytes by validate_json_tree.
                // The 6:1 bound admits any such key encoded with JSON unicode escapes.
                constexpr size_t maximum_raw_key_token_bytes = 6 * 256 + 2;
                if (token_end - start > maximum_raw_key_token_bytes)
                    return invalid_google_configuration();
                auto parsed_key = TRY(JsonValue::from_string(input.substring_view(start, token_end - start)));
                if (!parsed_key.is_string() || parsed_key.as_string().bytes().size() > 256)
                    return invalid_google_configuration();
                auto& keys = object_keys.last();
                auto key = parsed_key.as_string();
                if (keys.contains(key))
                    return invalid_google_configuration();
                TRY(keys.try_set(move(key)));
            }
            cursor = after;
            continue;
        }
        if (input[cursor] == '{') {
            if (object_keys.size() >= GoogleIdentityConfiguration::maximum_nesting_depth)
                return invalid_google_configuration();
            object_keys.append(HashTable<String> {});
        } else if (input[cursor] == '}' && !object_keys.is_empty()) {
            object_keys.take_last();
        }
        ++cursor;
    }
    return {};
}

static bool has_control_characters(StringView text)
{
    for (auto byte : text.bytes()) {
        if (byte < 0x20 || byte == 0x7f)
            return true;
    }
    return false;
}

static ErrorOr<void> add_diagnostic(Vector<GoogleIdentityDiagnostic>& diagnostics, GoogleIdentityDiagnosticKind kind, StringView path, StringView message)
{
    if (diagnostics.size() < GoogleIdentityConfiguration::maximum_diagnostics - 1) {
        diagnostics.append({ kind, TRY(String::from_utf8(path)), TRY(String::from_utf8(message)), 0 });
    } else if (diagnostics.size() == GoogleIdentityConfiguration::maximum_diagnostics - 1) {
        diagnostics.append({ GoogleIdentityDiagnosticKind::DiagnosticsTruncated, "diagnostics"_string, "Additional diagnostics were omitted"_string, 1 });
    } else {
        ++diagnostics.last().omitted_diagnostic_count;
    }
    return {};
}

static ErrorOr<void> diagnose_unknown_fields(JsonObject const& object, ReadonlySpan<StringView> known_fields, StringView path, Vector<GoogleIdentityDiagnostic>& diagnostics)
{
    ErrorOr<void> result;
    object.for_each_member([&](String const& key, JsonValue const&) {
        if (result.is_error())
            return;
        if (known_fields.contains_slow(key))
            return;
        auto unknown_path = String::formatted("{}.{}", path, key);
        if (unknown_path.is_error()) {
            result = unknown_path.release_error();
            return;
        }
        result = add_diagnostic(diagnostics, GoogleIdentityDiagnosticKind::UnknownField, unknown_path.value(), "Unknown field preserved without interpretation"sv);
    });
    return result;
}

static ErrorOr<void> validate_json_tree(JsonValue const& value, size_t depth, size_t& node_count)
{
    if (depth > GoogleIdentityConfiguration::maximum_nesting_depth || ++node_count > 100'000)
        return invalid_google_configuration();
    if (value.is_string()) {
        if (value.as_string().bytes().size() > GoogleIdentityConfiguration::maximum_string_bytes)
            return invalid_google_configuration();
        return {};
    }
    if (value.is_array()) {
        auto const& array = value.as_array();
        if (array.size() > 20'000)
            return invalid_google_configuration();
        for (auto const& child : array.values())
            TRY(validate_json_tree(child, depth + 1, node_count));
        return {};
    }
    if (value.is_object()) {
        auto const& object = value.as_object();
        if (object.size() > 20'000)
            return invalid_google_configuration();
        Optional<Error> key_error;
        object.for_each_member([&](String const& key, JsonValue const& child) {
            if (key.bytes().size() > 256 || has_control_characters(key)) {
                key_error = invalid_google_configuration();
                return;
            }
            if (!key_error.has_value()) {
                if (auto result = validate_json_tree(child, depth + 1, node_count); result.is_error())
                    key_error = result.release_error();
            }
        });
        if (key_error.has_value())
            return key_error.release_value();
    }
    return {};
}

static ErrorOr<void> check_document_depth(StringView source)
{
    size_t depth = 0;
    bool inside_string = false;
    bool escaped = false;
    for (auto ch : source.bytes()) {
        if (inside_string) {
            if (escaped)
                escaped = false;
            else if (ch == '\\')
                escaped = true;
            else if (ch == '"')
                inside_string = false;
            continue;
        }
        if (ch == '"') {
            inside_string = true;
        } else if (ch == '{' || ch == '[') {
            if (++depth > GoogleIdentityConfiguration::maximum_nesting_depth)
                return invalid_google_configuration();
        } else if (ch == '}' || ch == ']') {
            if (depth == 0)
                return invalid_google_configuration();
            --depth;
        }
    }
    if (inside_string || depth != 0)
        return invalid_google_configuration();
    return {};
}

static ErrorOr<Optional<String>> optional_string(JsonObject const& object, StringView key)
{
    if (!object.has(key))
        return Optional<String> {};
    auto value = object.get_string(key);
    if (!value.has_value() || value->bytes().size() > GoogleIdentityConfiguration::maximum_string_bytes || has_control_characters(*value))
        return invalid_google_configuration();
    return Optional<String> { *value };
}

static ErrorOr<Optional<bool>> optional_bool(JsonObject const& object, StringView key)
{
    if (!object.has(key))
        return Optional<bool> {};
    auto value = object.get_bool(key);
    if (!value.has_value())
        return invalid_google_configuration();
    return Optional<bool> { value.value() };
}

static ErrorOr<GoogleIdentityUserAgent> parse_user_agent(JsonObject const& object, StringView path, Vector<GoogleIdentityDiagnostic>& diagnostics)
{
    static constexpr StringView known_fields[] = {
        "title"sv,
        "ua_string"sv,
        "vendor"sv,
        "badge"sv,
        "append"sv,
        "append_to_default_ua"sv,
        "is_preset"sv,
        "group"sv,
        "is_managed"sv,
        "key"sv,
    };
    TRY(diagnose_unknown_fields(object, known_fields, path, diagnostics));
    GoogleIdentityUserAgent user_agent;
    user_agent.title = TRY(optional_string(object, "title"sv));
    user_agent.user_agent = TRY(optional_string(object, "ua_string"sv));
    user_agent.vendor = TRY(optional_string(object, "vendor"sv));
    user_agent.badge = TRY(optional_string(object, "badge"sv));
    user_agent.managed_schema_append = TRY(optional_bool(object, "append"sv));
    user_agent.append_to_default_ua = TRY(optional_bool(object, "append_to_default_ua"sv));
    user_agent.is_preset = TRY(optional_bool(object, "is_preset"sv));
    user_agent.group = TRY(optional_string(object, "group"sv));
    user_agent.is_managed = TRY(optional_bool(object, "is_managed"sv));
    user_agent.key = TRY(optional_string(object, "key"sv));
    user_agent.source_fields = object;
    return user_agent;
}

static ErrorOr<Optional<Vector<GoogleIdentityUserAgent>>> parse_user_agents(JsonObject const& root, Vector<GoogleIdentityDiagnostic>& diagnostics)
{
    if (!root.has("UserAgents"sv))
        return Optional<Vector<GoogleIdentityUserAgent>> {};
    auto array = root.get_array("UserAgents"sv);
    if (!array.has_value() || array->size() > GoogleIdentityConfiguration::maximum_user_agents)
        return invalid_google_configuration();

    Vector<GoogleIdentityUserAgent> user_agents;
    user_agents.ensure_capacity(array->size());
    HashTable<String> seen_keys;
    for (size_t index = 0; index < array->size(); ++index) {
        auto const& value = array->at(index);
        if (!value.is_object())
            return invalid_google_configuration();
        auto path = MUST(String::formatted("UserAgents[{}]", index));
        auto user_agent = TRY(parse_user_agent(value.as_object(), path, diagnostics));
        if (user_agent.key.has_value() && !user_agent.key->is_empty()) {
            if (seen_keys.contains(*user_agent.key))
                return invalid_google_configuration();
            TRY(seen_keys.try_set(*user_agent.key));
        }
        user_agents.append(move(user_agent));
    }
    return Optional<Vector<GoogleIdentityUserAgent>> { move(user_agents) };
}

static ErrorOr<GoogleOtherSettings> parse_other_settings(JsonObject const& object, Vector<GoogleIdentityDiagnostic>& diagnostics)
{
    static constexpr StringView known_fields[] = { "hotlist_enabled"sv, "spoof_override"sv, "spoof_per_tab"sv, "send_errors"sv };
    TRY(diagnose_unknown_fields(object, known_fields, "OtherSettings"sv, diagnostics));
    GoogleOtherSettings settings;
    settings.hotlist_enabled = TRY(optional_bool(object, "hotlist_enabled"sv));
    settings.spoof_override = TRY(optional_bool(object, "spoof_override"sv));
    settings.spoof_per_tab = TRY(optional_bool(object, "spoof_per_tab"sv));
    settings.send_errors = TRY(optional_bool(object, "send_errors"sv));
    settings.source_fields = object;
    return settings;
}

static ErrorOr<GoogleEditRights> parse_edit_rights(JsonObject const& object, Vector<GoogleIdentityDiagnostic>& diagnostics)
{
    static constexpr StringView known_fields[] = { "user_agents"sv, "permanent_spoofs"sv, "other_settings"sv };
    TRY(diagnose_unknown_fields(object, known_fields, "EditRights"sv, diagnostics));
    GoogleEditRights rights;
    rights.user_agents = TRY(optional_bool(object, "user_agents"sv));
    rights.permanent_spoofs = TRY(optional_bool(object, "permanent_spoofs"sv));
    rights.other_settings = TRY(optional_bool(object, "other_settings"sv));
    rights.source_fields = object;
    return rights;
}

static bool is_plain_host_selector(StringView pattern)
{
    if (pattern.is_empty() || pattern.contains('/') || pattern.contains(':') || pattern.contains('?') || pattern.contains('#')
        || pattern.contains('*') || pattern.contains('^') || pattern.contains('$') || pattern.contains('[') || pattern.contains(']')
        || pattern.contains('(') || pattern.contains(')') || pattern.contains('{') || pattern.contains('}') || pattern.contains('+')
        || pattern.contains('|') || pattern.contains('\\'))
        return false;
    auto parsed = URL::Parser::parse_host(pattern);
    if (!parsed.has_value() || parsed->is_empty_host() || (!parsed->is_domain() && !parsed->has<IPv4Address>() && !parsed->has<IPv6Address>()))
        return false;
    auto canonical_host = parsed->serialize();
    return canonical_host.bytes_as_string_view() == pattern;
}

static ErrorOr<Optional<GoogleOtherSettings>> parse_other_settings_section(JsonObject const& root, Vector<GoogleIdentityDiagnostic>& diagnostics)
{
    if (!root.has("OtherSettings"sv))
        return Optional<GoogleOtherSettings> {};
    auto object = root.get_object("OtherSettings"sv);
    if (!object.has_value())
        return invalid_google_configuration();
    return Optional<GoogleOtherSettings> { TRY(parse_other_settings(*object, diagnostics)) };
}

static ErrorOr<Optional<GoogleEditRights>> parse_edit_rights_section(JsonObject const& root, Vector<GoogleIdentityDiagnostic>& diagnostics)
{
    if (!root.has("EditRights"sv))
        return Optional<GoogleEditRights> {};
    auto object = root.get_object("EditRights"sv);
    if (!object.has_value())
        return invalid_google_configuration();
    return Optional<GoogleEditRights> { TRY(parse_edit_rights(*object, diagnostics)) };
}

static ErrorOr<Optional<Vector<GooglePermanentSpoof>>> parse_permanent_spoofs(JsonObject const& root, Vector<GoogleIdentityDiagnostic>& diagnostics)
{
    if (!root.has("PermanentSpoofs"sv))
        return Optional<Vector<GooglePermanentSpoof>> {};
    auto array = root.get_array("PermanentSpoofs"sv);
    if (!array.has_value() || array->size() > GoogleIdentityConfiguration::maximum_permanent_spoofs)
        return invalid_google_configuration();

    Vector<GooglePermanentSpoof> spoofs;
    spoofs.ensure_capacity(array->size());
    HashTable<String> seen_keys;
    size_t unconverted_selector_count = 0;
    for (size_t index = 0; index < array->size(); ++index) {
        auto const& value = array->at(index);
        if (!value.is_object())
            return invalid_google_configuration();
        auto const& object = value.as_object();
        static constexpr StringView known_fields[] = { "domain"sv, "user_agent"sv, "group"sv, "is_managed"sv, "key"sv };
        auto path = MUST(String::formatted("PermanentSpoofs[{}]", index));
        TRY(diagnose_unknown_fields(object, known_fields, path, diagnostics));

        GooglePermanentSpoof spoof;
        spoof.domain_pattern = TRY(optional_string(object, "domain"sv));
        spoof.group = TRY(optional_string(object, "group"sv));
        spoof.is_managed = TRY(optional_bool(object, "is_managed"sv));
        spoof.key = TRY(optional_string(object, "key"sv));
        if (object.has("user_agent"sv)) {
            auto nested_user_agent = object.get_object("user_agent"sv);
            if (!nested_user_agent.has_value())
                return invalid_google_configuration();
            auto nested_path = MUST(String::formatted("{}.user_agent", path));
            spoof.user_agent = TRY(parse_user_agent(*nested_user_agent, nested_path, diagnostics));
        }
        if (spoof.key.has_value() && !spoof.key->is_empty()) {
            if (seen_keys.contains(*spoof.key))
                return invalid_google_configuration();
            TRY(seen_keys.try_set(*spoof.key));
        }
        // The Google worker interprets some strings as regular expressions. Keep the selector intact and only
        // report that this codec does not map or execute its matching semantics.
        if (spoof.domain_pattern.has_value() && !is_plain_host_selector(*spoof.domain_pattern))
            ++unconverted_selector_count;
        spoof.source_fields = object;
        spoofs.append(move(spoof));
    }
    if (unconverted_selector_count > 0) {
        auto message = MUST(String::formatted("{} URL/regex permanent spoof selector(s) preserved verbatim; native policy conversion is not performed", unconverted_selector_count));
        TRY(add_diagnostic(diagnostics, GoogleIdentityDiagnosticKind::UnconvertedSelector, "PermanentSpoofs"sv, message));
    }
    return Optional<Vector<GooglePermanentSpoof>> { move(spoofs) };
}

ErrorOr<GoogleIdentityConfiguration> GoogleIdentityConfiguration::parse(StringView serialized)
{
    if (serialized.bytes().size() > maximum_document_bytes)
        return invalid_google_configuration();
    TRY(check_document_depth(serialized));
    TRY(reject_duplicate_json_keys(serialized));
    auto source = TRY(JsonValue::from_string(serialized));
    if (!source.is_object())
        return invalid_google_configuration();
    size_t node_count = 0;
    TRY(validate_json_tree(source, 0, node_count));

    auto const& root = source.as_object();
    static constexpr StringView known_fields[] = { "UserAgents"sv, "PermanentSpoofs"sv, "OtherSettings"sv, "EditRights"sv };
    GoogleIdentityConfiguration configuration;
    configuration.m_source_document = root;
    TRY(diagnose_unknown_fields(root, known_fields, ""sv, configuration.m_diagnostics));
    configuration.m_user_agents = TRY(parse_user_agents(root, configuration.m_diagnostics));
    configuration.m_permanent_spoofs = TRY(parse_permanent_spoofs(root, configuration.m_diagnostics));
    configuration.m_other_settings = TRY(parse_other_settings_section(root, configuration.m_diagnostics));
    configuration.m_edit_rights = TRY(parse_edit_rights_section(root, configuration.m_diagnostics));
    return configuration;
}

ErrorOr<String> GoogleIdentityConfiguration::serialize() const
{
    auto serialized = m_source_document.serialized();
    if (serialized.bytes().size() > maximum_document_bytes)
        return invalid_google_configuration();
    return serialized;
}

}
