/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/Span.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <LibURL/URL.h>
#include <LibWebCommon/Export.h>

namespace Web::Customization {

class UserCSSSectionSet;

WEBCOMMON_API ErrorOr<String> select_user_style_sections(UserCSSSectionSet const&, URL::URL const&, size_t maximum_bytes);

struct WEBCOMMON_API UserStyleBundleInput {
    String installation_id;
    u32 revision { 0 };
    i64 order { 0 };
    bool enabled { false };
    bool approved { false };
    String source;
};

struct WEBCOMMON_API UserStyleBundleChunk {
    String installation_id;
    u32 revision { 0 };
    i64 order { 0 };
    String css_text;
};

struct WEBCOMMON_API UserStyleBundle {
    Vector<UserStyleBundleChunk> styles;
};

// Selects matching plain-CSS sections for one concrete document URL. Callers pass the actual
// frame document URL; frame inheritance and lifecycle decisions belong to the browser adapter.
// Each installation remains a separate chunk so stylesheet ordering and @import semantics are
// not changed by concatenating independent installations.
WEBCOMMON_API ErrorOr<UserStyleBundle> build_user_style_bundle(ReadonlySpan<UserStyleBundleInput>, URL::URL const& document_url);

}
