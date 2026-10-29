/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <LibWebCommon/Customization/URLMatcher.h>

namespace Web::Customization {

enum class WireDocumentScriptRunStage : u8 {
    Start,
    End,
    Idle,
};

struct WEBCOMMON_API WireDocumentScriptDescriptor {
    String installation_id;
    u32 revision { 0 };
    String source;
    URLMatcherPatterns patterns {};
    WireDocumentScriptRunStage stage { WireDocumentScriptRunStage::Start };
    i64 order { 0 };
};

// Versioned and validated transport representation; the transport still needs its own frame limit.
WEBCOMMON_API ErrorOr<String> serialize_wire_document_script_descriptors(ReadonlySpan<WireDocumentScriptDescriptor>);
WEBCOMMON_API ErrorOr<Vector<WireDocumentScriptDescriptor>> parse_wire_document_script_descriptors(StringView);

}
