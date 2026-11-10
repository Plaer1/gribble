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

static constexpr u32 WIRE_VERSION = 2;
static constexpr size_t MAX_DESCRIPTOR_COUNT = 256;
static constexpr size_t MAX_SOURCE_BYTES = 2 * 1024 * 1024;
static constexpr size_t MAX_TOTAL_SOURCE_BYTES = 16 * 1024 * 1024;
static constexpr size_t MAX_ENCODED_BYTES = 32 * 1024 * 1024;
static constexpr size_t MAX_ID_BYTES = 128;
static constexpr size_t MAX_PATTERNS_PER_DESCRIPTOR = 4096;
static constexpr size_t MAX_TOTAL_PATTERN_COUNT = 8192;
static constexpr size_t MAX_TOTAL_PATTERN_BYTES = 4 * 1024 * 1024;
static constexpr size_t MAX_TOTAL_METADATA_BYTES = 1024 * 1024;
static constexpr size_t MAX_GM_PAYLOAD_BYTES = 8 * 1024 * 1024;
static constexpr size_t ENCODED_ROOT_OVERHEAD = 64;
static constexpr size_t ENCODED_DESCRIPTOR_OVERHEAD = 512;
static constexpr u32 VALUE_BLOB_MAGIC = 0x5356424c; // "LBVS" little-endian
static constexpr u16 VALUE_BLOB_VERSION = 1;
static constexpr size_t MAX_VALUE_KEY_BYTES = 1024;
static constexpr size_t MAX_VALUE_BYTES = 1024 * 1024;
static constexpr size_t VALUE_BLOB_HEADER_BYTES = 8;
static constexpr size_t VALUE_SET_LENGTH_BYTES = 4;
static constexpr size_t VALUE_SET_HEADER_BYTES = 12;
static constexpr size_t VALUE_ENTRY_HEADER_BYTES = 8;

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
    if (descriptor.needs_values && descriptor.gm.is_empty())
        return invalid_wire_data("Stored-value API descriptor has no GM payload"sv);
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
    if (descriptor.gm.bytes().size() > MAX_GM_PAYLOAD_BYTES)
        return invalid_wire_data("Descriptor GM payload exceeds 8 MiB"sv);
    if (!descriptor.gm.is_empty())
        TRY(add_bounded(budget.encoded_upper_bound, TRY(escaped_json_string_upper_bound(descriptor.gm.bytes_as_string_view())), MAX_ENCODED_BYTES, "Conservative encoded descriptor budget exceeds 32 MiB"sv));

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
        record.set("needsValues"sv, descriptor.needs_values);
        if (!descriptor.gm.is_empty())
            record.set("gm"sv, descriptor.gm);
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
        auto gm = record.get_string("gm"sv);
        auto needs_values = record.get_bool("needsValues"sv);
        if (record.size() != (gm.has_value() ? 12u : 11u))
            return invalid_wire_data("Descriptor entry has unexpected fields"sv);
        auto id = record.get_string("id"sv);
        auto revision = record.get_u32("revision"sv);
        auto script_source = record.get_string("source"sv);
        auto stage_value = record.get_string("stage"sv);
        auto order = record.get_i64("order"sv);
        auto noframes = record.get_bool("noframes"sv);
        if (!id.has_value() || !revision.has_value() || !script_source.has_value() || !stage_value.has_value() || !order.has_value() || !noframes.has_value() || !needs_values.has_value())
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
            .needs_values = *needs_values,
            .gm = gm.value_or(String {}),
        };
        TRY(validate_descriptor(descriptor, ids, budget));
        descriptors.append(move(descriptor));
    }
    return descriptors;
}

static ErrorOr<void> add_value_blob_size(size_t& total, size_t amount)
{
    if (amount > maximum_document_script_value_blob_bytes || total > maximum_document_script_value_blob_bytes - amount)
        return invalid_wire_data("Document script value sidecar exceeds 32 MiB"sv);
    total += amount;
    return {};
}

static ErrorOr<String> value_blob_utf8_string(ReadonlyBytes bytes)
{
    return String::from_utf8(StringView { reinterpret_cast<char const*>(bytes.data()), bytes.size() });
}

static ErrorOr<void> validate_value_set(WireDocumentScriptValueSet const& value_set, ReadonlySpan<WireDocumentScriptDescriptor> descriptors, HashTable<String>& seen_installations, size_t& total_entries, size_t& blob_size)
{
    auto id = value_set.installation_id.bytes_as_string_view();
    if (!valid_id(id) || value_set.revision == 0 || value_set.values.size() > maximum_document_script_values_per_installation)
        return invalid_wire_data("Stored-value set identity or count is invalid"sv);
    if (seen_installations.set(value_set.installation_id) != AK::HashSetResult::InsertedNewEntry)
        return invalid_wire_data("Stored-value sets contain a duplicate installation"sv);

    bool descriptor_found = false;
    for (auto const& descriptor : descriptors) {
        if (descriptor.installation_id == value_set.installation_id && descriptor.revision == value_set.revision && descriptor.needs_values) {
            descriptor_found = true;
            break;
        }
    }
    if (!descriptor_found)
        return invalid_wire_data("Stored values do not match a document script descriptor"sv);

    if (id.bytes().size() > NumericLimits<u16>::max())
        return invalid_wire_data("Stored-value installation ID is too long"sv);
    TRY(add_value_blob_size(blob_size, VALUE_SET_LENGTH_BYTES + VALUE_SET_HEADER_BYTES + id.bytes().size()));

    HashTable<String> seen_keys;
    size_t installation_bytes = 0;
    for (auto const& value : value_set.values) {
        auto key = value.key.bytes_as_string_view();
        auto serialized_value = value.serialized_value.bytes_as_string_view();
        if (key.is_empty() || key.bytes().size() > MAX_VALUE_KEY_BYTES || serialized_value.bytes().size() > MAX_VALUE_BYTES)
            return invalid_wire_data("Stored-value key or value exceeds its per-entry limit"sv);
        if (key.bytes().size() > NumericLimits<u16>::max() || serialized_value.bytes().size() > NumericLimits<u32>::max())
            return invalid_wire_data("Stored-value entry length is out of range"sv);
        if (seen_keys.set(value.key) != AK::HashSetResult::InsertedNewEntry)
            return invalid_wire_data("Stored-value set contains a duplicate key"sv);
        if (total_entries >= maximum_document_script_values_per_document)
            return invalid_wire_data("Document script values exceed 20,000 entries"sv);
        ++total_entries;

        auto entry_bytes = key.bytes().size() + serialized_value.bytes().size();
        if (entry_bytes > maximum_document_script_value_bytes_per_installation || installation_bytes > maximum_document_script_value_bytes_per_installation - entry_bytes)
            return invalid_wire_data("Stored-value installation exceeds 16 MiB"sv);
        installation_bytes += entry_bytes;
        TRY(add_value_blob_size(blob_size, VALUE_ENTRY_HEADER_BYTES + entry_bytes));
    }
    return {};
}

static void write_u16(ByteBuffer& buffer, size_t& offset, u16 value)
{
    buffer[offset++] = static_cast<u8>(value);
    buffer[offset++] = static_cast<u8>(value >> 8);
}

static void write_u32(ByteBuffer& buffer, size_t& offset, u32 value)
{
    for (unsigned shift = 0; shift < 32; shift += 8)
        buffer[offset++] = static_cast<u8>(value >> shift);
}

static void write_bytes(ByteBuffer& buffer, size_t& offset, ReadonlyBytes bytes)
{
    if (!bytes.is_empty())
        __builtin_memcpy(buffer.offset_pointer(offset), bytes.data(), bytes.size());
    offset += bytes.size();
}

ErrorOr<ByteBuffer> serialize_wire_document_script_values(ReadonlySpan<WireDocumentScriptValueSet> value_sets, ReadonlySpan<WireDocumentScriptDescriptor> descriptors)
{
    if (value_sets.size() > MAX_DESCRIPTOR_COUNT || value_sets.size() > NumericLimits<u16>::max())
        return invalid_wire_data("Stored-value installation count exceeds its limit"sv);

    size_t expected_value_sets = 0;
    for (auto const& descriptor : descriptors) {
        if (descriptor.needs_values)
            ++expected_value_sets;
    }
    if (value_sets.size() != expected_value_sets)
        return invalid_wire_data("Stored-value sidecar must contain one record for every value-enabled descriptor"sv);

    HashTable<String> seen_installations;
    size_t total_entries = 0;
    size_t blob_size = VALUE_BLOB_HEADER_BYTES;
    for (auto const& value_set : value_sets)
        TRY(validate_value_set(value_set, descriptors, seen_installations, total_entries, blob_size));

    auto buffer = TRY(ByteBuffer::create_uninitialized(blob_size));
    size_t offset = 0;
    write_u32(buffer, offset, VALUE_BLOB_MAGIC);
    write_u16(buffer, offset, VALUE_BLOB_VERSION);
    write_u16(buffer, offset, static_cast<u16>(value_sets.size()));
    for (auto const& value_set : value_sets) {
        auto id = value_set.installation_id.bytes_as_string_view();
        size_t record_size = VALUE_SET_HEADER_BYTES + id.bytes().size();
        for (auto const& value : value_set.values)
            record_size += VALUE_ENTRY_HEADER_BYTES + value.key.bytes().size() + value.serialized_value.bytes().size();
        write_u32(buffer, offset, static_cast<u32>(record_size));
        write_u16(buffer, offset, static_cast<u16>(id.bytes().size()));
        write_u16(buffer, offset, 0);
        write_u32(buffer, offset, value_set.revision);
        write_u32(buffer, offset, static_cast<u32>(value_set.values.size()));
        write_bytes(buffer, offset, id.bytes());
        for (auto const& value : value_set.values) {
            auto key = value.key.bytes_as_string_view();
            auto serialized_value = value.serialized_value.bytes_as_string_view();
            write_u16(buffer, offset, static_cast<u16>(key.bytes().size()));
            write_u16(buffer, offset, 0);
            write_u32(buffer, offset, static_cast<u32>(serialized_value.bytes().size()));
            write_bytes(buffer, offset, key.bytes());
            write_bytes(buffer, offset, serialized_value.bytes());
        }
    }
    VERIFY(offset == blob_size);
    return buffer;
}

class ValueBlobReader {
public:
    explicit ValueBlobReader(ReadonlyBytes bytes)
        : m_bytes(bytes)
    {
    }

    ErrorOr<u16> read_u16()
    {
        if (m_offset > m_bytes.size() || m_bytes.size() - m_offset < 2)
            return invalid_wire_data("Stored-value sidecar is truncated"sv);
        auto value = static_cast<u16>(m_bytes[m_offset]) | (static_cast<u16>(m_bytes[m_offset + 1]) << 8);
        m_offset += 2;
        return value;
    }

    ErrorOr<u32> read_u32()
    {
        if (m_offset > m_bytes.size() || m_bytes.size() - m_offset < 4)
            return invalid_wire_data("Stored-value sidecar is truncated"sv);
        u32 value = 0;
        for (unsigned shift = 0; shift < 32; shift += 8)
            value |= static_cast<u32>(m_bytes[m_offset++]) << shift;
        return value;
    }

    ErrorOr<ReadonlyBytes> read_bytes(size_t length)
    {
        if (m_offset > m_bytes.size() || length > m_bytes.size() - m_offset)
            return invalid_wire_data("Stored-value sidecar length exceeds its buffer"sv);
        auto result = m_bytes.slice(m_offset, length);
        m_offset += length;
        return result;
    }

    size_t offset() const { return m_offset; }
    size_t size() const { return m_bytes.size(); }

private:
    ReadonlyBytes m_bytes;
    size_t m_offset { 0 };
};

static ErrorOr<WireDocumentScriptValueSet> parse_value_record(ReadonlyBytes bytes, ReadonlySpan<WireDocumentScriptDescriptor> descriptors)
{
    ValueBlobReader reader(bytes);
    auto id_length = TRY(reader.read_u16());
    auto reserved = TRY(reader.read_u16());
    auto revision = TRY(reader.read_u32());
    auto values_count = TRY(reader.read_u32());
    if (reserved != 0 || id_length == 0 || id_length > MAX_ID_BYTES || values_count > maximum_document_script_values_per_installation)
        return invalid_wire_data("Stored-value installation header is invalid"sv);
    auto id_bytes = TRY(reader.read_bytes(id_length));
    auto id = TRY(value_blob_utf8_string(id_bytes));
    if (!valid_id(id.bytes_as_string_view()) || revision == 0)
        return invalid_wire_data("Stored-value installation identity is invalid"sv);

    bool descriptor_found = false;
    for (auto const& descriptor : descriptors) {
        if (descriptor.installation_id == id && descriptor.revision == revision && descriptor.needs_values) {
            descriptor_found = true;
            break;
        }
    }
    if (!descriptor_found)
        return invalid_wire_data("Stored values do not match a value-enabled document script descriptor"sv);

    if (values_count > (reader.size() - reader.offset()) / (VALUE_ENTRY_HEADER_BYTES + 1))
        return invalid_wire_data("Stored-value record cannot contain its declared entry count"sv);

    WireDocumentScriptValueSet value_set { .installation_id = move(id), .revision = revision, .values = {} };
    value_set.values.ensure_capacity(values_count);
    HashTable<String> seen_keys;
    size_t installation_bytes = 0;
    for (size_t value_index = 0; value_index < values_count; ++value_index) {
        auto key_length = TRY(reader.read_u16());
        auto value_reserved = TRY(reader.read_u16());
        auto value_length = TRY(reader.read_u32());
        if (value_reserved != 0 || key_length == 0 || key_length > MAX_VALUE_KEY_BYTES || value_length > MAX_VALUE_BYTES)
            return invalid_wire_data("Stored-value entry header is invalid"sv);
        auto key_bytes = TRY(reader.read_bytes(key_length));
        auto value_bytes = TRY(reader.read_bytes(value_length));
        auto key = TRY(value_blob_utf8_string(key_bytes));
        auto serialized_value = TRY(value_blob_utf8_string(value_bytes));
        if (key.is_empty() || seen_keys.set(key) != AK::HashSetResult::InsertedNewEntry)
            return invalid_wire_data("Stored-value key is invalid or duplicated"sv);
        auto entry_bytes = static_cast<size_t>(key_length) + static_cast<size_t>(value_length);
        if (entry_bytes > maximum_document_script_value_bytes_per_installation || installation_bytes > maximum_document_script_value_bytes_per_installation - entry_bytes)
            return invalid_wire_data("Stored-value installation exceeds 16 MiB"sv);
        installation_bytes += entry_bytes;
        value_set.values.append({ move(key), move(serialized_value) });
    }
    if (reader.offset() != reader.size())
        return invalid_wire_data("Stored-value record has trailing bytes"sv);
    return value_set;
}

static Optional<String> value_record_installation_id(ReadonlyBytes bytes)
{
    ValueBlobReader reader(bytes);
    auto id_length = reader.read_u16();
    auto reserved = reader.read_u16();
    if (id_length.is_error() || reserved.is_error() || reserved.value() != 0 || id_length.value() == 0 || id_length.value() > MAX_ID_BYTES)
        return {};
    auto revision = reader.read_u32();
    auto count = reader.read_u32();
    if (revision.is_error() || count.is_error())
        return {};
    auto id_bytes = reader.read_bytes(id_length.value());
    if (id_bytes.is_error())
        return {};
    auto id = value_blob_utf8_string(id_bytes.value());
    if (id.is_error() || !valid_id(id.value().bytes_as_string_view()))
        return {};
    return id.release_value();
}

ErrorOr<WireDocumentScriptValueBlobParseResult> parse_wire_document_script_values(ReadonlyBytes bytes, ReadonlySpan<WireDocumentScriptDescriptor> descriptors)
{
    if (bytes.is_empty()) {
        WireDocumentScriptValueBlobParseResult result;
        for (auto const& descriptor : descriptors) {
            if (descriptor.needs_values)
                result.rejected_installation_ids.append(descriptor.installation_id);
        }
        return result;
    }
    if (bytes.size() > maximum_document_script_value_blob_bytes || bytes.size() < VALUE_BLOB_HEADER_BYTES)
        return invalid_wire_data("Stored-value sidecar exceeds 32 MiB or is truncated"sv);

    ValueBlobReader reader(bytes);
    if (TRY(reader.read_u32()) != VALUE_BLOB_MAGIC || TRY(reader.read_u16()) != VALUE_BLOB_VERSION)
        return invalid_wire_data("Stored-value sidecar header is invalid"sv);
    auto record_count = TRY(reader.read_u16());
    if (record_count > MAX_DESCRIPTOR_COUNT)
        return invalid_wire_data("Stored-value sidecar has an invalid installation count"sv);

    WireDocumentScriptValueBlobParseResult result;
    result.value_sets.ensure_capacity(record_count);
    HashTable<String> seen_ids;
    HashTable<String> rejected_ids;
    size_t total_entries = 0;
    for (size_t record_index = 0; record_index < record_count; ++record_index) {
        auto record_length = TRY(reader.read_u32());
        if (record_length < VALUE_SET_HEADER_BYTES || record_length > reader.size() - reader.offset())
            return invalid_wire_data("Stored-value sidecar record boundary is invalid"sv);
        auto record_bytes = TRY(reader.read_bytes(record_length));
        auto id = value_record_installation_id(record_bytes);
        auto parsed_record = parse_value_record(record_bytes, descriptors);
        if (parsed_record.is_error()) {
            if (!id.has_value())
                return invalid_wire_data("Malformed value record has no safely identifiable installation"sv);
            if (rejected_ids.set(*id) == AK::HashSetResult::InsertedNewEntry)
                result.rejected_installation_ids.append(*id);
            result.value_sets.remove_all_matching([&](auto const& previous) { return previous.installation_id == *id; });
            continue;
        }
        auto value_set = parsed_record.release_value();
        if (rejected_ids.contains(value_set.installation_id))
            continue;
        if (seen_ids.set(value_set.installation_id) != AK::HashSetResult::InsertedNewEntry) {
            result.value_sets.remove_all_matching([&](auto const& previous) { return previous.installation_id == value_set.installation_id; });
            if (rejected_ids.set(value_set.installation_id) == AK::HashSetResult::InsertedNewEntry)
                result.rejected_installation_ids.append(value_set.installation_id);
            continue;
        }
        if (value_set.values.size() > maximum_document_script_values_per_document - total_entries)
            return invalid_wire_data("Document script values exceed 20,000 entries"sv);
        total_entries += value_set.values.size();
        result.value_sets.append(move(value_set));
    }
    if (reader.offset() != reader.size())
        return invalid_wire_data("Stored-value sidecar has trailing bytes"sv);

    for (auto const& descriptor : descriptors) {
        if (!descriptor.needs_values || seen_ids.contains(descriptor.installation_id))
            continue;
        if (rejected_ids.set(descriptor.installation_id) == AK::HashSetResult::InsertedNewEntry)
            result.rejected_installation_ids.append(descriptor.installation_id);
    }
    return result;
}

}
