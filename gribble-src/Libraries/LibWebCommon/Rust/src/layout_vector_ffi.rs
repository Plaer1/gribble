/*
 * Layout geometry IR adapted from node-projects/layout2vector (MIT).
 * Copyright (c) 2026 node projects
 * Copyright (c) 2026-present, the Ladybird developers.
 * SPDX-License-Identifier: MIT AND BSD-2-Clause
 */

use core::ffi::c_void;

use ak::Span;

use crate::layout_vector;
use crate::rust_panic::abort_on_panic;

/// # Safety
///
/// The SVG and document must be valid for the duration of the call.
/// The result callback must consume the archive before returning.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn layout_vector_encode_mhtml(
    svg: Span<'_, u8>,
    document_html: Span<'_, u8>,
    selection: bool,
    width: i32,
    height: i32,
    context: *mut c_void,
    on_result: unsafe extern "C" fn(context: *mut c_void, result: Span<'_, u8>),
) {
    abort_on_panic(|| {
        let Ok(document) = core::str::from_utf8(document_html.as_slice()) else {
            return;
        };
        let archive = layout_vector::encode_layout_mhtml(svg.as_slice(), document, selection, width, height);
        // SAFETY: The callback is provided by C++ and the archive lives across the call.
        unsafe { on_result(context, Span::new(archive.as_bytes())) };
    });
}
