/*
 * Layout geometry IR inspired by node-projects/layout2vector (MIT).
 * Copyright (c) 2026 node projects (layout2vector concepts and IR shape)
 * Copyright (c) 2026-present, the Ladybird developers.
 * SPDX-License-Identifier: MIT AND BSD-2-Clause
 */

#pragma once

#include <AK/ByteBuffer.h>

namespace WebView::LayoutVector {

ErrorOr<ByteBuffer> encode_layout_mhtml(ReadonlyBytes svg, ReadonlyBytes document_html, bool selection, int width, int height);

}
