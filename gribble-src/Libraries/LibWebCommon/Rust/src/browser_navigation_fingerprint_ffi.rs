/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

use ak::Span;

use crate::browser_navigation_fingerprint::{FingerprintHeader, FingerprintInput};
use crate::rust_panic::abort_on_panic;

#[repr(C)]
pub struct FingerprintHeaderFFI<'a> {
    pub name: Span<'a, u8>,
    pub value: Span<'a, u8>,
}

#[repr(C)]
pub struct FingerprintInputFFI<'a> {
    pub url: Span<'a, u8>,
    pub headers: *const FingerprintHeaderFFI<'a>,
    pub header_count: usize,
    pub cache_mode: u8,
    pub include_credentials: u8,
    pub same_site_status: u8,
    pub is_top_level_navigation: u8,
    pub is_safe_method: u8,
    pub reload_navigation: u8,
    pub has_reloaded_status: u8,
    pub reloaded_document_same_site_status: u8,
    pub top_level_site: Span<'a, u16>,
    pub frame_site: Span<'a, u16>,
    pub is_subframe_document: u8,
    pub is_cross_site_main_frame_navigation: u8,
    pub has_cross_site_ancestor: u8,
}

/// Computes the SHA-256 wire fingerprint of a validated browser navigation request into
/// `out_digest`, which must have room for 32 bytes. Returns `false` when an encoded field
/// exceeds the wire encoding's limits.
///
/// # Safety
///
/// `input` and `out_digest` must be valid, and `input.headers` must point to `header_count`
/// headers whose spans are readable for this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn browser_navigation_fingerprint(
    input: *const FingerprintInputFFI<'_>,
    out_digest: *mut u8,
) -> bool {
    abort_on_panic(|| {
        // SAFETY: The C++ caller owns both pointers for the duration of the call and promises the
        // header array is readable for `header_count` entries.
        let (input, out_digest) = unsafe {
            (
                &*input,
                core::slice::from_raw_parts_mut(out_digest, 32),
            )
        };
        let headers: Vec<FingerprintHeader> = (0..input.header_count)
            .map(|index| {
                // SAFETY: The caller promises `header_count` readable entries.
                let header = unsafe { &*input.headers.add(index) };
                FingerprintHeader { name: header.name.as_slice(), value: header.value.as_slice() }
            })
            .collect();
        let fields = FingerprintInput {
            url: input.url.as_slice(),
            headers: &headers,
            cache_mode: input.cache_mode,
            include_credentials: input.include_credentials != 0,
            same_site_status: input.same_site_status,
            is_top_level_navigation: input.is_top_level_navigation != 0,
            is_safe_method: input.is_safe_method != 0,
            reload_navigation: input.reload_navigation != 0,
            reloaded_document_same_site_status: (input.has_reloaded_status != 0)
                .then_some(input.reloaded_document_same_site_status),
            top_level_site: input.top_level_site.as_slice(),
            frame_site: input.frame_site.as_slice(),
            is_subframe_document: input.is_subframe_document != 0,
            is_cross_site_main_frame_navigation: input.is_cross_site_main_frame_navigation != 0,
            has_cross_site_ancestor: input.has_cross_site_ancestor != 0,
        };
        match super::browser_navigation_fingerprint::fingerprint(&fields) {
            Some(digest) => {
                out_digest.copy_from_slice(&digest);
                true
            }
            None => false,
        }
    })
}
