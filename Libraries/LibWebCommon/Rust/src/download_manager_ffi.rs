/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

use core::ffi::c_void;

use ak::Span;

use crate::rust_panic::abort_on_panic;

/// # Safety
///
/// `input` must point to `length` bytes for this call, and the callback and context must remain valid until called.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn download_manager_plan(
    input: Span<'_, u8>,
    context: *mut c_void,
    on_result: unsafe extern "C" fn(context: *mut c_void, result: Span<'_, u8>),
) {
    abort_on_panic(|| {
        let output = super::download_manager::plan_json(input.as_slice());
        // SAFETY: The callback is supplied by the C++ caller and `output` remains alive during the call.
        unsafe { on_result(context, Span::new(&output)) };
    });
}
