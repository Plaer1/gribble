/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Array.h>
#include <AK/Error.h>
#include <AK/Forward.h>
#include <AK/Span.h>
#include <AK/Types.h>
#include <AK/Vector.h>
#include <LibCore/AnonymousBuffer.h>
#include <LibWebCommon/Export.h>

namespace Web::ContentBlocking {

enum class SourceKind : u8 {
    CatalogList = 0,
    ExplicitFile = 1,
    LocalImport = 2,
    CustomRules = 3,
};

enum class TrustTier : u8 {
    Ordinary = 0,
    Trusted = 1,
};

struct SourceDescriptor {
    Array<u8, 32> id {};
    SourceKind kind { SourceKind::CatalogList };
    TrustTier trust_tier { TrustTier::Ordinary };
    size_t rule_bytes { 0 };
};

struct SourceView {
    SourceDescriptor descriptor;
    ReadonlyBytes rules;
};

inline constexpr u16 source_bundle_version = 1;
inline constexpr size_t maximum_source_count = 65'536;
inline constexpr size_t maximum_source_rule_bytes = 256 * MiB;
inline constexpr size_t source_bundle_header_bytes = 16;
inline constexpr size_t source_record_header_bytes = 44;

// Allocate and initialize the complete bundle once. The caller fills each returned source span
// directly from its file or existing settings bytes, avoiding a second full-size aggregate copy.
class WEBCOMMON_API SourceBundleWriter {
public:
    static ErrorOr<SourceBundleWriter> create(ReadonlySpan<SourceDescriptor>);

    Bytes writable_rules(size_t source_index);
    ErrorOr<void> mark_source_written(size_t source_index);
    ErrorOr<Core::AnonymousBuffer> finish();

private:
    Core::AnonymousBuffer m_buffer;
    Vector<size_t> m_rule_offsets;
    Vector<size_t> m_rule_lengths;
    Vector<bool> m_written;
};

// Validates the complete wire image (including duplicate IDs and exact trailing state) before
// returning source views. All returned byte spans borrow `input`.
WEBCOMMON_API ErrorOr<Vector<SourceView>> decode_source_bundle(ReadonlyBytes input);

}
