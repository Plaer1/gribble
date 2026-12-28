/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#[cfg(feature = "allocator")]
extern crate ladybird_allocator;

#[path = "../../../RustDemangle.rs"]
mod rust_demangle;

#[path = "../../../RustPanic.rs"]
mod rust_panic;

#[cfg(test)]
mod ffi_test_stubs;

pub mod browser_navigation_fingerprint;
pub mod browser_navigation_fingerprint_ffi;
pub mod customization_header;
pub mod customization_match;
pub mod dashboard_settings;
pub mod download_manager;
pub mod download_manager_ffi;
pub mod emoji_pack;
pub mod fetch;
pub mod gesture_motion;
pub mod high_resolution_time;
pub mod html;
pub mod indexed_db;
pub mod infra;
pub mod layout_vector;
pub mod layout_vector_ffi;
pub mod loader;
pub mod mime_sniff;
pub mod referrer_policy;
pub mod web_extensions;
pub mod page_appearance;
pub mod page_appearance_ffi;
pub mod radial_geometry;
pub mod window_backdrop;
pub mod window_backdrop_ffi;
