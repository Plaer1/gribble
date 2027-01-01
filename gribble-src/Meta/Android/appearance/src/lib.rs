// Compile desktop appearance policy without pulling Android-incompatible
// process and shared-memory modules into this standalone library.
#[path = "../../../../Libraries/LibWebCommon/Rust/src/page_appearance.rs"]
mod page_appearance;

#[unsafe(no_mangle)]
pub unsafe extern "C" fn gribble_appearance(
    input: *const u8,
    len: usize,
    context: *mut std::ffi::c_void,
    emit: unsafe extern "C" fn(*mut std::ffi::c_void, *const u8, usize),
) {
    // The JNI caller holds input until the synchronous result callback returns.
    let output = page_appearance::process(unsafe { std::slice::from_raw_parts(input, len) });
    unsafe { emit(context, output.as_ptr(), output.len()) };
}

// LibURL asks LibUnicode for UTS #46 processing via a C callback. Implement
// its two parsing modes using the same idna crate as the network matcher.
#[unsafe(no_mangle)]
unsafe extern "C" fn unicode_rust_idna_to_ascii(
    domain: *const u16,
    len: usize,
    options: *const [bool; 7],
    context: *mut std::ffi::c_void,
    emit: unsafe extern "C" fn(*mut std::ffi::c_void, *const u8, usize),
) {
    let Ok(input) = String::from_utf16(unsafe { std::slice::from_raw_parts(domain, len) }) else {
        return;
    };
    let result = match unsafe { *options } {
        [false, true, true, false, false, false, false] => idna::domain_to_ascii(&input),
        [true, true, true, true, false, true, false] => idna::domain_to_ascii_strict(&input),
        _ => return,
    };
    if let Ok(ascii) = result {
        unsafe { emit(context, ascii.as_ptr(), ascii.len()) }
    }
}

// This library only parses URL strings. It never attaches browser blob objects.
#[unsafe(no_mangle)]
extern "C" fn url_rust_blob_url_entry_unref(entry: *const std::ffi::c_void) {
    assert!(entry.is_null());
}

#[path = "../../../../Libraries/RustPanic.rs"]
mod rust_panic;
#[path = "../../../../Libraries/LibWebCommon/Rust/src/dashboard_settings.rs"]
mod dashboard_settings;

/// # Safety
/// JNI keeps the byte array alive until validation returns.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn gribble_dashboard_valid(input: *const u8, len: usize) -> bool {
    let bytes = unsafe { std::slice::from_raw_parts(input, len) };
    unsafe { dashboard_settings::dashboard_settings_valid(ak::Span::new(bytes)) }
}

// Keep the planner on the same LibURL, IDNA and regex implementation as desktop.
// This Android archive already provides all three without the desktop process APIs.
#[path = "../../../../Libraries/LibWebCommon/Rust/src/download_manager.rs"]
mod download_manager;
#[path = "../../../../Libraries/LibWebCommon/Rust/src/download_manager_ffi.rs"]
mod download_manager_ffi;

// LibURL delegates registrable domains to C++ on desktop. Reuse Android's
// pinned Public Suffix List for the planner's domain-based filename masks.
#[path = "../../../../Libraries/LibFetch/Rust/vendor/adblock-0.14.0/src/url_parser/public_suffix.rs"]
mod public_suffix;

#[unsafe(no_mangle)]
unsafe extern "C" fn url_rust_registrable_domain(
    domain: *const u8,
    length: usize,
    context: *mut std::ffi::c_void,
    emit: unsafe extern "C" fn(*mut std::ffi::c_void, *const u8, usize),
) {
    // SAFETY: LibURL lends the host and callback context for this call.
    let Ok(host) = std::str::from_utf8(unsafe { std::slice::from_raw_parts(domain, length) }) else {
        return;
    };
    let (start, end) = public_suffix::registrable_domain_range(host);
    let registrable = &host[start..end];
    unsafe { emit(context, registrable.as_ptr(), registrable.len()) };
}
