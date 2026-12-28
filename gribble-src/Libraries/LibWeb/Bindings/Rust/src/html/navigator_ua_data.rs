/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

use core::ffi::c_void;
use core::ptr::NonNull;

use ak::Utf16String;

use crate::bindings::WebIdlResult;
use crate::bindings::conversions::{CppInterface, ToJs};
use crate::bindings::environment_settings_object::settings_object_of_realm;
use crate::bindings::interface::with_temporary_execution_context;
use crate::bindings::promise::{TaskSource, queue_a_global_task};
use crate::bindings::world::{BrandedCallContext, StoredPromise};

pub(crate) fn wrap(cx: &BrandedCallContext<'_>, data: NonNull<c_void>) -> CppInterface {
    use crate::bindings::generated::cpp_interface_names::NAVIGATOR_UA_DATA;
    use crate::bindings::wrapper::wrap_typed_cpp_interface;

    // SAFETY: The Navigator getter holds a traced NavigatorUAData implementation cell.
    unsafe { CppInterface::from_wrapper(wrap_typed_cpp_interface(cx.vm(), cx.realm(), data, NAVIGATOR_UA_DATA)) }
}

#[derive(Clone)]
pub(crate) struct NavigatorUABrandVersion {
    pub(crate) brand: Option<Utf16String>,
    pub(crate) version: Option<Utf16String>,
}

pub(crate) struct UALowEntropyJSON {
    pub(crate) brands: Option<Vec<NavigatorUABrandVersion>>,
    pub(crate) mobile: Option<bool>,
    pub(crate) platform: Option<Utf16String>,
}

#[derive(Default)]
pub(crate) struct UADataValues {
    pub(crate) architecture: Option<Utf16String>,
    pub(crate) bitness: Option<Utf16String>,
    pub(crate) brands: Option<Vec<NavigatorUABrandVersion>>,
    pub(crate) form_factors: Option<Vec<Utf16String>>,
    pub(crate) full_version_list: Option<Vec<NavigatorUABrandVersion>>,
    pub(crate) mobile: Option<bool>,
    pub(crate) model: Option<Utf16String>,
    pub(crate) platform: Option<Utf16String>,
    pub(crate) platform_version: Option<Utf16String>,
    pub(crate) ua_full_version: Option<Utf16String>,
    pub(crate) wow64: Option<bool>,
}

unsafe extern "C" {
    fn web_navigator_ua_high_entropy_allowed(settings: *mut c_void) -> bool;
    fn web_navigator_ua_visit_values(
        data: *mut c_void,
        context: *mut c_void,
        visit: unsafe extern "C" fn(*mut c_void, u8, usize, usize),
    );
}

fn values(this: &CppInterface) -> UADataValues {
    let mut values = UADataValues {
        brands: Some(Vec::new()),
        full_version_list: Some(Vec::new()),
        form_factors: Some(Vec::new()),
        mobile: Some(false),
        wow64: Some(false),
        ..Default::default()
    };
    unsafe extern "C" fn visit(context: *mut c_void, field: u8, value: usize, version: usize) {
        // SAFETY: The synchronous caller lends the two strings and forwards our exclusive context.
        let values = unsafe { &mut *context.cast::<UADataValues>() };
        let text = unsafe { Utf16String::from_raw_borrowed(value) };
        match field {
            0 | 1 => {
                let entry = NavigatorUABrandVersion {
                    brand: Some(text),
                    version: Some(unsafe { Utf16String::from_raw_borrowed(version) }),
                };
                let list = if field == 0 {
                    &mut values.brands
                } else {
                    &mut values.full_version_list
                };
                list.as_mut().unwrap().push(entry);
            }
            2 => values.ua_full_version = Some(text),
            3 => values.form_factors.as_mut().unwrap().push(text),
            4 => values.platform = Some(text),
            5 => values.platform_version = Some(text),
            6 => values.architecture = Some(text),
            7 => values.bitness = Some(text),
            8 => values.model = Some(text),
            9 => values.mobile = Some(true),
            10 => values.wow64 = Some(true),
            _ => unreachable!(),
        }
    }
    unsafe { web_navigator_ua_visit_values(this.cell_ptr().as_ptr(), (&raw mut values).cast(), visit) };
    values
}

pub(crate) fn mobile(this: &CppInterface, _: &BrandedCallContext<'_>) -> WebIdlResult<bool> {
    Ok(values(this).mobile.unwrap_or(false))
}

pub(crate) fn platform(this: &CppInterface, _: &BrandedCallContext<'_>) -> WebIdlResult<Utf16String> {
    Ok(values(this).platform.unwrap_or_default())
}

pub(crate) fn brands(this: &CppInterface, _: &BrandedCallContext<'_>) -> WebIdlResult<Vec<NavigatorUABrandVersion>> {
    Ok(values(this).brands.unwrap())
}

pub(crate) fn to_json(this: &CppInterface, _: &BrandedCallContext<'_>) -> WebIdlResult<UALowEntropyJSON> {
    let values = values(this);
    Ok(UALowEntropyJSON {
        brands: values.brands,
        mobile: values.mobile,
        platform: values.platform,
    })
}

pub(crate) fn get_high_entropy_values(
    this: &CppInterface,
    cx: &BrandedCallContext<'_>,
    promise: StoredPromise,
    hints: Vec<Utf16String>,
) -> WebIdlResult<()> {
    let values = values(this);
    let mut result = UADataValues {
        brands: values.brands,
        mobile: values.mobile,
        platform: values.platform,
        ..Default::default()
    };
    let settings = settings_object_of_realm(cx.vm(), cx.realm());
    if unsafe { web_navigator_ua_high_entropy_allowed(settings.as_ptr()) } {
        let wants = |name: &str| hints.iter().any(|hint| *hint == Utf16String::from_utf8(name));
        if wants("architecture") {
            result.architecture = values.architecture;
        }
        if wants("bitness") {
            result.bitness = values.bitness;
        }
        if wants("formFactors") {
            result.form_factors = values.form_factors;
        }
        if wants("fullVersionList") {
            result.full_version_list = values.full_version_list;
        }
        if wants("model") {
            result.model = values.model;
        }
        if wants("platformVersion") {
            result.platform_version = values.platform_version;
        }
        if wants("uaFullVersion") {
            result.ua_full_version = values.ua_full_version;
        }
        if wants("wow64") {
            result.wow64 = values.wow64;
        }
    }
    let value = result.to_js(cx)?;
    queue_a_global_task(
        cx.vm(),
        cx.realm().global_object(),
        TaskSource::Permissions,
        (promise, value),
        |vm, (promise, value)| {
            with_temporary_execution_context(promise.realm(), || promise.resolve(vm, value));
        },
    );
    Ok(())
}
