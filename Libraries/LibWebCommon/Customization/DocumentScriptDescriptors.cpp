/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/CharacterTypes.h>
#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonParser.h>
#include <AK/JsonValue.h>
#include <AK/NumericLimits.h>
#include <AK/StdLibExtras.h>
#include <LibWebCommon/Customization/DocumentScriptDescriptors.h>

namespace Web::Customization {

static constexpr u32 WIRE_VERSION = 1;
static constexpr size_t MAX_DESCRIPTOR_COUNT = 256;
static constexpr size_t MAX_SOURCE_BYTES = 2 * 1024 * 1024;
static constexpr size_t MAX_TOTAL_SOURCE_BYTES = 16 * 1024 * 1024;
static constexpr size_t MAX_ENCODED_BYTES = 32 * 1024 * 1024;
static constexpr size_t MAX_ID_BYTES = 128;
static constexpr size_t MAX_PATTERNS_PER_DESCRIPTOR = 4096;
static constexpr size_t MAX_TOTAL_PATTERN_COUNT = 8192;
static constexpr size_t MAX_TOTAL_PATTERN_BYTES = 4 * 1024 * 1024;
static constexpr size_t MAX_TOTAL_METADATA_BYTES = 1024 * 1024;
static constexpr size_t ENCODED_ROOT_OVERHEAD = 64;
static constexpr size_t ENCODED_DESCRIPTOR_OVERHEAD = 512;

struct ValidationBudget {
    size_t total_source_bytes { 0 };
    size_t total_pattern_count { 0 };
    size_t total_pattern_bytes { 0 };
    size_t total_metadata_bytes { 0 };
    size_t encoded_upper_bound { ENCODED_ROOT_OVERHEAD };
};

static Error invalid_wire_data(StringView message = "Invalid document script descriptor data"sv)
{
    return Error::from_string_view(message);
}

static bool valid_id(StringView id)
{
    if (id.is_empty() || id.bytes().size() > MAX_ID_BYTES)
        return false;
    for (auto ch : id.bytes()) {
        if (!(is_ascii_alphanumeric(ch) || ch == '-' || ch == '_'))
            return false;
    }
    return true;
}

static bool valid_stage(WireDocumentScriptRunStage stage)
{
    switch (stage) {
    case WireDocumentScriptRunStage::Start:
    case WireDocumentScriptRunStage::End:
    case WireDocumentScriptRunStage::Idle:
        return true;
    }
    return false;
}

static StringView stage_name(WireDocumentScriptRunStage stage)
{
    switch (stage) {
    case WireDocumentScriptRunStage::Start:
        return "start"sv;
    case WireDocumentScriptRunStage::End:
        return "end"sv;
    case WireDocumentScriptRunStage::Idle:
        return "idle"sv;
    }
    VERIFY_NOT_REACHED();
}

static Optional<WireDocumentScriptRunStage> parse_stage(StringView value)
{
    if (value == "start"sv)
        return WireDocumentScriptRunStage::Start;
    if (value == "end"sv)
        return WireDocumentScriptRunStage::End;
    if (value == "idle"sv)
        return WireDocumentScriptRunStage::Idle;
    return {};
}

static ReadonlySpan<String> pattern_list(URLMatcherPatterns const& patterns, size_t index)
{
    switch (index) {
    case 0:
        return patterns.matches;
    case 1:
        return patterns.includes;
    case 2:
        return patterns.excludes;
    case 3:
        return patterns.exclude_matches;
    default:
        VERIFY_NOT_REACHED();
    }
}

static ErrorOr<void> add_bounded(size_t& value, size_t amount, size_t limit, StringView message)
{
    if (amount > limit || value > limit - amount)
        return invalid_wire_data(message);
    value += amount;
    return {};
}

static ErrorOr<size_t> escaped_json_string_upper_bound(StringView value)
{
    size_t size = 2; // quotes
    for (auto byte : value.bytes()) {
        size_t increment = byte == '"' || byte == '\\' ? 2 : (byte < 0x20 ? 6 : 1);
        if (increment > NumericLimits<size_t>::max() - size)
            return invalid_wire_data("Encoded descriptor size overflow"sv);
        size += increment;
    }
    return size;
}

static ErrorOr<void> validate_descriptor(WireDocumentScriptDescriptor const& descriptor, HashTable<String>& ids, ValidationBudget& budget)
{
    if (!valid_id(descriptor.installation_id.bytes_as_string_view()) || descriptor.revision == 0 || !valid_stage(descriptor.stage))
        return invalid_wire_data("Descriptor identity, revision, or stage is invalid"sv);
    if (ids.set(descriptor.installation_id) != AK::HashSetResult::InsertedNewEntry)
        return invalid_wire_data("Descriptor installation IDs must be unique"sv);
    auto source_bytes = descriptor.source.bytes().size();
    if (source_bytes > MAX_SOURCE_BYTES)
        return invalid_wire_data("Descriptor source exceeds a byte limit"sv);
    TRY(add_bounded(budget.total_source_bytes, source_bytes, MAX_TOTAL_SOURCE_BYTES, "Aggregate source exceeds 16 MiB"sv));
    TRY(add_bounded(budget.total_metadata_bytes, descriptor.installation_id.bytes().size() + ENCODED_DESCRIPTOR_OVERHEAD, MAX_TOTAL_METADATA_BYTES, "Descriptor metadata exceeds 1 MiB"sv));
    TRY(add_bounded(budget.encoded_upper_bound, ENCODED_DESCRIPTOR_OVERHEAD, MAX_ENCODED_BYTES, "Conservative encoded descriptor budget exceeds 32 MiB"sv));
    TRY(add_bounded(budget.encoded_upper_bound, TRY(escaped_json_string_upper_bound(descriptor.installation_id.bytes_as_string_view())), MAX_ENCODED_BYTES, "Conservative encoded descriptor budget exceeds 32 MiB"sv));
    TRY(add_bounded(budget.encoded_upper_bound, TRY(escaped_json_string_upper_bound(descriptor.source.bytes_as_string_view())), MAX_ENCODED_BYTES, "Conservative encoded descriptor budget exceeds 32 MiB"sv));

    size_t total_patterns = 0;
    for (size_t index = 0; index < 4; ++index) {
        for (auto const& pattern : pattern_list(descriptor.patterns, index)) {
            if (pattern.is_empty() || pattern.bytes().size() > 8192)
                return invalid_wire_data("URL pattern is empty or exceeds its byte limit"sv);
            ++total_patterns;
            TRY(add_bounded(budget.total_pattern_count, 1, MAX_TOTAL_PATTERN_COUNT, "Aggregate URL pattern count exceeds 8192"sv));
            TRY(add_bounded(budget.total_pattern_bytes, pattern.bytes().size(), MAX_TOTAL_PATTERN_BYTES, "Aggregate URL pattern metadata exceeds 4 MiB"sv));
            TRY(add_bounded(budget.encoded_upper_bound, TRY(escaped_json_string_upper_bound(pattern.bytes_as_string_view())), MAX_ENCODED_BYTES, "Conservative encoded descriptor budget exceeds 32 MiB"sv));
            TRY(add_bounded(budget.encoded_upper_bound, 3, MAX_ENCODED_BYTES, "Conservative encoded descriptor budget exceeds 32 MiB"sv)); // quotes and comma
        }
    }
    if (total_patterns > MAX_PATTERNS_PER_DESCRIPTOR)
        return invalid_wire_data("Descriptor has too many URL patterns"sv);

    auto matcher = URLMatcher::create(descriptor.patterns);
    if (matcher.is_error())
        return invalid_wire_data("Descriptor URL patterns are invalid"sv);
    return {};
}

static void append_patterns(JsonObject& output, StringView name, ReadonlySpan<String> patterns)
{
    JsonArray array;
    for (auto const& pattern : patterns)
        array.must_append(pattern);
    output.set(name, move(array));
}

ErrorOr<String> serialize_wire_document_script_descriptors(ReadonlySpan<WireDocumentScriptDescriptor> descriptors)
{
    if (descriptors.size() > MAX_DESCRIPTOR_COUNT)
        return invalid_wire_data("Too many document script descriptors"sv);

    HashTable<String> ids;
    ValidationBudget budget;
    for (auto const& descriptor : descriptors)
        TRY(validate_descriptor(descriptor, ids, budget));

    JsonArray records;
    for (auto const& descriptor : descriptors) {
        JsonObject record;
        record.set("id"sv, descriptor.installation_id);
        record.set("revision"sv, descriptor.revision);
        record.set("source"sv, descriptor.source);
        record.set("stage"sv, stage_name(descriptor.stage));
        record.set("order"sv, descriptor.order);
        append_patterns(record, "matches"sv, descriptor.patterns.matches);
        append_patterns(record, "includes"sv, descriptor.patterns.includes);
        append_patterns(record, "excludes"sv, descriptor.patterns.excludes);
        append_patterns(record, "excludeMatches"sv, descriptor.patterns.exclude_matches);
        record.set("noframes"sv, descriptor.patterns.noframes);
        records.must_append(move(record));
    }
    JsonObject root;
    root.set("version"sv, WIRE_VERSION);
    root.set("descriptors"sv, move(records));
    auto serialized = root.serialized();
    if (serialized.bytes().size() > MAX_ENCODED_BYTES)
        return invalid_wire_data("Serialized descriptor snapshot exceeds 32 MiB"sv);
    return serialized;
}

static ErrorOr<Vector<String>> parse_pattern_array(JsonObject const& object, StringView key)
{
    auto value = object.get(key);
    if (!value.has_value() || !value->is_array())
        return invalid_wire_data("Pattern list is missing or malformed"sv);
    Vector<String> patterns;
    if (value->as_array().size() > MAX_PATTERNS_PER_DESCRIPTOR)
        return invalid_wire_data("Pattern list exceeds its count limit"sv);
    for (auto const& item : value->as_array().values()) {
        if (!item.is_string())
            return invalid_wire_data("Pattern list contains a non-string value"sv);
        patterns.append(item.as_string());
    }
    return patterns;
}

ErrorOr<Vector<WireDocumentScriptDescriptor>> parse_wire_document_script_descriptors(StringView source)
{
    if (source.bytes().size() > MAX_ENCODED_BYTES)
        return invalid_wire_data("Encoded descriptor snapshot exceeds 32 MiB"sv);
    auto parsed = TRY(JsonParser::parse(source));
    if (!parsed.is_object())
        return invalid_wire_data("Descriptor snapshot root must be an object"sv);
    auto const& root = parsed.as_object();
    if (root.size() != 2 || root.get_u32("version"sv) != WIRE_VERSION)
        return invalid_wire_data("Unsupported descriptor snapshot version"sv);
    auto records_value = root.get("descriptors"sv);
    if (!records_value.has_value() || !records_value->is_array() || records_value->as_array().size() > MAX_DESCRIPTOR_COUNT)
        return invalid_wire_data("Descriptor list is missing or exceeds its count limit"sv);

    Vector<WireDocumentScriptDescriptor> descriptors;
    HashTable<String> ids;
    ValidationBudget budget;
    for (auto const& record_value : records_value->as_array().values()) {
        if (!record_value.is_object())
            return invalid_wire_data("Descriptor entry must be an object"sv);
        auto const& record = record_value.as_object();
        if (record.size() != 10)
            return invalid_wire_data("Descriptor entry has unexpected fields"sv);
        auto id = record.get_string("id"sv);
        auto revision = record.get_u32("revision"sv);
        auto script_source = record.get_string("source"sv);
        auto stage_value = record.get_string("stage"sv);
        auto order = record.get_i64("order"sv);
        auto noframes = record.get_bool("noframes"sv);
        if (!id.has_value() || !revision.has_value() || !script_source.has_value() || !stage_value.has_value() || !order.has_value() || !noframes.has_value())
            return invalid_wire_data("Descriptor entry is missing required fields"sv);
        auto stage = parse_stage(*stage_value);
        if (!stage.has_value())
            return invalid_wire_data("Descriptor run stage is invalid"sv);

        WireDocumentScriptDescriptor descriptor {
            .installation_id = *id,
            .revision = *revision,
            .source = *script_source,
            .patterns = {
                .matches = TRY(parse_pattern_array(record, "matches"sv)),
                .includes = TRY(parse_pattern_array(record, "includes"sv)),
                .excludes = TRY(parse_pattern_array(record, "excludes"sv)),
                .exclude_matches = TRY(parse_pattern_array(record, "excludeMatches"sv)),
                .noframes = *noframes,
            },
            .stage = *stage,
            .order = *order,
        };
        TRY(validate_descriptor(descriptor, ids, budget));
        descriptors.append(move(descriptor));
    }
    return descriptors;
}

}
