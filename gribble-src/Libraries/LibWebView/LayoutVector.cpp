/*
 * Layout geometry IR adapted from node-projects/layout2vector (MIT).
 * Copyright (c) 2026 node projects (layout2vector concepts and IR shape)
 * Copyright (c) 2026-present, the Ladybird developers.
 * SPDX-License-Identifier: MIT AND BSD-2-Clause
 */

#include <LibWebCommon/RustFFI.h>
#include <LibWebView/LayoutVector.h>

namespace WebView::LayoutVector {

ErrorOr<ByteBuffer> encode_layout_mhtml(ReadonlyBytes svg, ReadonlyBytes document_html, bool selection, int width, int height)
{
    ErrorOr<ByteBuffer> result = Error::from_string_literal("LayoutVector returned no archive");
    Web::FFI::layout_vector_encode_mhtml(svg, document_html, selection, width, height, &result, [](void* context, ReadonlyBytes result) {
        *static_cast<ErrorOr<ByteBuffer>*>(context) = ByteBuffer::copy(result);
    });
    return result;
}

}
