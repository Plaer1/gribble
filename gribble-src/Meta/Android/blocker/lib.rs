// SPDX-License-Identifier: BSD-2-Clause

// Android uses the same matcher and FFI without linking the desktop Fetch runtime.
#[path = "../../../Libraries/RustDemangle.rs"]
mod rust_demangle;
#[path = "../../../Libraries/RustPanic.rs"]
mod rust_panic;
#[path = "../../../Libraries/LibFetch/Rust/src/content_blocker.rs"]
mod content_blocker;
