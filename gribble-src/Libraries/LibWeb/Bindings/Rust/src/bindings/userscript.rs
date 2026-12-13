/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

//! The native function is passed privately to the GM bootstrap in its installation's realm.
//! Browser capability tokens stay in ScriptWorld and are checked again when sending a request.

use core::ffi::c_void;
use core::ptr::NonNull;

use ak::Utf16String;
use libjs_rust::api::{
    ErrorKind, MarkedVec, NativeFunction, Object, PrimitiveString, PropertyKey, ThrowCompletionOr, Value, Vm, call,
};
use libweb_rust::dom::node_class::NodeClassId;

use super::callback::CallbackFunction;
use super::conversions::window_proxy_of_realm;
use super::cpp_cell::CppCell;
use super::dom_node::DomNode;
use super::environment_settings_object::current_settings_object;
use super::interface::implementation_if_wrapper;
use super::world_realms::{principal_realm_of_window, window_of_realm};
use super::wrapper::wrap_wrappable_in_realm;
use crate::dom::mutation_observer::MutationObserver;
use crate::html::exception_reporting::report_the_exception;
use crate::html::scripts::javascript_state_of;

unsafe extern "C" {
    fn web_userscript_is_active(world: *mut c_void) -> bool;
    fn web_userscript_is_revoked(world: *mut c_void) -> bool;
    fn web_userscript_unsafe_window(world: *mut c_void) -> *mut c_void;
    fn web_userscript_set_dispatcher(world: *mut c_void, handler: *mut c_void);
    fn web_userscript_track_node(world: *mut c_void, node: *mut c_void) -> bool;
    fn web_userscript_track_observer(world: *mut c_void, observer: *mut c_void, remove: bool) -> bool;
    fn web_userscript_parse_document(world: *mut c_void, body: usize, mime: usize, url: usize) -> *mut c_void;
    fn web_userscript_send(world: *mut c_void, operation: usize, payload: usize) -> f64;
}

fn native(vm: &Vm, host: &CppCell) -> ThrowCompletionOr<Value> {
    let world = host.as_ptr();
    let fail = |kind, message| vm.throw_completion_with_utf16_message(kind, Utf16String::from_utf8(message));
    // SAFETY: The native function traces its ScriptWorld until it returns.
    if !unsafe { web_userscript_is_active(world) } {
        return fail(ErrorKind::TypeError, "Userscript world is no longer active");
    }
    let operation = vm.argument(0).to_utf16_string(vm)?;
    let object = vm.argument(2);
    let realm = vm
        .current_realm()
        .expect("the GM native function runs in its isolated realm");
    if unsafe { web_userscript_is_revoked(world) } && operation != "untrackOwnedObserver" {
        return fail(ErrorKind::TypeError, "Userscript capabilities were revoked");
    }
    if operation == "dispatcher" {
        if !object.is_function() {
            return fail(ErrorKind::TypeError, "GM dispatcher must be a function");
        }
        let callback = CallbackFunction::create(vm, object.as_object(), &current_settings_object(vm));
        // SAFETY: The callback and host are live; the host traces the callback.
        unsafe { web_userscript_set_dispatcher(world, callback.as_ptr()) };
        return Ok(Value::UNDEFINED);
    }
    if operation == "unsafeWindow" {
        let proxy = unsafe { web_userscript_unsafe_window(world) };
        let Some(window) = window_of_realm(realm) else {
            return Ok(Value::UNDEFINED);
        };
        // SAFETY: Both pointers come from the active Window. LibWeb checks the explicit unsafeWindow grant.
        let proxy = unsafe { window_proxy_of_realm(proxy, principal_realm_of_window(window)) };
        return Ok(proxy.map_or(Value::UNDEFINED, |proxy| Value::from_object(proxy.wrapper())));
    }
    if operation == "trackOwnedNode" {
        let node = object
            .is_object()
            .then(|| DomNode::of_wrapper(&object.as_object(), NodeClassId::Node))
            .flatten();
        // SAFETY: DomNode verifies the wrapper's class and holds a live Node.
        if !node.is_some_and(|node| unsafe { web_userscript_track_node(world, node.as_ptr()) }) {
            return fail(
                ErrorKind::TypeError,
                "Cannot track this node in the active userscript document",
            );
        }
        return Ok(Value::UNDEFINED);
    }
    if operation == "trackOwnedObserver" || operation == "untrackOwnedObserver" {
        let observer = object
            .is_object()
            .then(|| implementation_if_wrapper::<MutationObserver>(object.as_object()))
            .flatten();
        let Some(observer) = observer else {
            return fail(ErrorKind::TypeError, "Cannot track an invalid mutation observer");
        };
        // SAFETY: Only the observer's verified implementation cell crosses the ABI.
        if !unsafe {
            web_userscript_track_observer(world, observer.as_ptr().cast(), operation == "untrackOwnedObserver")
        } {
            return fail(
                ErrorKind::RangeError,
                "This userscript exceeded its pending observer limit",
            );
        }
        return Ok(Value::UNDEFINED);
    }
    if operation == "parseXhrDocument" {
        if !object.is_object() {
            return Ok(Value::NULL);
        }
        let body = vm.argument(1).to_utf16_string(vm)?;
        let mime = object.as_object().get(vm, &PropertyKey::from_utf8("contentType"))?;
        let url = object.as_object().get(vm, &PropertyKey::from_utf8("finalUrl"))?;
        if !mime.is_string() || !url.is_string() {
            return Ok(Value::NULL);
        }
        let mime = mime.to_utf16_string(vm)?;
        let url = url.to_utf16_string(vm)?;
        // SAFETY: LibWeb takes ownership of these strings and returns a live Document's Wrappable.
        let document =
            unsafe { web_userscript_parse_document(world, body.into_raw(), mime.into_raw(), url.into_raw()) };
        return Ok(NonNull::new(document).map_or(Value::NULL, |document| {
            Value::from_object(unsafe { wrap_wrappable_in_realm(vm, realm, document) })
        }));
    }
    let payload = vm.argument(1).to_utf16_string(vm)?;
    // SAFETY: The host is live and takes ownership of the operation and payload strings.
    let id = unsafe { web_userscript_send(world, operation.into_raw(), payload.into_raw()) };
    match id {
        -1.0 => fail(ErrorKind::TypeError, "GM operation name is too long"),
        -2.0 => fail(ErrorKind::RangeError, "GM request payload exceeds 16 MiB"),
        0.0 => fail(
            ErrorKind::TypeError,
            "This userscript has no granted browser capabilities",
        ),
        id => Ok(Value::from_f64(id)),
    }
}

/// # Safety
/// The caller passes a live ClassicScript and ScriptWorld, and transfers both strings.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn web_userscript_run_surface(
    script: NonNull<c_void>,
    world: NonNull<c_void>,
    data: usize,
    snapshot: usize,
) -> bool {
    let vm = Vm::of_this_thread();
    let state = javascript_state_of(script);
    let realm = state
        .world_realm()
        .expect("the GM surface script belongs to an isolated realm");
    let (data, snapshot) = unsafe { (Utf16String::from_raw_owned(data), Utf16String::from_raw_owned(snapshot)) };
    let Some(record) = state.script_record() else {
        report_the_exception(vm, state.parse_error(), realm);
        return false;
    };
    let world = unsafe { CppCell::from_raw(world.as_ptr()) };
    let result = vm.run_script(record, None).and_then(|bootstrap| {
        let arguments = MarkedVec::new(vm);
        let native = NativeFunction::create(
            vm,
            world,
            native,
            3,
            &PropertyKey::from_utf8("GMNative"),
            Some(realm),
            None,
            None,
        );
        arguments.push(Value::from_object(native.upcast::<Object>()));
        arguments.push(Value::from_string(PrimitiveString::create(vm, data)));
        arguments.push(Value::from_string(PrimitiveString::create(vm, snapshot)));
        call(vm, bootstrap, Value::UNDEFINED, &arguments.values())
    });
    if let Err(error) = result {
        report_the_exception(vm, error.value(), realm);
        return false;
    }
    true
}

/// # Safety
/// The caller passes a live CallbackType and transfers the payload string.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn web_userscript_call_dispatcher(handler: NonNull<c_void>, payload: usize) {
    let handler = unsafe { CallbackFunction::from_raw(handler.as_ptr()) };
    let payload = unsafe { Utf16String::from_raw_owned(payload) };
    handler.invoke_and_report(Vm::of_this_thread(), (), (payload,));
}
