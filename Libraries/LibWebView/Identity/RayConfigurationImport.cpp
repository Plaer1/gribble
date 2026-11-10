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
#include <LibWebView/Identity/Policy.h>
#include <LibWebView/Identity/PolicyConfigurationCodec.h>
#include <LibWebView/Identity/RayConfigurationImport.h>

namespace WebView {

static constexpr size_t maximum_label_bytes = 256;
static constexpr size_t maximum_property_bytes = 1024;
static constexpr size_t maximum_profile_id_bytes = 128;

static bool contains_controls(StringView value)
{
    for (auto byte : value.bytes()) {
        if (byte < 0x20 || byte == 0x7f)
            return true;
    }
    return false;
}

static ErrorOr<void> add_diagnostic(RayIdentityImportPreview& result, size_t& omitted, StringView path, StringView message)
{
    if (result.diagnostics.size() < RayConfigurationImport::maximum_diagnostics) {
        result.diagnostics.append({ TRY(String::from_utf8(path)), TRY(String::from_utf8(message)) });
    } else {
        ++omitted;
    }
    return {};
}

static ErrorOr<String> unique_profile_id(StringView base, HashTable<String>& used_ids)
{
    auto id = TRY(String::from_utf8(base));
    for (size_t suffix = 2; used_ids.contains(id); ++suffix) {
        id = TRY(String::formatted("{}-{}", base, suffix));
        if (id.bytes().size() > maximum_profile_id_bytes)
            return Error::from_string_literal("Could not generate a unique Ray import profile ID");
    }
    TRY(used_ids.try_set(id));
    return id;
}

static bool same_navigator(IdentityNavigatorProperties const& left, IdentityNavigatorProperties const& right)
{
    if (left.app_version != right.app_version || left.platform != right.platform || left.vendor != right.vendor
        || left.product != right.product || left.oscpu != right.oscpu || left.product_sub != right.product_sub
        || left.build_id != right.build_id || left.user_agent != right.user_agent
        || left.deleted_properties.size() != right.deleted_properties.size())
        return false;
    return all_of(left.deleted_properties, [&](auto property) {
        return any_of(right.deleted_properties, [&](auto other) { return other == property; });
    });
}

static bool same_brands(Optional<Vector<IdentityProfileBrand>> const& left, Optional<Vector<IdentityProfileBrand>> const& right)
{
    if (left.has_value() != right.has_value())
        return false;
    if (!left.has_value())
        return true;
    if (left->size() != right->size())
        return false;
    for (size_t i = 0; i < left->size(); ++i) {
        if (left->at(i).name != right->at(i).name || left->at(i).version != right->at(i).version)
            return false;
    }
    return true;
}

static bool same_form_factors(Optional<Vector<String>> const& left, Optional<Vector<String>> const& right)
{
    if (left.has_value() != right.has_value())
        return false;
    if (!left.has_value())
        return true;
    if (left->size() != right->size())
        return false;
    for (size_t i = 0; i < left->size(); ++i) {
        if (left->at(i) != right->at(i))
            return false;
    }
    return true;
}

static bool same_client_hints(IdentityClientHints const& left, IdentityClientHints const& right)
{
    return same_brands(left.brands, right.brands)
        && same_brands(left.full_version_list, right.full_version_list)
        && left.mobile == right.mobile && left.platform == right.platform
        && left.platform_version == right.platform_version && left.architecture == right.architecture
        && left.bitness == right.bitness && left.model == right.model && left.wow64 == right.wow64
        && same_form_factors(left.form_factors, right.form_factors);
}

static bool same_persona(IdentityProfile const& left, IdentityProfile const& right)
{
    if (left.mode != right.mode || left.user_agent != right.user_agent || left.compatibility_mode != right.compatibility_mode
        || left.navigator.has_value() != right.navigator.has_value() || left.client_hints.has_value() != right.client_hints.has_value())
        return false;
    if (left.navigator.has_value() && !same_navigator(*left.navigator, *right.navigator))
        return false;
    if (left.client_hints.has_value() && !same_client_hints(*left.client_hints, *right.client_hints))
        return false;
    return true;
}

ErrorOr<RayIdentityImportPreview> RayConfigurationImport::preview(StringView input, IdentityPolicyConfiguration const& current)
{
    if (input.bytes().size() > maximum_document_bytes)
        return Error::from_string_literal("Ray preferences backup exceeds its 8 MiB limit");
    auto const& existing_profiles = current.profiles;
    if (existing_profiles.size() > maximum_profiles)
        return Error::from_string_literal("Existing identity profile set exceeds its 4096-profile limit");

    auto parsed = TRY(JsonValue::from_string(input));
    if (!parsed.is_object())
        return Error::from_string_literal("Ray preferences backup root must be an object");
    auto const& root = parsed.as_object();
    auto ua_value = root.get("ua"sv);
    auto custom_value = root.get("custom"sv);
    auto parser_value = root.get("parser"sv);
    if ((ua_value.has_value() && !ua_value->is_string())
        || (custom_value.has_value() && !custom_value->is_object())
        || (parser_value.has_value() && !parser_value->is_object()))
        return Error::from_string_literal("Ray ua must be a string, custom an object, and parser an object");

    size_t row_count = ua_value.has_value() ? 1 : 0;
    if (custom_value.has_value()) {
        auto custom_check = custom_value->as_object().try_for_each_member([&](String const&, JsonValue const& value) -> ErrorOr<void> {
            if (value.is_array()) {
                if (value.as_array().size() > maximum_profiles || row_count > maximum_profiles - value.as_array().size())
                    return Error::from_string_literal("Ray backup contains more than 4096 persona rows");
                for (auto const& entry : value.as_array().values()) {
                    if (!entry.is_string())
                        return Error::from_string_literal("Every Ray custom array entry must be a string");
                }
                row_count += value.as_array().size();
            } else if (value.is_string()) {
                if (row_count == maximum_profiles)
                    return Error::from_string_literal("Ray backup contains more than 4096 persona rows");
                ++row_count;
            } else {
                return Error::from_string_literal("Every Ray custom entry must be a string or string array");
            }
            return {};
        });
        if (custom_check.is_error())
            return custom_check.release_error();
    }
    HashTable<String> source_values;
    if (ua_value.has_value())
        TRY(source_values.try_set(ua_value->as_string()));
    if (custom_value.has_value()) {
        TRY(custom_value->as_object().try_for_each_member([&](String const&, JsonValue const& value) -> ErrorOr<void> {
            if (value.is_string())
                TRY(source_values.try_set(value.as_string()));
            else {
                for (auto const& entry : value.as_array().values())
                    TRY(source_values.try_set(entry.as_string()));
            }
            return {};
        }));
    }
    if (parser_value.has_value()) {
        size_t parser_only_count = 0;
        parser_value->as_object().for_each_member([&](String const& key, JsonValue const&) {
            if (!source_values.contains(key))
                ++parser_only_count;
        });
        if (parser_only_count > maximum_profiles || row_count > maximum_profiles - parser_only_count)
            return Error::from_string_literal("Ray backup contains more than 4096 persona rows");
        row_count += parser_only_count;
    }

    HashTable<String> used_ids;
    for (auto const& profile : existing_profiles)
        TRY(used_ids.try_set(profile.id));

    RayIdentityImportPreview result;
    size_t omitted_diagnostics = 0;
    auto report_skipped = [&](size_t row, StringView reason) -> ErrorOr<void> {
        auto path = TRY(String::formatted("row[{}]", row));
        return add_diagnostic(result, omitted_diagnostics, path, reason);
    };

    struct Candidate {
        String value;
        String label;
        size_t row;
    };
    Vector<Candidate> candidates;
    candidates.ensure_capacity(row_count);
    size_t row_index = 0;

    auto add_candidate = [&](StringView value, StringView label) -> ErrorOr<void> {
        auto row_label = TRY(String::formatted("{} {}", label, row_index));
        candidates.append({ TRY(String::from_utf8(value)), move(row_label), row_index++ });
        return {};
    };

    if (ua_value.has_value())
        TRY(add_candidate(ua_value->as_string(), "Ray persona"sv));
    if (custom_value.has_value()) {
        auto custom_result = custom_value->as_object().try_for_each_member([&](String const&, JsonValue const& value) -> ErrorOr<void> {
            if (value.is_string()) {
                TRY(add_candidate(value.as_string(), "Ray custom persona"sv));
            } else {
                for (auto const& entry : value.as_array().values())
                    TRY(add_candidate(entry.as_string(), "Ray custom persona"sv));
            }
            return {};
        });
        if (custom_result.is_error())
            return custom_result.release_error();
    }
    if (parser_value.has_value()) {
        auto parser_result = parser_value->as_object().try_for_each_member([&](String const& ua, JsonValue const&) -> ErrorOr<void> {
            if (!source_values.contains(ua))
                TRY(add_candidate(ua, "Ray parser persona"sv));
            return {};
        });
        if (parser_result.is_error())
            return parser_result.release_error();
    }

    auto parser_entry = [&](String const& ua) -> Optional<JsonValue const&> {
        if (!parser_value.has_value())
            return {};
        return parser_value->as_object().get(ua);
    };

    size_t remaining = maximum_profiles - existing_profiles.size();
    result.profiles.ensure_capacity(min(candidates.size(), remaining));
    for (auto const& candidate : candidates) {
        auto skip = [&](StringView why) -> ErrorOr<void> { return report_skipped(candidate.row, why); };
        auto ua = candidate.value.bytes_as_string_view();
        if (ua == "[delete]"sv) {
            TRY(skip("Ray deletion sentinel is not imported as a literal User-Agent"sv));
            continue;
        }
        if (ua.is_empty()) {
            TRY(skip("Empty Ray User-Agent means disabled and is not imported"sv));
            continue;
        }
        if (ua == "empty"sv) {
            TRY(skip("Ray empty mode has special runtime behavior and is not imported"sv));
            continue;
        }
        if (ua.bytes().size() > maximum_user_agent_bytes || contains_controls(ua)) {
            TRY(skip("User-Agent is overlong or contains control bytes"sv));
            continue;
        }
        if (ua.contains("${"sv)) {
            TRY(skip("Ray template expressions are retained as source and are not evaluated"sv));
            continue;
        }

        IdentityNavigatorProperties navigator;
        bool omit_user_agent_data = false;
        auto parser = parser_entry(candidate.value);
        if (parser.has_value()) {
            if (!parser.value().is_object()) {
                TRY(skip("Exact parser entry is not an object"sv));
                continue;
            }
            auto const& properties = parser.value().as_object();
            bool unsupported = false;
            StringView const supported[] = { "appVersion"sv, "platform"sv, "vendor"sv, "product"sv, "oscpu"sv, "productSub"sv, "buildID"sv, "userAgent"sv, "userAgentData"sv };
            auto deletion_property = [](StringView key) -> Optional<IdentityNavigatorProperty> {
                if (key == "appVersion"sv) return IdentityNavigatorProperty::AppVersion;
                if (key == "platform"sv) return IdentityNavigatorProperty::Platform;
                if (key == "vendor"sv) return IdentityNavigatorProperty::Vendor;
                if (key == "product"sv) return IdentityNavigatorProperty::Product;
                if (key == "oscpu"sv) return IdentityNavigatorProperty::Oscpu;
                if (key == "productSub"sv) return IdentityNavigatorProperty::ProductSub;
                if (key == "buildID"sv) return IdentityNavigatorProperty::BuildID;
                if (key == "userAgent"sv) return IdentityNavigatorProperty::UserAgent;
                return {};
            };
            properties.for_each_member([&](String const& key, JsonValue const& value) {
                if (!ReadonlySpan<StringView> { supported }.contains_slow(key)) {
                    unsupported = true;
                    return;
                }
                if (!value.is_string()) {
                    unsupported = true;
                    return;
                }
                if (key == "userAgentData"sv) {
                    if (value.as_string() != "[delete]"sv) {
                        unsupported = true;
                        return;
                    }
                    omit_user_agent_data = true;
                    return;
                }
                if (value.as_string().bytes().size() > (key == "userAgent"sv ? maximum_user_agent_bytes : maximum_property_bytes)
                    || contains_controls(value.as_string().bytes_as_string_view())) {
                    unsupported = true;
                    return;
                }
                if (value.as_string() == "[delete]"sv) {
                    navigator.deleted_properties.append(deletion_property(key).value());
                    return;
                }
                auto native_value = value.as_string() == "empty"sv ? ""_string : value.as_string();
                if (key == "appVersion"sv) navigator.app_version = native_value;
                else if (key == "platform"sv) navigator.platform = native_value;
                else if (key == "vendor"sv) navigator.vendor = native_value;
                else if (key == "product"sv) navigator.product = native_value;
                else if (key == "oscpu"sv) navigator.oscpu = native_value;
                else if (key == "productSub"sv) navigator.product_sub = native_value;
                else if (key == "buildID"sv) navigator.build_id = native_value;
                else if (key == "userAgent"sv) navigator.user_agent = native_value;
            });
            if (unsupported) {
                TRY(skip("Parser row contains an unsupported property/value; only userAgentData [delete] is supported for Client Hints"sv));
                continue;
            }
        }

        Optional<IdentityClientHints> client_hints;
        if (parser.has_value() && omit_user_agent_data) {
            IdentityClientHints hints;
            hints.brands = Vector<IdentityProfileBrand> {};
            client_hints = move(hints);
        }
        IdentityProfile profile {
            .id = ""_string,
            .label = candidate.label,
            .group = "Ray import"_string,
            .badge = {},
            .mode = IdentityProfileMode::Replace,
            .user_agent = candidate.value,
            .navigator = parser.has_value() ? Optional<IdentityNavigatorProperties> { move(navigator) } : Optional<IdentityNavigatorProperties> {},
            .client_hints = move(client_hints),
            .compatibility_mode = {},
        };
        bool duplicate = any_of(existing_profiles, [&](auto const& existing) { return same_persona(existing, profile); })
            || any_of(result.profiles, [&](auto const& existing) { return same_persona(existing, profile); });
        if (duplicate) {
            TRY(skip("Equivalent literal User-Agent and navigator persona is already present"sv));
            continue;
        }
        if (result.profiles.size() >= remaining) {
            TRY(skip("Combined native profile limit reached; row remains unapplied"sv));
            continue;
        }
        auto base_id = TRY(String::formatted("ray-import-{}", candidate.row));
        profile.id = TRY(unique_profile_id(base_id, used_ids));
        if (profile.label.bytes().size() > maximum_label_bytes)
            return Error::from_string_literal("Generated Ray profile label exceeds its limit");
        result.profiles.append(move(profile));
    }

    // The backup commonly contains preferences that are meaningful only to Ray's runtime. Report them as
    // unapplied metadata; none of these fields can change native identity policy or trigger network requests.
    StringView known_sections[] = { "ua"sv, "custom"sv, "parser"sv, "mode"sv, "blacklist"sv, "whitelist"sv, "protected"sv, "userAgentData"sv, "remote-address"sv, "json-guid"sv, "json-forced"sv };
    bool unknown_section = false;
    root.for_each_member([&](String const& key, JsonValue const&) {
        if (!ReadonlySpan<StringView> { known_sections }.contains_slow(key))
            unknown_section = true;
    });
    if (unknown_section)
        TRY(add_diagnostic(result, omitted_diagnostics, "preferences"sv, "Unknown Ray preference fields were retained as source and not applied"sv));
    for (auto field : { "mode"sv, "blacklist"sv, "whitelist"sv, "protected"sv, "userAgentData"sv, "remote-address"sv, "json-guid"sv, "json-forced"sv }) {
        if (root.has(field)) {
            auto path = TRY(String::from_utf8(field));
            TRY(add_diagnostic(result, omitted_diagnostics, path, "Ray preference is metadata only and is not applied by this import"sv));
        }
    }
    if (parser_value.has_value() && parser_value->as_object().size() > 0)
        TRY(add_diagnostic(result, omitted_diagnostics, "parser"sv, "Only listed navigator properties are overridden; unlisted properties use Ladybird defaults"sv));
    if (custom_value.has_value() && custom_value->as_object().size() > 0)
        TRY(add_diagnostic(result, omitted_diagnostics, "custom"sv, "Ray custom rows are imported only as standalone profiles; their host scope and random selection are not applied"sv));
    if (omitted_diagnostics > 0) {
        bool replaced_last = result.diagnostics.size() == maximum_diagnostics;
        if (replaced_last)
            result.diagnostics.take_last();
        result.diagnostics.append({ "diagnostics"_string, TRY(String::formatted("{} additional diagnostic(s) omitted", omitted_diagnostics + (replaced_last ? 1 : 0))) });
    }

    auto serialized = TRY(serialize_identity_profiles(result.profiles));
    if (serialized.bytes().size() > IdentityPolicyConfigurationCodec::maximum_document_bytes)
        return Error::from_string_literal("Converted Ray profile preview exceeds the native policy size limit");
    auto candidate = current;
    for (auto const& profile : result.profiles)
        candidate.profiles.append(profile);
    auto encoded_configuration = TRY(IdentityPolicyConfigurationCodec::encode(candidate));
    if (encoded_configuration.bytes().size() > IdentityPolicyConfigurationCodec::maximum_document_bytes)
        return Error::from_string_literal("Combined native identity policy exceeds its size limit");
    return result;
}

}
