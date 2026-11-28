/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/CharacterTypes.h>
#include <AK/Find.h>
#include <AK/HashTable.h>
#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonParser.h>
#include <AK/JsonValue.h>
#include <AK/QuickSort.h>
#include <AK/StdLibExtras.h>
#include <LibWeb/CSS/Parser/RustSyntaxParsing.h>
#include <LibWeb/CSS/StyleScope.h>
#include <LibWeb/Customization/DocumentUserStyles.h>
#include <LibWeb/DOM/Document.h>
#include <LibWeb/HTML/LocalNavigable.h>
#include <LibWeb/Page/Page.h>
#include <LibWeb/ValueParserRustFFI.h>
#include <LibWebCommon/Customization/UserCSSResourcePolicy.h>
#include <LibWebCommon/Customization/UserStyleBundle.h>
#include <LibWebCommon/Loader/ContentBlocking.h>

namespace Web::Customization {

static constexpr size_t maximum_user_style_records = 256;
static constexpr size_t maximum_user_style_source_bytes = 2 * 1024 * 1024;
static constexpr size_t maximum_user_style_aggregate_source_bytes = 16 * 1024 * 1024;
static constexpr size_t maximum_user_style_aggregate_output_bytes = 16 * 1024 * 1024;
static constexpr size_t maximum_variable_count = 256;
static constexpr size_t maximum_variable_bytes = 128 * 1024;
static constexpr size_t maximum_disabled_hosts_per_style = 512;
static constexpr size_t maximum_disabled_host_bytes_per_style = 128 * 1024;
static constexpr size_t maximum_disabled_host_bytes_per_set = 4 * 1024 * 1024;

static bool valid_installation_id(StringView id)
{
    if (id.is_empty() || id.bytes().size() > 128)
        return false;
    return all_of(id.bytes(), [](u8 byte) {
        return is_ascii_alphanumeric(byte) || byte == '-' || byte == '_';
    });
}

static bool valid_variable_name(StringView name)
{
    if (name.length() < 3 || name.length() > 128 || !name.starts_with("--"sv))
        return false;
    return all_of(name.bytes(), [](u8 byte) {
        return is_ascii_alphanumeric(byte) || byte == '_' || byte == '-';
    });
}

extern "C" void copy_transformed_user_style(void* context, u16 const* data, size_t length);

extern "C" void copy_transformed_user_style(void* context, u16 const* data, size_t length)
{
    *static_cast<Utf16String*>(context) = Utf16String::from_utf16({ reinterpret_cast<char16_t const*>(data), length });
}

ErrorOr<Vector<UserStyleRecord>> parse_user_style_set(StringView encoded)
{
    if (encoded.is_empty())
        return Vector<UserStyleRecord> {};
    if (encoded.bytes().size() > maximum_user_style_set_bytes)
        return Error::from_string_literal("User style set exceeds its byte limit");
    auto parsed = TRY(JsonParser::parse(encoded));
    if (!parsed.is_object() || parsed.as_object().get_u32("version"sv) != 1u)
        return Error::from_string_literal("User style set has an unsupported version");
    auto styles = parsed.as_object().get_array("styles"sv);
    if (!styles.has_value() || styles->size() > maximum_user_style_records)
        return Error::from_string_literal("User style list is missing or too long");

    Vector<UserStyleRecord> records;
    for (auto const& value : styles->values()) {
        if (!value.is_object())
            return Error::from_string_literal("User style record must be an object");
        auto const& object = value.as_object();
        auto id = object.get_string("id"sv);
        auto revision = object.get_u32("revision"sv);
        auto incarnation = object.get_string("installationIncarnation"sv);
        auto order = object.get_i64("order"sv);
        auto source = object.get_string("source"sv);
        auto variables = object.get_array("variables"sv);
        auto disabled_hosts = object.get_array("disabledHosts"sv);
        if (!id.has_value() || !revision.has_value() || *revision == 0 || !order.has_value() || !source.has_value() || !variables.has_value())
            return Error::from_string_literal("User style record is missing fields");
        bool has_incarnation = object.has("installationIncarnation"sv);
        bool has_disabled_hosts = object.has("disabledHosts"sv);
        if (object.size() != 5 + static_cast<size_t>(has_incarnation) + static_cast<size_t>(has_disabled_hosts)
            || (has_incarnation && (!incarnation.has_value() || incarnation->is_empty() || incarnation->bytes().size() > 128))
            || (has_disabled_hosts && !disabled_hosts.has_value())
            || source->bytes().size() > maximum_user_style_source_bytes || variables->size() > maximum_variable_count)
            return Error::from_string_literal("User style record exceeds its limits");
        UserStyleRecord record { .installation_id = *id, .installation_incarnation = incarnation.value_or(String {}), .revision = *revision, .order = *order, .source = *source };
        if (disabled_hosts.has_value()) {
            if (disabled_hosts->size() > maximum_disabled_hosts_per_style)
                return Error::from_string_literal("User style site override list exceeds its count limit");
            HashTable<String> unique_hosts;
            size_t host_bytes = 0;
            for (auto const& host_value : disabled_hosts->values()) {
                if (!host_value.is_string())
                    return Error::from_string_literal("User style site override must be a host string");
                auto host = host_value.as_string();
                auto canonical = Web::canonical_content_blocking_host(host.bytes_as_string_view());
                if (!canonical.has_value() || canonical.value() != host || host.bytes().size() > maximum_disabled_host_bytes_per_style - min(host_bytes, maximum_disabled_host_bytes_per_style))
                    return Error::from_string_literal("User style site override host is invalid or too large");
                if (unique_hosts.set(host) != AK::HashSetResult::InsertedNewEntry)
                    return Error::from_string_literal("User style site override host is duplicated");
                host_bytes += host.bytes().size();
                record.disabled_hosts.append(move(host));
            }
        }
        HashTable<String> variable_names;
        size_t variable_bytes = 0;
        for (auto const& variable_value : variables->values()) {
            if (!variable_value.is_object() || (variable_value.as_object().size() != 2 && variable_value.as_object().size() != 3))
                return Error::from_string_literal("User style variable binding is malformed");
            auto name = variable_value.as_object().get_string("name"sv);
            auto value = variable_value.as_object().get_string("value"sv);
            auto allow_safe_png_url = variable_value.as_object().get_bool("allowSafePngUrl"sv);
            if (!name.has_value() || !value.has_value() || !valid_variable_name(name->bytes_as_string_view()))
                return Error::from_string_literal("User style variable binding is invalid");
            if (variable_value.as_object().size() == 3 && !allow_safe_png_url.has_value())
                return Error::from_string_literal("User style resource capability is invalid");
            if (allow_safe_png_url.value_or(false) && !is_safe_user_css_png_image_component_value(value->bytes_as_string_view()))
                return Error::from_string_literal("User style image binding is not a safe PNG data URL");
            if (variable_names.set(*name) != AK::HashSetResult::InsertedNewEntry)
                return Error::from_string_literal("User style variable binding is duplicated");
            if (value->bytes().size() > 8192 || name->bytes().size() > 128 || name->bytes().size() + value->bytes().size() > maximum_variable_bytes - min(variable_bytes, maximum_variable_bytes))
                return Error::from_string_literal("User style variable bindings exceed their byte limit");
            variable_bytes += name->bytes().size() + value->bytes().size();
            record.variables.append({ *name, *value, allow_safe_png_url.value_or(false) });
        }
        records.append(move(record));
    }
    return records;
}

static bool document_accepts_user_styles(DOM::Document const& document)
{
    // NB: Like Stylus, user styles target web content only; internal and resource pages are excluded.
    auto const& url = document.url();
    return url.scheme() == "http"sv || url.scheme() == "https"sv || url.scheme() == "file"sv;
}

static ErrorOr<void> validate_user_style_snapshot(ReadonlySpan<UserStyleRecord> records)
{
    if (records.size() > maximum_user_style_records)
        return Error::from_string_literal("User style list exceeds its count limit");

    size_t aggregate_source_bytes = 0;
    size_t aggregate_snapshot_bytes = 0;
    size_t aggregate_disabled_host_bytes = 0;
    for (size_t index = 0; index < records.size(); ++index) {
        auto const& record = records[index];
        auto id = record.installation_id.bytes_as_string_view();
        if (!valid_installation_id(id) || record.revision == 0)
            return Error::from_string_literal("User style identity is invalid");
        for (size_t previous = 0; previous < index; ++previous) {
            if (records[previous].installation_id == record.installation_id)
                return Error::from_string_literal("User style installation IDs must be unique");
        }

        auto source_bytes = record.source.bytes().size();
        if (source_bytes > maximum_user_style_source_bytes)
            return Error::from_string_literal("User style source exceeds its per-installation limit");
        if (source_bytes > maximum_user_style_aggregate_source_bytes - min(aggregate_source_bytes, maximum_user_style_aggregate_source_bytes))
            return Error::from_string_literal("User style source set exceeds its aggregate limit");
        aggregate_source_bytes += source_bytes;
        auto identity_bytes = id.bytes().size();
        if (identity_bytes > maximum_user_style_set_bytes - min(aggregate_snapshot_bytes, maximum_user_style_set_bytes))
            return Error::from_string_literal("User style snapshot exceeds its aggregate input limit");
        aggregate_snapshot_bytes += identity_bytes;

        if (record.variables.size() > maximum_variable_count)
            return Error::from_string_literal("User style variable count exceeds its limit");
        if (record.disabled_hosts.size() > maximum_disabled_hosts_per_style)
            return Error::from_string_literal("User style site override count exceeds its limit");
        size_t disabled_host_bytes = 0;
        HashTable<String> disabled_host_names;
        for (auto const& host : record.disabled_hosts) {
            auto canonical = Web::canonical_content_blocking_host(host.bytes_as_string_view());
            if (!canonical.has_value() || canonical.value() != host || disabled_host_names.set(host) != AK::HashSetResult::InsertedNewEntry)
                return Error::from_string_literal("User style site override is invalid");
            if (host.bytes().size() > maximum_disabled_host_bytes_per_style - min(disabled_host_bytes, maximum_disabled_host_bytes_per_style))
                return Error::from_string_literal("User style site override bytes exceed their limit");
            disabled_host_bytes += host.bytes().size();
            auto host_record_bytes = host.bytes().size() * 6 + 16;
            if (host_record_bytes > maximum_disabled_host_bytes_per_set - min(aggregate_disabled_host_bytes, maximum_disabled_host_bytes_per_set))
                return Error::from_string_literal("User style site override set exceeds its aggregate limit");
            aggregate_disabled_host_bytes += host_record_bytes;
        }
        HashTable<String> variable_names;
        size_t variable_bytes = 0;
        for (auto const& variable : record.variables) {
            auto name = variable.name.bytes_as_string_view();
            auto value = variable.value.bytes();
            if (!valid_variable_name(name) || name.bytes().size() > 128 || value.size() > 8192)
                return Error::from_string_literal("User style variable binding is invalid");
            if (variable.allows_safe_png_url && !is_safe_user_css_png_image_component_value(variable.value.bytes_as_string_view()))
                return Error::from_string_literal("User style image binding is invalid");
            if (variable_names.set(variable.name) != AK::HashSetResult::InsertedNewEntry)
                return Error::from_string_literal("User style variable binding is duplicated");
            auto binding_bytes = name.bytes().size() + value.size();
            if (binding_bytes > maximum_variable_bytes - min(variable_bytes, maximum_variable_bytes))
                return Error::from_string_literal("User style variable bindings exceed their limit");
            if (binding_bytes > maximum_user_style_set_bytes - min(aggregate_snapshot_bytes, maximum_user_style_set_bytes))
                return Error::from_string_literal("User style snapshot exceeds its aggregate input limit");
            variable_bytes += binding_bytes;
            aggregate_snapshot_bytes += binding_bytes;
        }
        if (source_bytes > maximum_user_style_set_bytes - min(aggregate_snapshot_bytes, maximum_user_style_set_bytes))
            return Error::from_string_literal("User style snapshot exceeds its aggregate input limit");
        aggregate_snapshot_bytes += source_bytes;
    }
    return {};
}

void apply_user_styles_to_document(DOM::Document& document, ReadonlySpan<UserStyleRecord> records, Function<void(Vector<AppliedUserStyle>)> on_success)
{
    // Internal and resource pages never receive user styles. Their document-scoped style state
    // cannot contain a previously applied customization sheet: URL changes to these pages use a
    // new Document, so there is nothing to remove here.
    if (!document_accepts_user_styles(document))
        return;

    // Snapshot-level mistakes reject everything. This is kept separate from per-installation
    // CSS failures below so one bad style cannot disable otherwise independent styles.
    if (auto validation = validate_user_style_snapshot(records); validation.is_error()) {
        dbgln("Customization: rejecting user style set for {}: {}", document.url(), validation.error());
        return;
    }

    auto document_host = Web::content_blocking_site(document.url());

    Vector<CSS::StyleScope::CustomizationUserStyleSheetInput> inputs;
    size_t aggregate_output_bytes = 0;
    UserCSSResourceBudget aggregate_image_budget;
    if (!records.is_empty()) {
        Vector<UserStyleRecord const*> ordered_records;
        ordered_records.ensure_capacity(records.size());
        for (auto const& record : records)
            ordered_records.append(&record);
        AK::quick_sort(ordered_records, [](auto const* left, auto const* right) {
            if (left->order != right->order)
                return left->order < right->order;
            return left->installation_id < right->installation_id;
        });

        for (auto const* record_pointer : ordered_records) {
            auto const& record = *record_pointer;
            if (!record.disabled_hosts.is_empty() && !document_host.has_value())
                continue;
            if (document_host.has_value() && record.disabled_hosts.contains_slow(document_host.value()))
                continue;
            UserStyleBundleInput bundle_input {
                .installation_id = record.installation_id,
                .revision = record.revision,
                .order = record.order,
                .enabled = true,
                .approved = true,
                .source = record.source,
            };
            auto bundle_inputs = Vector<UserStyleBundleInput> { move(bundle_input) };
            auto bundle = build_user_style_bundle(bundle_inputs, document.url());
            if (bundle.is_error()) {
                dbgln("Customization: skipping invalid user style {} for {}: {}", record.installation_id, document.url(), bundle.error());
                continue;
            }

            Vector<CSS::StyleScope::CustomizationUserStyleSheetInput> installation_inputs;
            size_t installation_output_bytes = 0;
            auto tentative_image_budget = aggregate_image_budget;
            bool installation_is_valid = true;
            for (auto& chunk : bundle.value().styles) {
                JsonArray bindings;
                for (auto const& variable : record.variables) {
                    JsonObject binding;
                    binding.set("name"sv, variable.name);
                    binding.set("value"sv, variable.value);
                    binding.set("allowSafePngUrl"sv, variable.allows_safe_png_url);
                    bindings.must_append(move(binding));
                }

                auto source = Utf16String::from_utf8(chunk.css_text.bytes_as_string_view());
                auto bindings_json = Utf16String::from_utf8(bindings.serialized());
                Utf16String transformed;
                if (!CSS::Parser::ValueParserFFI::rust_css_syntax_substitute_usercss_variables(
                        CSS::Parser::ffi_utf16_view(source),
                        CSS::Parser::ffi_utf16_view(bindings_json),
                        &transformed,
                        copy_transformed_user_style)) {
                    dbgln("Customization: skipping user style {} for {}: AST variable substitution failed", record.installation_id, document.url());
                    installation_is_valid = false;
                    break;
                }
                auto transformed_utf8 = transformed.to_utf8();
                auto measured_resources = check_user_css_resource_policy_and_measure_usage(transformed_utf8);
                if (measured_resources.is_error()) {
                    dbgln("Customization: skipping user style {} for {}: {}", record.installation_id, document.url(), user_css_resource_policy_violation_message(measured_resources.error().violation));
                    installation_is_valid = false;
                    break;
                }
                if (!tentative_image_budget.try_charge(measured_resources.value())) {
                    dbgln("Customization: skipping user style {} for {}: PNG image budget exceeded (64 MiB estimated expansion, 128 occurrences, 8 MiB decoded PNG bytes)", record.installation_id, document.url());
                    installation_is_valid = false;
                    break;
                }

                auto output_bytes = transformed_utf8.bytes().size();
                if (output_bytes > maximum_user_style_aggregate_output_bytes - min(installation_output_bytes, maximum_user_style_aggregate_output_bytes)) {
                    dbgln("Customization: skipping user style {} for {}: output exceeds limit", record.installation_id, document.url());
                    installation_is_valid = false;
                    break;
                }
                installation_output_bytes += output_bytes;
                installation_inputs.append({
                    .installation_id = move(chunk.installation_id),
                    .revision = chunk.revision,
                    .order = chunk.order,
                    .css_text = move(transformed),
                });
            }

            if (!installation_is_valid)
                continue;
            aggregate_image_budget = tentative_image_budget;
            if (installation_output_bytes > maximum_user_style_aggregate_output_bytes - min(aggregate_output_bytes, maximum_user_style_aggregate_output_bytes)) {
                dbgln("Customization: rejecting user style set for {}: aggregate output exceeds limit", document.url());
                return;
            }
            aggregate_output_bytes += installation_output_bytes;
            inputs.extend(move(installation_inputs));
        }
    }

    auto result = document.style_scope().replace_customization_user_style_sheets(inputs);
    if (result.is_error()) {
        dbgln("Customization: user styles were not applied to {}: {}", document.url(), result.error());
        return;
    }
    Vector<AppliedUserStyle> applied;
    HashTable<String> seen;
    for (auto const& input : inputs) {
        auto key = MUST(String::formatted("{}:{}", input.installation_id, input.revision));
        if (seen.contains(key))
            continue;
        seen.set(move(key));
        auto record = AK::find_if(records.begin(), records.end(), [&](auto const& candidate) {
            return candidate.installation_id == input.installation_id && candidate.revision == input.revision;
        });
        if (record == records.end() || record->installation_incarnation.is_empty())
            continue;
        applied.append({ record->installation_id, record->installation_incarnation, record->revision });
    }
    if (on_success)
        on_success(move(applied));
}

void apply_user_styles_to_page(Page& page, ReadonlySpan<UserStyleRecord> records, Function<void(DOM::Document&, Vector<AppliedUserStyle>)> on_document_applied)
{
    auto navigables = page.hosted_navigables();
    Vector<GC::Root<DOM::Document>> documents;
    documents.ensure_capacity(navigables.size());
    for (auto const& navigable : navigables) {
        auto document = navigable->active_document();
        if (!document || !document->is_html_document() || document->has_been_destroyed()
            || document->is_initial_about_blank() || !document->is_active() || !document->is_fully_active())
            continue;
        documents.append(GC::make_root(*document));
    }

    for (auto const& rooted_document : documents) {
        auto& document = *rooted_document;
        auto is_current_active_document = [&] {
            if (document.has_been_destroyed() || document.is_initial_about_blank()
                || !document.is_html_document() || !document.is_active() || !document.is_fully_active())
                return false;
            auto navigable = document.navigable();
            return navigable && &navigable->page() == &page && navigable->active_document().ptr() == &document;
        };

        if (!is_current_active_document())
            continue;

        // Finish any style transaction that flew with the old owned sheet set before replacing
        // those sheets and invalidating style-environment caches.
        document.update_style();
        if (!is_current_active_document())
            continue;

        apply_user_styles_to_document(document, records, [&](Vector<AppliedUserStyle> applied) {
            if (on_document_applied)
                on_document_applied(document, move(applied));
        });
    }
}

}
