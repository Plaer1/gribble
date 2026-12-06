/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

use std::ffi::c_void;

use ak::slice_from_raw_parts;
use memchr::{memchr, memmem};

#[repr(C)]
#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
pub struct ByteRange {
    pub offset: usize,
    pub length: usize,
}

#[repr(C)]
#[derive(Clone, Copy, Debug, PartialEq, Eq)]
pub enum RequestParseResult {
    Complete,
    Incomplete,
    TooLarge,
}

#[repr(C)]
pub struct RequestParts {
    pub method: ByteRange,
    pub resource: ByteRange,
    pub body: ByteRange,
}

const MAX_FIELD_SIZE: usize = 65_536;

fn take_token(data: &[u8], offset: &mut usize, delimiter: &[u8]) -> Result<ByteRange, RequestParseResult> {
    // The existing request parser checks the limit before consuming the next byte of a field.
    let remaining = &data[*offset..];
    let bounded = &remaining[..remaining.len().min(MAX_FIELD_SIZE + delimiter.len())];
    let delimiter_offset = if let [byte] = delimiter {
        memchr(*byte, bounded)
    } else {
        memmem::find(bounded, delimiter)
    };
    let Some(length) = delimiter_offset else {
        return Err(if remaining.len() > MAX_FIELD_SIZE + 1 {
            RequestParseResult::TooLarge
        } else {
            RequestParseResult::Incomplete
        });
    };
    let token = ByteRange {
        offset: *offset,
        length,
    };
    *offset += length + delimiter.len();
    Ok(token)
}

fn parse_request(
    data: &[u8],
    mut header: impl FnMut(ByteRange, ByteRange),
) -> Result<RequestParts, RequestParseResult> {
    let mut offset = 0;
    let method = take_token(data, &mut offset, b" ")?;
    let resource = take_token(data, &mut offset, b" ")?;
    take_token(data, &mut offset, b"\r\n")?;
    loop {
        let name = take_token(data, &mut offset, b": ")?;
        let value = take_token(data, &mut offset, b"\r\n")?;
        header(name, value);
        if data[offset..].starts_with(b"\r\n") {
            offset += 2;
            break;
        }
    }

    let length = data.len() - offset;
    if length > MAX_FIELD_SIZE + 1 {
        return Err(RequestParseResult::TooLarge);
    }
    Ok(RequestParts {
        method,
        resource,
        body: ByteRange { offset, length },
    })
}

type HeaderCallback = extern "C" fn(*mut c_void, ByteRange, ByteRange);

/// # Safety
/// `data` must lend `length` bytes. `parts` must be writable and `header` must
/// accept the opaque context for the duration of this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn http_rust_parse_request(
    data: *const u8,
    length: usize,
    context: *mut c_void,
    header: HeaderCallback,
    parts: &mut RequestParts,
) -> RequestParseResult {
    // SAFETY: The caller lends the input for this call.
    let bytes = unsafe { slice_from_raw_parts(data, length) };
    match parse_request(bytes, |name, value| header(context, name, value)) {
        Ok(result) => {
            *parts = result;
            RequestParseResult::Complete
        }
        Err(error) => error,
    }
}

#[repr(C)]
#[derive(Debug, PartialEq, Eq)]
pub enum ResponseLineKind {
    Empty,
    Status,
    Header,
}

#[repr(C)]
pub struct ResponseLineParts {
    pub kind: ResponseLineKind,
    pub first: ByteRange,
    pub second: ByteRange,
}

fn parse_response_line(data: &[u8]) -> ResponseLineParts {
    let mut parts = ResponseLineParts {
        kind: ResponseLineKind::Empty,
        first: ByteRange::default(),
        second: ByteRange::default(),
    };
    if data.starts_with(b"HTTP/") {
        parts.kind = ResponseLineKind::Status;
        if let Some(version_length) = memchr(b' ', data) {
            parts.first.length = version_length;
            let status_offset = version_length + 1;
            if let Some(status_length) = memchr(b' ', &data[status_offset..]) {
                let reason_offset = status_offset + status_length + 1;
                parts.second = ByteRange {
                    offset: reason_offset,
                    length: data.len() - reason_offset,
                };
            }
        }
    } else if let Some(colon) = memchr(b':', data) {
        parts.kind = ResponseLineKind::Header;
        parts.first.length = colon;
        parts.second = ByteRange {
            offset: colon + 1,
            length: data.len() - colon - 1,
        };
    }
    parts
}

/// # Safety
/// `data` must lend `length` bytes for this call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn http_rust_parse_response_line(data: *const u8, length: usize) -> ResponseLineParts {
    // SAFETY: The caller lends the input for this call.
    parse_response_line(unsafe { slice_from_raw_parts(data, length) })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn request_field_and_body_size_boundaries() {
        let mut method = vec![b'M'; 65_536];
        method.extend_from_slice(b" / HTTP/1.1\r\nHost: localhost\r\n\r\n");
        assert_eq!(parse_request(&method, |_, _| {}).ok().unwrap().method.length, 65_536);
        method.insert(0, b'M');
        assert_eq!(
            parse_request(&method, |_, _| {}).err(),
            Some(RequestParseResult::TooLarge)
        );

        let mut body = b"POST / HTTP/1.1\r\nHost: localhost\r\n\r\n".to_vec();
        body.extend(std::iter::repeat_n(b'x', 65_537));
        assert_eq!(parse_request(&body, |_, _| {}).ok().unwrap().body.length, 65_537);
        body.push(b'x');
        assert_eq!(
            parse_request(&body, |_, _| {}).err(),
            Some(RequestParseResult::TooLarge)
        );
    }
}
