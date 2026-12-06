/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/ByteBuffer.h>
#include <AK/Error.h>
#include <LibWebView/Export.h>

namespace WebView::ContentBlocking {

// Combines the packaged redirect resources with the packaged scriptlet resources into the one versioned pack that
// renderers validate and install. Both inputs must be `{"version":1,"resources":[...]}` objects; resource-level
// validation (names, kinds, permissions, limits) stays with the renderer-side engine, which rejects the whole
// pack on any violation. Returns an error, and the caller keeps the redirect pack alone, if either is malformed.
WEBVIEW_API ErrorOr<ByteBuffer> merge_resource_packs(ReadonlyBytes redirect_pack, ReadonlyBytes scriptlet_pack);

}
