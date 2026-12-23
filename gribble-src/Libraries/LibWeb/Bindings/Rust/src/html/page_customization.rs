/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

//! Native callbacks handed only to the browser's bundled background and element-picker scripts.

use core::ffi::c_void;
use core::ptr::NonNull;

use libjs_rust::api::{MarkedVec, NativeFunction, Object, PropertyKey, ThrowCompletionOr, Value, Vm, call};

use crate::bindings::cpp_cell::CppCell;
use crate::bindings::promise::{create_promise, promise_object};
use crate::html::exception_reporting::report_the_exception;
use crate::html::scripts::javascript_state_of;

unsafe extern "C" {
    fn web_commit_cosmetic_picker(callback: *mut c_void, selector: usize) -> bool;
    fn web_load_background_emoji(callback: *mut c_void, filename: usize, promise: *mut c_void);
}

fn commit(vm: &Vm, callback: &CppCell) -> ThrowCompletionOr<Value> {
    let selector = vm.argument(0).to_utf16_string(vm)?;
    if selector.length_in_code_units() > 1024 {
        return Ok(Value::from_bool(false));
    }
    // SAFETY: The native function traces its callback, and the selector is given up.
    Ok(Value::from_bool(unsafe {
        web_commit_cosmetic_picker(callback.as_ptr(), selector.into_raw())
    }))
}

fn load_emoji(vm: &Vm, callback: &CppCell) -> ThrowCompletionOr<Value> {
    let file = vm.argument(0);
    if !file.is_string() {
        return Ok(Value::NULL);
    }
    let file = file.as_string().utf16_string();
    if file.length_in_code_units() > 96 {
        return Ok(Value::NULL);
    }
    let realm = vm
        .current_realm()
        .expect("the asset loader runs in the background's realm");
    let promise = create_promise(vm, realm);
    // SAFETY: The callback stays live, the filename is given up, and asynchronous work roots the promise.
    unsafe { web_load_background_emoji(callback.as_ptr(), file.into_raw(), promise.as_ptr().cast()) };
    Ok(Value::from_object(promise_object(promise).upcast::<Object>()))
}

/// Runs the bundled bootstrap in its isolated realm with its one native callback.
///
/// # Safety
///
/// The caller must pass a live isolated-world classic script, its matching GC callback and an active
/// execution context. A picker callback commits a selector. A background callback loads one emoji.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn web_run_page_customization_bootstrap(
    script: NonNull<c_void>,
    callback: NonNull<c_void>,
    is_picker: bool,
) -> bool {
    let vm = Vm::of_this_thread();
    let state = javascript_state_of(script);
    let realm = state
        .world_realm()
        .expect("a bundled customization runs in its own realm");
    let Some(record) = state.script_record() else {
        report_the_exception(vm, state.parse_error(), realm);
        return false;
    };
    // SAFETY: The caller supplies a live callback cell.
    let callback = unsafe { CppCell::from_raw(callback.as_ptr()) };
    let result = vm.run_script(record, None).and_then(|bootstrap| {
        // Each function item must stay zero-sized. Choosing a function pointer here
        // would put untraced state into the native function's behaviour.
        let function = if is_picker {
            NativeFunction::create(vm, callback, commit, 1, &PropertyKey::from_utf8("commit"), Some(realm), None, None)
        } else {
            NativeFunction::create(vm, callback, load_emoji, 1, &PropertyKey::from_utf8("loadEmojiAsset"), Some(realm), None, None)
        };
        let arguments = MarkedVec::new(vm);
        arguments.push(Value::from_object(function.upcast::<Object>()));
        call(vm, bootstrap, Value::UNDEFINED, &arguments.values())
    });
    if let Err(exception) = result {
        report_the_exception(vm, exception.value(), realm);
        return false;
    }
    true
}

/// Resolves the loader's promise with bundled WebP bytes or null for an unavailable image.
///
/// # Safety
///
/// The promise must be live. A non-null buffer must be readable for `size` bytes.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn web_resolve_background_emoji_bytes(promise: *mut c_void, bytes: *const u8, size: usize) {
    use crate::bindings::promise::{promise_from_abi, promise_realm, resolve_promise};
    use libjs_rust::api::{ArrayBuffer, ArrayBufferShared};

    let vm = Vm::of_this_thread();
    // SAFETY: The caller lends the live promise.
    let promise = unsafe { promise_from_abi(promise) };
    if bytes.is_null() {
        return resolve_promise(vm, promise, Value::NULL);
    }
    // SAFETY: The caller provides a readable, non-null image buffer.
    let bytes = unsafe { core::slice::from_raw_parts(bytes, size) };
    let buffer = ArrayBuffer::create_from_bytes(vm, promise_realm(promise), bytes, ArrayBufferShared::No);
    resolve_promise(vm, promise, Value::from_object(buffer.upcast::<Object>()));
}
