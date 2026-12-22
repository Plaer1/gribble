// SPDX-License-Identifier: BSD-2-Clause
mod journal;
mod wire;

use serde_json::json;
use std::ffi::{CStr, CString, c_char};
use std::path::Path;
use std::ptr;

type Result<T> = std::result::Result<T, &'static str>;

/// # Safety
/// Both pointers must reference valid NUL-terminated strings for the duration
/// of the call. A null return means failure. Free non-null outputs exactly once.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn gribble_pairing_call(db_path: *const c_char, json: *const c_char) -> *mut c_char {
    if db_path.is_null() || json.is_null() {
        return ptr::null_mut();
    }
    std::panic::catch_unwind(|| {
        // SAFETY: the caller guarantees the lifetime and terminators above.
        let (path, body) = unsafe { (CStr::from_ptr(db_path), CStr::from_ptr(json)) };
        let result = path
            .to_str()
            .map_err(|_| "failed")
            .and_then(|p| journal::call(Path::new(p), body.to_bytes()));
        let value = result.unwrap_or_else(|code| json!({"ok":false,"error":code}));
        CString::new(value.to_string()).map_or(ptr::null_mut(), CString::into_raw)
    })
    .unwrap_or(ptr::null_mut())
}

/// # Safety
/// Pass only null or a live, unmodified pointer returned by gribble_pairing_call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn gribble_pairing_free(response: *mut c_char) {
    if !response.is_null() {
        // SAFETY: ownership transferred back to Rust exactly once.
        drop(unsafe { CString::from_raw(response) });
    }
}

#[cfg(test)]
mod tests;
