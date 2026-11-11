/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/CharacterTypes.h>
#include <AK/HashMap.h>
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
        || left.deleted_properties.size() != right.deleted_properties.size() || left.custom_properties.size() != right.custom_properties.size())
        return false;
    if (!all_of(left.deleted_properties, [&](auto property) {
            return any_of(right.deleted_properties, [&](auto other) { return other == property; });
        }))
        return false;
    for (size_t i = 0; i < left.custom_properties.size(); ++i) {
        auto const& left_property = left.custom_properties[i];
        auto const& right_property = right.custom_properties[i];
        if (left_property.property != right_property.property || left_property.action != right_property.action
            || left_property.value.serialized() != right_property.value.serialized())
            return false;
    }
    return true;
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

    auto add_profile_mapping = [&](String const& user_agent, String const& profile_id) -> ErrorOr<void> {
        if (any_of(result.profile_mappings, [&](auto const& mapping) { return mapping.user_agent == user_agent; }))
            return {};
        TRY(result.profile_mappings.try_append({ user_agent, profile_id }));
        return {};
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
                if (key == "type"sv)
                    return;
                if (key.is_one_of("protected"sv, "userAgentDataBuilder"sv)) {
                    unsupported = true;
                    return;
                }
                if (key == "userAgentData"sv) {
                    if (!value.is_string()) {
                        unsupported = true;
                        return;
                    }
                    if (value.as_string() != "[delete]"sv) {
                        unsupported = true;
                        return;
                    }
                    omit_user_agent_data = true;
                    return;
                }
                if (!ReadonlySpan<StringView> { supported }.contains_slow(key)) {
                    auto name = key.bytes_as_string_view();
                    if (name.is_empty() || name.bytes().size() > Web::Identity::DocumentIdentityCodec::maximum_custom_navigator_property_name_bytes
                        || contains_controls(name)) {
                        unsupported = true;
                        return;
                    }
                    auto action = Web::Identity::NavigatorCustomPropertyAction::Set;
                    JsonValue custom_value = value;
                    if (value.is_string() && value.as_string() == "[delete]"sv) {
                        action = Web::Identity::NavigatorCustomPropertyAction::Delete;
                        custom_value = JsonValue {};
                    } else if (value.is_string() && value.as_string() == "empty"sv) {
                        action = Web::Identity::NavigatorCustomPropertyAction::Empty;
                        custom_value = JsonValue {};
                    }
                    navigator.custom_properties.append({ key, action, move(custom_value) });
                    return;
                }
                if (!value.is_string()) {
                    unsupported = true;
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
            if (!unsupported && Web::Identity::DocumentIdentityCodec::validate_custom_navigator_properties(navigator.custom_properties).is_error())
                unsupported = true;
            if (unsupported) {
                TRY(skip("Parser row contains an unsupported property/value or exceeds the bounded declarative navigator schema; executable userAgentDataBuilder is not evaluated"sv));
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
        auto existing_equivalent = existing_profiles.first_matching([&](auto const& existing) { return same_persona(existing, profile); });
        auto imported_equivalent = result.profiles.first_matching([&](auto const& existing) { return same_persona(existing, profile); });
        if (existing_equivalent.has_value() || imported_equivalent.has_value()) {
            auto const& equivalent = existing_equivalent.has_value() ? existing_equivalent.value() : imported_equivalent.value();
            TRY(add_profile_mapping(candidate.value, equivalent.id));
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
        auto profile_id = profile.id;
        result.profiles.append(move(profile));
        TRY(add_profile_mapping(candidate.value, profile_id));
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

static ErrorOr<void> add_backup_diagnostic(RayIdentityBackupPreview& result,
    StringView path,
    StringView message)
{
    if (result.diagnostics.size() < RayConfigurationImport::maximum_diagnostics)
        TRY(result.diagnostics.try_append(
            { TRY(String::from_utf8(path)), TRY(String::from_utf8(message)) }));
    return {};
}

static Optional<String> ray_native_host_pattern(StringView input)
{
    auto host = input.trim_whitespace();
    if (host.is_empty() || host.contains('/') || host.contains(':') || host.contains('@'))
        return {};
    auto normalized = host.to_ascii_lowercase_string();
    auto bytes = normalized.bytes_as_string_view();
    bool wildcard = bytes.starts_with("*."sv);
    if (bytes.contains('*') && !wildcard)
        return {};
    auto dns_name = wildcard ? bytes.substring_view(2) : bytes;
    if (dns_name.is_empty() || dns_name.starts_with('.') || dns_name.ends_with('.') || dns_name.length() > 253)
        return {};
    bool previous_was_dot = true;
    bool label_start = true;
    for (auto byte : dns_name.bytes()) {
        if (byte == '.') {
            if (previous_was_dot || label_start)
                return {};
            previous_was_dot = true;
            label_start = true;
            continue;
        }
        if (!is_ascii_alphanumeric(byte) && byte != '-')
            return {};
        if (label_start && byte == '-')
            return {};
        previous_was_dot = false;
        label_start = false;
    }
    if (previous_was_dot || dns_name.ends_with('-'))
        return {};
    IdentityPolicyConfiguration probe;
    probe.blacklist_hosts.append(normalized);
    if (IdentityPolicy::create(move(probe)).is_error())
        return {};
    return normalized;
}

ErrorOr<RayIdentityBackupPreview> RayConfigurationImport::preview_backup(
    StringView input, IdentityPolicyConfiguration const& current)
{
    auto personas = TRY(preview(input, current));
    auto parsed = TRY(JsonValue::from_string(input));
    auto const& root = parsed.as_object();

    RayIdentityBackupPreview result;
    result.proposed_configuration = current;
    for (auto const& diagnostic : personas.diagnostics) {
        auto path = diagnostic.path.bytes_as_string_view();
        // These rows are translated below; preserve diagnostics for
        // unsupported/runtime-only data.
        if (path == "mode"sv || path == "blacklist"sv || path == "whitelist"sv || path == "protected"sv || path == "custom"sv)
            continue;
        TRY(result.diagnostics.try_append(diagnostic));
    }

    HashTable<String> included_profile_ids;
    for (auto const& profile : current.profiles)
        TRY(included_profile_ids.try_set(profile.id));
    auto profile_for = [&](StringView user_agent,
                           StringView path) -> ErrorOr<Optional<String>> {
        auto mapping = personas.profile_mappings.first_matching(
            [&](auto const& item) { return item.user_agent == user_agent; });
        if (!mapping.has_value()) {
            TRY(add_backup_diagnostic(
                result, path,
                "This persona could not be represented by the native profile model; the related selector remains unchanged"sv));
            return Optional<String> {};
        }
        auto profile_id = mapping->profile_id;
        if (!included_profile_ids.contains(profile_id)) {
            auto profile = personas.profiles.first_matching(
                [&](auto const& item) { return item.id == profile_id; });
            if (!profile.has_value())
                return Error::from_string_literal(
                    "Ray profile mapping is inconsistent");
            TRY(result.proposed_configuration.profiles.try_append(profile.value()));
            TRY(included_profile_ids.try_set(profile_id));
            ++result.appended_profile_count;
        }
        return profile_id;
    };

    auto ua = root.get_string("ua"sv);
    if (root.has("ua"sv)) {
        if (!ua.has_value()) {
            TRY(add_backup_diagnostic(
                result, "ua"sv,
                "Ray ua must be a string; the native default was preserved"sv));
        } else if (ua->is_empty()) {
            result.proposed_configuration.default_profile_id = {};
        } else if (ua->contains("${"sv) || *ua == "empty"sv || *ua == "[delete]"sv) {
            TRY(add_backup_diagnostic(
                result, "ua"sv,
                "Ray ua uses a template or special sentinel and the existing native default was preserved"sv));
        } else {
            auto mapped = TRY(profile_for(*ua, "ua"sv));
            if (mapped.has_value())
                result.proposed_configuration.default_profile_id = mapped.release_value();
        }
    }

    if (root.has("mode"sv)) {
        auto mode = root.get_string("mode"sv);
        if (!mode.has_value()) {
            TRY(add_backup_diagnostic(
                result, "mode"sv,
                "Ray mode must be blacklist, whitelist, or custom; the current native mode was preserved"sv));
        } else if (*mode == "blacklist"sv) {
            result.proposed_configuration.selector_mode = IdentitySelectorMode::Blacklist;
        } else if (*mode == "whitelist"sv) {
            result.proposed_configuration.selector_mode = IdentitySelectorMode::Whitelist;
        } else if (*mode == "custom"sv) {
            result.proposed_configuration.selector_mode = IdentitySelectorMode::Custom;
        } else {
            TRY(add_backup_diagnostic(
                result, "mode"sv,
                "Unsupported Ray mode was preserved as source; the current native mode was retained"sv));
        }
    }

    auto parse_host_list = [&](StringView field,
                               Vector<String>& destination) -> ErrorOr<void> {
        auto raw = root.get_array(field);
        if (!raw.has_value()) {
            TRY(add_backup_diagnostic(
                result, field,
                "Expected a bounded array of hostnames; existing native hosts were preserved"sv));
            return {};
        }
        if (raw->size() > IdentityPolicy::maximum_selector_hosts)
            return Error::from_string_literal(
                "Ray host list exceeds the native selector limit");
        Vector<String> converted;
        bool valid = true;
        for (auto const& entry : raw->values()) {
            if (!entry.is_string()) {
                valid = false;
                break;
            }
            auto host = ray_native_host_pattern(entry.as_string().bytes_as_string_view());
            if (!host.has_value()) {
                valid = false;
                break;
            }
            if (!converted.contains_slow(host.value()))
                TRY(converted.try_append(host.release_value()));
        }
        if (!valid) {
            TRY(add_backup_diagnostic(
                result, field,
                "A host spelling cannot be represented without Ray's URL/path/port clipping; the existing native list was preserved"sv));
            return {};
        }
        destination = move(converted);
        return {};
    };
    if (root.has("blacklist"sv))
        TRY(parse_host_list("blacklist"sv,
            result.proposed_configuration.blacklist_hosts));
    if (root.has("whitelist"sv))
        TRY(parse_host_list("whitelist"sv,
            result.proposed_configuration.whitelist_hosts));

    if (root.has("protected"sv)) {
        auto raw = root.get_array("protected"sv);
        if (!raw.has_value() || raw->size() > IdentityPolicy::maximum_protected_keywords) {
            TRY(add_backup_diagnostic(
                result, "protected"sv,
                "Expected a bounded string array; existing native protected keywords were preserved"sv));
        } else {
            Vector<String> keywords;
            bool valid = true;
            for (auto const& value : raw->values()) {
                if (!value.is_string() || value.as_string().is_empty() || value.as_string().bytes().size() > IdentityPolicy::maximum_host_pattern_bytes || contains_controls(value.as_string().bytes_as_string_view())) {
                    valid = false;
                    break;
                }
                if (!keywords.contains_slow(value.as_string()))
                    TRY(keywords.try_append(value.as_string()));
            }
            if (valid)
                result.proposed_configuration.protected_url_keywords = move(keywords);
            else
                TRY(add_backup_diagnostic(
                    result, "protected"sv,
                    "Protected keyword rows must be nonempty bounded strings; existing native keywords were preserved"sv));
        }
    }

    if (root.has("custom"sv)) {
        auto custom = root.get_object("custom"sv);
        if (!custom.has_value() || custom->size() > IdentityPolicy::maximum_custom_pools + 1)
            return Error::from_string_literal(
                "Ray custom object exceeds the native pool limit");
        Vector<IdentityCustomPool> pools;
        Vector<String> fallback_profile_ids;
        HashTable<String> used_pool_ids;
        bool custom_family_is_representable = true;
        size_t appended_profiles_before_custom = result.proposed_configuration.profiles.size();
        size_t appended_count_before_custom = result.appended_profile_count;
        size_t pool_index = 0;
        size_t total_hosts = result.proposed_configuration.blacklist_hosts.size() + result.proposed_configuration.whitelist_hosts.size();
        auto custom_result = custom->try_for_each_member([&](String const& raw_hosts,
                                                             JsonValue const& value)
                                                             -> ErrorOr<void> {
            auto diagnostic_path = TRY(String::formatted("custom row[{}]", pool_index++));
            if (raw_hosts == "_"sv) {
                TRY(add_backup_diagnostic(
                    result, diagnostic_path,
                    "Ray ignores the reserved underscore group; it was not applied"sv));
                return {};
            }
            bool wildcard = raw_hosts == "*"sv;
            Vector<String> hosts;
            bool host_valid = true;
            if (!wildcard) {
                auto split_result = raw_hosts.bytes_as_string_view().for_each_split_view(
                    ',', SplitBehavior::Nothing,
                    [&](StringView part) -> ErrorOr<void> {
                        auto host = ray_native_host_pattern(part);
                        if (!host.has_value()) {
                            host_valid = false;
                            return {};
                        }
                        if (!hosts.contains_slow(host.value()))
                            TRY(hosts.try_append(host.release_value()));
                        return {};
                    });
                if (split_result.is_error())
                    return split_result.release_error();
                if (hosts.is_empty())
                    host_valid = false;
            }
            if (!host_valid) {
                custom_family_is_representable = false;
                TRY(add_backup_diagnostic(
                    result, diagnostic_path,
                    "This host group cannot be represented by the native hostname matcher; the complete custom family is preserved unchanged"sv));
                return {};
            }
            Vector<String> values;
            if (value.is_string()) {
                TRY(values.try_append(value.as_string()));
            } else if (value.is_array() && value.as_array().size() <= IdentityPolicy::maximum_pool_profiles) {
                for (auto const& candidate : value.as_array().values()) {
                    if (!candidate.is_string()) {
                        custom_family_is_representable = false;
                        TRY(add_backup_diagnostic(
                            result, diagnostic_path,
                            "Custom values must be strings or bounded string arrays; the complete custom family is preserved unchanged"sv));
                        return {};
                    }
                    TRY(values.try_append(candidate.as_string()));
                }
            } else {
                custom_family_is_representable = false;
                TRY(add_backup_diagnostic(
                    result, diagnostic_path,
                    "Custom values must be strings or bounded string arrays; the complete custom family is preserved unchanged"sv));
                return {};
            }
            Vector<String> profile_ids;
            for (auto const& candidate : values) {
                auto profile_id = TRY(profile_for(candidate, diagnostic_path));
                if (!profile_id.has_value()) {
                    custom_family_is_representable = false;
                    return {};
                }
                if (profile_ids.contains_slow(profile_id.value())) {
                    TRY(add_backup_diagnostic(
                        result, diagnostic_path,
                        "Duplicate candidates are deduplicated; native keeps its choice until policy changes or explicit rotation"sv));
                    continue;
                }
                TRY(profile_ids.try_append(profile_id.release_value()));
            }
            if (profile_ids.is_empty()) {
                custom_family_is_representable = false;
                TRY(add_backup_diagnostic(
                    result, diagnostic_path,
                    "This group has no supported personas; the complete custom family is preserved unchanged"sv));
                return {};
            }
            if (profile_ids.size() > IdentityPolicy::maximum_pool_profiles)
                return Error::from_string_literal(
                    "Ray custom pool exceeds the native profile-choice limit");
            if (profile_ids.size() > 1)
                TRY(add_backup_diagnostic(
                    result, diagnostic_path,
                    "Candidate order is retained; native keeps the selected member until policy changes or explicit rotation, while Ray selects again when it rebuilds its rules"sv));
            if (wildcard) {
                fallback_profile_ids = move(profile_ids);
                return {};
            }
            if (pools.size() >= IdentityPolicy::maximum_custom_pools || hosts.size() > IdentityPolicy::maximum_selector_hosts - min(total_hosts, IdentityPolicy::maximum_selector_hosts))
                return Error::from_string_literal(
                    "Ray custom groups exceed native selector capacity");
            total_hosts += hosts.size();
            auto id = TRY(String::formatted("ray-pool-{}", pool_index));
            auto unique_id = TRY(unique_profile_id(id, used_pool_ids));
            TRY(pools.try_append({ unique_id, move(hosts), move(profile_ids) }));
            return {};
        });
        if (custom_result.is_error())
            return custom_result.release_error();
        if (custom_family_is_representable) {
            result.proposed_configuration.custom_pools = move(pools);
            result.proposed_configuration.custom_fallback_profile_ids = move(fallback_profile_ids);
        } else {
            if (auto requested_mode = root.get_string("mode"sv); requested_mode.has_value() && *requested_mode == "custom"sv)
                result.proposed_configuration.selector_mode = current.selector_mode;
            while (result.proposed_configuration.profiles.size() > appended_profiles_before_custom)
                result.proposed_configuration.profiles.take_last();
            result.appended_profile_count = appended_count_before_custom;
            TRY(add_backup_diagnostic(
                result, "custom"sv,
                "At least one custom row was not representable, so no custom pools/fallback or custom-only personas from this family were applied"sv));
        }
    }

    if (auto parser = root.get_object("parser"sv); parser.has_value()) {
        for (auto const& mapping : personas.profile_mappings) {
            if (!root.get_string("ua"sv).has_value() || *root.get_string("ua"sv) != mapping.user_agent) {
                bool referenced = false;
                if (auto custom = root.get_object("custom"sv); custom.has_value()) {
                    custom->for_each_member([&](String const&, JsonValue const& value) {
                        if (value.is_string() && value.as_string() == mapping.user_agent)
                            referenced = true;
                        else if (value.is_array() && any_of(value.as_array().values(), [&](auto const& item) {
                                     return item.is_string() && item.as_string() == mapping.user_agent;
                                 }))
                            referenced = true;
                    });
                }
                if (!referenced)
                    TRY(add_backup_diagnostic(
                        result, "parser"sv,
                        "Parser-only candidate rows remain in the backup source and are not appended by settings transfer; use the separate persona import"sv));
            }
        }
    }

    auto validated = IdentityPolicy::create(result.proposed_configuration);
    if (validated.is_error())
        return Error::from_string_literal(
            "Ray settings proposal exceeds native policy validation; no settings "
            "were applied");
    auto encoded = IdentityPolicyConfigurationCodec::encode(result.proposed_configuration);
    if (encoded.is_error())
        return encoded.release_error();
    auto current_encoded = IdentityPolicyConfigurationCodec::encode(current);
    if (current_encoded.is_error())
        return current_encoded.release_error();
    result.has_changes = encoded.value() != current_encoded.value();
    return result;
}

static Optional<StringView> ray_mode_name(IdentitySelectorMode mode)
{
    switch (mode) {
    case IdentitySelectorMode::Structured:
    case IdentitySelectorMode::Blacklist:
        return "blacklist"sv;
    case IdentitySelectorMode::Whitelist:
        return "whitelist"sv;
    case IdentitySelectorMode::Custom:
        return "custom"sv;
    }
    return {};
}

ErrorOr<RayIdentityBackupExport>
RayConfigurationImport::export_supported_backup(
    IdentityPolicyConfiguration const& configuration)
{
    auto validated = TRY(IdentityPolicy::create(configuration));
    (void)validated;
    RayIdentityBackupExport result;
    JsonObject root;
    auto mode = ray_mode_name(configuration.selector_mode);
    VERIFY(mode.has_value());
    root.set("mode"sv, *mode);
    root.set("ua"sv, ""sv);
    root.set("userAgentData"sv, false);

    auto diagnostic = [&](StringView path, StringView message) -> ErrorOr<void> {
        if (result.diagnostics.size() < maximum_diagnostics)
            TRY(result.diagnostics.try_append(
                { TRY(String::from_utf8(path)), TRY(String::from_utf8(message)) }));
        return {};
    };
    auto append_hosts = [&](StringView key,
                            Vector<String> const& hosts) -> ErrorOr<void> {
        JsonArray array;
        for (auto const& host : hosts) {
            auto exported = ray_native_host_pattern(host.bytes_as_string_view());
            if (!exported.has_value()) {
                TRY(diagnostic(
                    key,
                    "A native host spelling is outside Ray's portable ASCII host subset and was omitted"sv));
                continue;
            }
            array.must_append(exported.release_value());
        }
        result.selector_count += array.size();
        root.set(key, move(array));
        return {};
    };
    TRY(append_hosts("blacklist"sv, configuration.blacklist_hosts));
    TRY(append_hosts("whitelist"sv, configuration.whitelist_hosts));
    JsonArray protected_keywords;
    for (auto const& keyword : configuration.protected_url_keywords)
        protected_keywords.must_append(keyword);
    root.set("protected"sv, move(protected_keywords));

    JsonObject parser;
    HashTable<String> exported_user_agents;
    HashMap<String, IdentityProfile> exported_personas;
    auto user_agent_for = [&](StringView profile_id,
                              StringView path,
                              JsonObject& parser_output,
                              HashTable<String>& output_user_agents,
                              HashMap<String, IdentityProfile>& output_personas) -> ErrorOr<Optional<String>> {
        auto profile = configuration.profiles.first_matching(
            [&](auto const& value) { return value.id == profile_id; });
        if (!profile.has_value())
            return Error::from_string_literal(
                "Ray export references a missing native profile");
        bool has_unrepresentable_custom_value = profile->navigator.has_value() && any_of(profile->navigator->custom_properties, [](auto const& property) {
            return property.action == Web::Identity::NavigatorCustomPropertyAction::Set && property.value.is_string()
                && property.value.as_string().is_one_of("empty"sv, "[delete]"sv);
        });
        if (profile->mode != IdentityProfileMode::Replace || !profile->user_agent.has_value() || profile->user_agent->is_empty() || profile->user_agent->bytes().size() > maximum_user_agent_bytes || profile->user_agent->contains("${"sv) || contains_controls(profile->user_agent->bytes_as_string_view()) || profile->compatibility_mode.has_value() || profile->client_hints.has_value() || has_unrepresentable_custom_value) {
            TRY(diagnostic(
                path,
                has_unrepresentable_custom_value
                    ? "A custom navigator value collides with a Ray parser sentinel and cannot be exported without changing meaning; the row or containing selector was omitted"sv
                    : "This native profile is not an exact Ray literal replacement; the row or containing selector was omitted"sv));
            return Optional<String> {};
        }
        auto ua = *profile->user_agent;
        if (auto prior = output_personas.get(ua); prior.has_value()) {
            if (!same_persona(prior.value(), profile.value())) {
                TRY(diagnostic(
                    path,
                    "Two native profiles use the same HTTP User-Agent with different navigator semantics; the later reference was omitted"sv));
                return Optional<String> {};
            }
            return ua;
        }
        TRY(output_user_agents.try_set(ua));
        TRY(output_personas.try_set(ua, profile.value()));
        {
            if (profile->navigator.has_value()) {
                JsonObject properties;
                auto set_optional = [&](StringView key, Optional<String> const& value) {
                    if (value.has_value())
                        properties.set(key, *value);
                };
                auto const& nav = *profile->navigator;
                set_optional("appVersion"sv, nav.app_version);
                set_optional("platform"sv, nav.platform);
                set_optional("vendor"sv, nav.vendor);
                set_optional("product"sv, nav.product);
                set_optional("oscpu"sv, nav.oscpu);
                set_optional("productSub"sv, nav.product_sub);
                set_optional("buildID"sv, nav.build_id);
                set_optional("userAgent"sv, nav.user_agent);
                for (auto deleted : nav.deleted_properties) {
                    switch (deleted) {
                    case IdentityNavigatorProperty::AppVersion:
                        properties.set("appVersion"sv, "[delete]"sv);
                        break;
                    case IdentityNavigatorProperty::Platform:
                        properties.set("platform"sv, "[delete]"sv);
                        break;
                    case IdentityNavigatorProperty::Vendor:
                        properties.set("vendor"sv, "[delete]"sv);
                        break;
                    case IdentityNavigatorProperty::Product:
                        properties.set("product"sv, "[delete]"sv);
                        break;
                    case IdentityNavigatorProperty::Oscpu:
                        properties.set("oscpu"sv, "[delete]"sv);
                        break;
                    case IdentityNavigatorProperty::ProductSub:
                        properties.set("productSub"sv, "[delete]"sv);
                        break;
                    case IdentityNavigatorProperty::BuildID:
                        properties.set("buildID"sv, "[delete]"sv);
                        break;
                    case IdentityNavigatorProperty::UserAgent:
                        properties.set("userAgent"sv, "[delete]"sv);
                        break;
                    }
                }
                for (auto const& custom : nav.custom_properties) {
                    switch (custom.action) {
                    case Web::Identity::NavigatorCustomPropertyAction::Set:
                        properties.set(custom.property, custom.value);
                        break;
                    case Web::Identity::NavigatorCustomPropertyAction::Empty:
                        properties.set(custom.property, "empty"sv);
                        break;
                    case Web::Identity::NavigatorCustomPropertyAction::Delete:
                        properties.set(custom.property, "[delete]"sv);
                        break;
                    }
                }
                if (!properties.is_empty())
                    parser_output.set(ua, move(properties));
            }
        }
        return ua;
    };

    auto clone_exported_user_agents = [&]() -> ErrorOr<HashTable<String>> {
        HashTable<String> result;
        TRY(result.try_ensure_capacity(exported_user_agents.size()));
        for (auto const& user_agent : exported_user_agents)
            TRY(result.try_set(user_agent));
        return result;
    };
    auto commit_export_metadata = [&](JsonObject& parser_additions,
                                      HashTable<String>&& user_agents,
                                      HashMap<String, IdentityProfile>&& personas) {
        parser_additions.for_each_member([&](String const& user_agent, JsonValue const& properties) {
            parser.set(user_agent, properties);
        });
        exported_user_agents = move(user_agents);
        exported_personas = move(personas);
    };

    if (configuration.default_profile_id.has_value()) {
        auto ua = TRY(user_agent_for(*configuration.default_profile_id,
            "defaultProfileId"sv, parser, exported_user_agents, exported_personas));
        if (ua.has_value())
            root.set("ua"sv, ua.release_value());
    }
    JsonObject custom;
    if (configuration.selector_mode == IdentitySelectorMode::Custom) {
        if (configuration.custom_fallback_profile_ids.size() == 1) {
            auto ua = TRY(user_agent_for(configuration.custom_fallback_profile_ids[0],
                "customFallbackProfileIds"sv, parser, exported_user_agents, exported_personas));
            if (ua.has_value())
                custom.set("*"sv, ua.release_value());
        } else if (configuration.custom_fallback_profile_ids.size() > 1) {
            JsonObject staged_parser;
            auto staged_user_agents = TRY(clone_exported_user_agents());
            auto staged_personas = TRY(exported_personas.clone());
            JsonArray choices;
            bool valid = true;
            for (auto const& profile_id : configuration.custom_fallback_profile_ids) {
                auto ua = TRY(user_agent_for(profile_id, "customFallbackProfileIds"sv,
                    staged_parser, staged_user_agents, staged_personas));
                if (!ua.has_value()) {
                    valid = false;
                    break;
                }
                choices.must_append(ua.release_value());
            }
            if (valid) {
                commit_export_metadata(staged_parser, move(staged_user_agents), move(staged_personas));
                custom.set("*"sv, move(choices));
            }
        }
        HashTable<String> custom_keys;
        for (auto const& pool : configuration.custom_pools) {
            StringBuilder key_builder;
            bool valid = true;
            for (size_t index = 0; index < pool.host_patterns.size(); ++index) {
                auto host = ray_native_host_pattern(
                    pool.host_patterns[index].bytes_as_string_view());
                if (!host.has_value()) {
                    valid = false;
                    break;
                }
                if (index)
                    TRY(key_builder.try_append(", "sv));
                TRY(key_builder.try_append(host->bytes_as_string_view()));
            }
            if (!valid) {
                TRY(diagnostic(
                    pool.id,
                    "This native pool host group cannot be represented by Ray's portable hostname form"sv));
                continue;
            }
            auto key = TRY(key_builder.to_string());
            if (custom_keys.contains(key)) {
                TRY(diagnostic(
                    pool.id,
                    "Overlapping native groups collapse to the same Ray key and this pool was omitted"sv));
                continue;
            }

            // Stage persona metadata so an unsupported member cannot leave a parser entry or profile count behind
            // when the complete selector must be omitted.
            JsonObject staged_parser;
            auto staged_user_agents = TRY(clone_exported_user_agents());
            auto staged_personas = TRY(exported_personas.clone());
            JsonArray choices;
            for (auto const& id : pool.profile_ids) {
                auto ua = TRY(user_agent_for(id, pool.id,
                    staged_parser, staged_user_agents, staged_personas));
                if (!ua.has_value()) {
                    valid = false;
                    break;
                }
                choices.must_append(ua.release_value());
            }
            if (!valid)
                continue;

            commit_export_metadata(staged_parser, move(staged_user_agents), move(staged_personas));
            TRY(custom_keys.try_set(key));
            if (choices.size() == 1)
                custom.set(key, choices.values()[0]);
            else
                custom.set(key, move(choices));
            ++result.selector_count;
        }
        root.set("custom"sv, move(custom));
    }
    if (!parser.is_empty())
        root.set("parser"sv, move(parser));

    if (configuration.selector_mode == IdentitySelectorMode::Structured)
        TRY(diagnostic(
            "selectorMode"sv,
            "Structured native policy is exported as an empty Ray blacklist with its default profile; native site rules are listed separately as omitted"sv));
    if (configuration.selector_mode != IdentitySelectorMode::Custom && (!configuration.custom_pools.is_empty() || !configuration.custom_fallback_profile_ids.is_empty()))
        TRY(diagnostic(
            "custom"sv,
            "Native custom pools are inactive in the selected mode and were omitted from the Ray backup"sv));
    if (configuration.profiles.size() > exported_user_agents.size())
        TRY(diagnostic(
            "profiles"sv,
            "Unreferenced, unsupported, or conflicting native profiles were omitted from this selector-focused Ray backup"sv));
    if (!configuration.site_rules.is_empty())
        TRY(diagnostic(
            "siteRules"sv,
            "Native typed site rules have no equivalent Ray backup field and were omitted"sv));
    if (!configuration.window_overrides.is_empty() || !configuration.tab_overrides.is_empty())
        TRY(diagnostic(
            "contextOverrides"sv,
            "Native window/tab overrides are session context and are not included in a Ray backup"sv));
    if (configuration.google_site_rules_override_context)
        TRY(diagnostic(
            "googleSiteRulesOverrideContext"sv,
            "Native context precedence is not represented in a Ray backup"sv));
    TRY(diagnostic(
        "userAgentData"sv,
        "Ray's global Client Hints generation has no equivalent for native per-profile settings; export disables generated hints and does not claim request-header parity"sv));

    result.profile_count = exported_user_agents.size();
    result.json = root.serialized();
    if (result.json.bytes().size() > maximum_document_bytes)
        return Error::from_string_literal("Ray export exceeds its 8 MiB limit");
    return result;
}

}
