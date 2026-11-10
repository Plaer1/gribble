/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibWebCommon/Loader/ContentBlockingSourceBundle.h>

#include <AK/Checked.h>
#include <AK/Hex.h>
#include <AK/HashTable.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/Types.h>
#include <AK/Utf8View.h>

namespace Web::ContentBlocking {

static constexpr u8 bundle_magic[] { 'L', 'B', 'P', 'S' };

static void write_u16_be(Bytes bytes, size_t offset, u16 value)
{
    bytes[offset] = static_cast<u8>(value >> 8);
    bytes[offset + 1] = static_cast<u8>(value);
}

static void write_u64_be(Bytes bytes, size_t offset, u64 value)
{
    for (size_t index = 0; index < sizeof(value); ++index)
        bytes[offset + index] = static_cast<u8>(value >> ((sizeof(value) - index - 1) * 8));
}

static u16 read_u16_be(ReadonlyBytes bytes, size_t offset)
{
    return static_cast<u16>((static_cast<u16>(bytes[offset]) << 8) | bytes[offset + 1]);
}

static u64 read_u64_be(ReadonlyBytes bytes, size_t offset)
{
    u64 value = 0;
    for (size_t index = 0; index < sizeof(value); ++index)
        value = (value << 8) | bytes[offset + index];
    return value;
}

static bool id_is_zero(Array<u8, 32> const& id)
{
    for (auto byte : id) {
        if (byte != 0)
            return false;
    }
    return true;
}

ErrorOr<SourceBundleWriter> SourceBundleWriter::create(ReadonlySpan<SourceDescriptor> sources)
{
    if (sources.size() > maximum_source_count)
        return Error::from_string_literal("Content blocker source count exceeds 65536");
    if (sources.is_empty()) {
        SourceBundleWriter writer;
        writer.m_buffer = TRY(Core::AnonymousBuffer::create_with_size(0));
        return writer;
    }

    Checked<size_t> total_size = source_bundle_header_bytes;
    Checked<size_t> total_rule_bytes = 0;
    HashTable<String> ids;
    TRY(ids.try_ensure_capacity(sources.size()));
    for (auto const& source : sources) {
        if (id_is_zero(source.id))
            return Error::from_string_literal("Content blocker source ID cannot be zero");
        if (static_cast<u8>(source.kind) > static_cast<u8>(SourceKind::CustomRules)
            || static_cast<u8>(source.trust_tier) > static_cast<u8>(TrustTier::Trusted))
            return Error::from_string_literal("Invalid content blocker source metadata");
        auto id_string = TRY(String::from_byte_string(encode_hex(ReadonlyBytes { source.id.data(), source.id.size() })));
        if (ids.contains(id_string))
            return Error::from_string_literal("Duplicate content blocker source ID");
        TRY(ids.try_set(move(id_string)));
        total_size += source_record_header_bytes;
        total_size += source.rule_bytes;
        total_rule_bytes += source.rule_bytes;
        if (total_size.has_overflow() || total_rule_bytes.has_overflow() || total_rule_bytes.value() > maximum_source_rule_bytes)
            return Error::from_string_literal("Combined content blocker lists are too large");
    }

    auto buffer = TRY(Core::AnonymousBuffer::create_with_size(total_size.value()));
    auto bytes = Bytes { buffer.data<u8>(), buffer.size() };
    for (size_t index = 0; index < sizeof(bundle_magic); ++index)
        bytes[index] = bundle_magic[index];
    write_u16_be(bytes, 4, source_bundle_version);
    bytes[6] = 0;
    bytes[7] = 0;
    write_u64_be(bytes, 8, sources.size());

    SourceBundleWriter writer;
    writer.m_buffer = move(buffer);
    size_t cursor = source_bundle_header_bytes;
    TRY(writer.m_rule_offsets.try_ensure_capacity(sources.size()));
    TRY(writer.m_rule_lengths.try_ensure_capacity(sources.size()));
    TRY(writer.m_written.try_ensure_capacity(sources.size()));
    for (auto const& source : sources) {
        for (size_t byte = 0; byte < source.id.size(); ++byte)
            bytes[cursor + byte] = source.id[byte];
        bytes[cursor + 32] = static_cast<u8>(source.kind);
        bytes[cursor + 33] = static_cast<u8>(source.trust_tier);
        bytes[cursor + 34] = 0;
        bytes[cursor + 35] = 0;
        write_u64_be(bytes, cursor + 36, source.rule_bytes);
        cursor += source_record_header_bytes;
        writer.m_rule_offsets.append(cursor);
        writer.m_rule_lengths.append(source.rule_bytes);
        writer.m_written.append(0);
        cursor += source.rule_bytes;
    }
    VERIFY(cursor == bytes.size());
    return writer;
}

Bytes SourceBundleWriter::writable_rules(size_t source_index)
{
    VERIFY(source_index < m_rule_offsets.size());
    auto bytes = Bytes { m_buffer.data<u8>(), m_buffer.size() };
    return bytes.slice(m_rule_offsets[source_index], m_rule_lengths[source_index]);
}

ErrorOr<void> SourceBundleWriter::mark_source_written(size_t source_index)
{
    if (source_index >= m_written.size())
        return Error::from_string_literal("Invalid content blocker source index");
    m_written[source_index] = 1;
    return {};
}

ErrorOr<Core::AnonymousBuffer> SourceBundleWriter::finish()
{
    for (auto written : m_written) {
        if (!written)
            return Error::from_string_literal("Content blocker source bundle is incomplete");
    }
    return move(m_buffer);
}

ErrorOr<Vector<SourceView>> decode_source_bundle(ReadonlyBytes input)
{
    if (input.is_empty())
        return Vector<SourceView> {};
    if (input.size() < source_bundle_header_bytes)
        return Error::from_string_literal("Truncated content blocker source bundle");
    for (size_t index = 0; index < sizeof(bundle_magic); ++index) {
        if (input[index] != bundle_magic[index])
            return Error::from_string_literal("Invalid content blocker source bundle magic");
    }
    if (read_u16_be(input, 4) != source_bundle_version || input[6] != 0 || input[7] != 0)
        return Error::from_string_literal("Unsupported content blocker source bundle header");
    auto count = read_u64_be(input, 8);
    if (count > maximum_source_count)
        return Error::from_string_literal("Content blocker source count exceeds 65536");
    auto source_count = static_cast<size_t>(count);
    if (source_count == 0)
        return Error::from_string_literal("Nonempty content blocker bundle has no sources");
    if (source_count > (input.size() - source_bundle_header_bytes) / source_record_header_bytes)
        return Error::from_string_literal("Truncated content blocker source bundle");

    Vector<SourceView> sources;
    HashTable<String> ids;
    TRY(sources.try_ensure_capacity(source_count));
    TRY(ids.try_ensure_capacity(source_count));
    size_t cursor = source_bundle_header_bytes;
    Checked<size_t> total_rule_bytes = 0;
    for (size_t index = 0; index < source_count; ++index) {
        if (input.size() - cursor < source_record_header_bytes)
            return Error::from_string_literal("Truncated content blocker source record");
        SourceDescriptor descriptor;
        for (size_t byte = 0; byte < descriptor.id.size(); ++byte)
            descriptor.id[byte] = input[cursor + byte];
        if (id_is_zero(descriptor.id))
            return Error::from_string_literal("Content blocker source ID cannot be zero");
        auto id_string = TRY(String::from_byte_string(encode_hex(ReadonlyBytes { descriptor.id.data(), descriptor.id.size() })));
        if (ids.contains(id_string))
            return Error::from_string_literal("Duplicate content blocker source ID");
        TRY(ids.try_set(move(id_string)));
        auto kind = input[cursor + 32];
        if (kind > static_cast<u8>(SourceKind::CustomRules))
            return Error::from_string_literal("Unknown content blocker source kind");
        descriptor.kind = static_cast<SourceKind>(kind);
        auto tier = input[cursor + 33];
        if (tier > static_cast<u8>(TrustTier::Trusted))
            return Error::from_string_literal("Unknown content blocker source trust tier");
        descriptor.trust_tier = static_cast<TrustTier>(tier);
        if (input[cursor + 34] != 0 || input[cursor + 35] != 0)
            return Error::from_string_literal("Invalid content blocker source reserved bytes");
        auto rule_bytes = read_u64_be(input, cursor + 36);
        if (rule_bytes > NumericLimits<size_t>::max())
            return Error::from_string_literal("Content blocker source is too large");
        descriptor.rule_bytes = static_cast<size_t>(rule_bytes);
        total_rule_bytes += descriptor.rule_bytes;
        if (total_rule_bytes.has_overflow() || total_rule_bytes.value() > maximum_source_rule_bytes)
            return Error::from_string_literal("Combined content blocker lists are too large");
        cursor += source_record_header_bytes;
        if (descriptor.rule_bytes > input.size() - cursor)
            return Error::from_string_literal("Truncated content blocker source rules");
        auto rules = input.slice(cursor, descriptor.rule_bytes);
        if (!Utf8View { StringView { rules } }.validate(AllowLonelySurrogates::No))
            return Error::from_string_literal("Content blocker source is not valid UTF-8");
        sources.append(SourceView { descriptor, rules });
        cursor += descriptor.rule_bytes;
    }
    if (cursor != input.size())
        return Error::from_string_literal("Trailing bytes in content blocker source bundle");
    return sources;
}

}
