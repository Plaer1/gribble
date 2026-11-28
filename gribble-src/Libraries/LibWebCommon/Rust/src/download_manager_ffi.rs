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

/// # Safety
/// The callback and context must remain valid for this synchronous call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn download_manager_plan_segments(
    total_size: u64,
    next_offset: u64,
    maximum_connections: u32,
    minimum_size_to_split: u64,
    minimum_segment_size: u64,
    context: *mut c_void,
    on_segment: unsafe extern "C" fn(context: *mut c_void, start: u64, end: u64),
) {
    abort_on_panic(|| {
        for (start, end) in super::download_manager::plan_download_segments(
            total_size,
            next_offset,
            maximum_connections,
            minimum_size_to_split,
            minimum_segment_size,
        ) {
            // SAFETY: The callback is supplied by the C++ caller and used synchronously.
            unsafe { on_segment(context, start, end) };
        }
    });
}

#[unsafe(no_mangle)]
pub extern "C" fn download_manager_retry_backoff_ms(base_delay_ms: u32, retries: u8) -> u32 {
    super::download_manager::retry_backoff_ms(base_delay_ms, retries)
}

#[unsafe(no_mangle)]
pub extern "C" fn download_manager_range_matches(
    expected_first: u64,
    expected_last: u64,
    first: u64,
    last: u64,
    expected_total: u64,
    total: u64,
    compare_totals: bool,
) -> bool {
    first == expected_first
        && (first..=expected_last).contains(&last)
        && (!compare_totals || total == expected_total)
}
