/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/ByteBuffer.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <LibWebCommon/Customization/URLMatcher.h>

namespace Web::Customization {

enum class WireDocumentScriptRunStage : u8 {
    Start,
    End,
    Idle,
};

struct WEBCOMMON_API WireDocumentScriptStoredValue {
    String key;
    String serialized_value;
};

struct WEBCOMMON_API WireDocumentScriptDescriptor {
    String installation_id;
    u32 revision { 0 };
    String source;
    URLMatcherPatterns patterns {};
    WireDocumentScriptRunStage stage { WireDocumentScriptRunStage::Start };
    i64 order { 0 };
    // Stored values are carried out-of-band in the binary sidecar. A descriptor that needs the
    // value API is admitted only when its exact id/revision has a complete sidecar record.
    bool needs_values { false };
    // Decoded-only attachment populated by PageClient after parsing the separate sidecar. These
    // fields are intentionally absent from descriptor JSON serialization.
    bool values_snapshot_present { false };
    Vector<WireDocumentScriptStoredValue> values {};
    // Optional browser-issued GM runtime payload (JSON): capability token, approved grants, GM_info
    // data, @resource bodies and ordered @require sources. Stored values are in the binary sidecar.
    String gm {};
};

// Values travel in a separate length-prefixed binary sidecar. Their exact UTF-8 bytes are
// preserved and never expanded through JSON escaping in the navigation IPC payload.
struct WEBCOMMON_API WireDocumentScriptValueSet {
    String installation_id;
    u32 revision { 0 };
    Vector<WireDocumentScriptStoredValue> values;
};

struct WEBCOMMON_API WireDocumentScriptValueBlobParseResult {
    Vector<WireDocumentScriptValueSet> value_sets;
    Vector<String> rejected_installation_ids;
};

struct WEBCOMMON_API WireDocumentScriptSnapshotIssue {
    String installation_id;
    u32 revision { 0 };
    String code;
};

inline constexpr size_t maximum_document_script_value_blob_bytes = 32 * 1024 * 1024;
inline constexpr size_t maximum_document_script_values_per_installation = 10'000;
inline constexpr size_t maximum_document_script_values_per_document = 20'000;
inline constexpr size_t maximum_document_script_value_bytes_per_installation = 16 * 1024 * 1024;

// Versioned and validated transport representation; the transport still needs its own frame limit.
WEBCOMMON_API ErrorOr<String> serialize_wire_document_script_descriptors(ReadonlySpan<WireDocumentScriptDescriptor>);
WEBCOMMON_API ErrorOr<Vector<WireDocumentScriptDescriptor>> parse_wire_document_script_descriptors(StringView);
WEBCOMMON_API ErrorOr<ByteBuffer> serialize_wire_document_script_values(ReadonlySpan<WireDocumentScriptValueSet>, ReadonlySpan<WireDocumentScriptDescriptor>);
WEBCOMMON_API ErrorOr<WireDocumentScriptValueBlobParseResult> parse_wire_document_script_values(ReadonlyBytes, ReadonlySpan<WireDocumentScriptDescriptor>);

}
