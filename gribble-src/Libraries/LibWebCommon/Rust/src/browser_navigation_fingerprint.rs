/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

//! The wire fingerprint of a browser navigation request: a versioned binary encoding of the
//! request's identity, hashed so the issuer and the consumer of a browser-owned navigation can
//! recognize the same request without carrying the request itself.

use sha2::{Digest, Sha256};

/// One request header as the fingerprint encodes it: the name is lowercased while hashing.
pub struct FingerprintHeader<'a> {
    pub name: &'a [u8],
    pub value: &'a [u8],
}

/// Everything the fingerprint covers. The caller has validated the request first.
pub struct FingerprintInput<'a> {
    pub url: &'a [u8],
    pub headers: &'a [FingerprintHeader<'a>],
    pub cache_mode: u8,
    pub include_credentials: bool,
    pub same_site_status: u8,
    pub is_top_level_navigation: bool,
    pub is_safe_method: bool,
    pub reload_navigation: bool,
    pub reloaded_document_same_site_status: Option<u8>,
    pub top_level_site: &'a [u16],
    pub frame_site: &'a [u16],
    pub is_subframe_document: bool,
    pub is_cross_site_main_frame_navigation: bool,
    pub has_cross_site_ancestor: bool,
}

const MAXIMUM_ENCODED_FIELD_BYTES: u64 = u32::MAX as u64;

fn update_u8(hash: &mut Sha256, value: u8) {
    hash.update([value]);
}

fn update_u32_le(hash: &mut Sha256, value: u32) {
    hash.update(value.to_le_bytes());
}

fn update_u64_le(hash: &mut Sha256, value: u64) {
    hash.update(value.to_le_bytes());
}

fn update_length(hash: &mut Sha256, length: u64) -> Option<()> {
    if length > MAXIMUM_ENCODED_FIELD_BYTES {
        return None;
    }
    update_u32_le(hash, length as u32);
    Some(())
}

fn update_string(hash: &mut Sha256, value: &[u8]) -> Option<()> {
    update_length(hash, value.len() as u64)?;
    hash.update(value);
    Some(())
}

fn update_utf16_string(hash: &mut Sha256, value: &[u16]) -> Option<()> {
    update_length(hash, value.len() as u64)?;
    for code_unit in value {
        hash.update(code_unit.to_le_bytes());
    }
    Some(())
}

/// The SHA-256 wire fingerprint of the request, or `None` when a length exceeds what the
/// encoding can carry (the caller validates first, so this is a belt-and-braces refusal).
pub fn fingerprint(input: &FingerprintInput<'_>) -> Option<[u8; 32]> {
    let mut hash = Sha256::new();
    // Versioned binary domain, fixed GET method and zero-length body.
    let prefix: &[u8] = if input.reload_navigation {
        b"LBNR\x03\x00GET\0"
    } else {
        b"LBNR\x02\x00GET\0"
    };
    hash.update(prefix);
    update_u64_le(&mut hash, 0);

    update_string(&mut hash, input.url)?;
    update_u32_le(&mut hash, input.headers.len() as u32);
    for header in input.headers {
        update_length(&mut hash, header.name.len() as u64)?;
        let mut lowercase = Vec::with_capacity(header.name.len());
        lowercase.extend(header.name.iter().map(|character| character.to_ascii_lowercase()));
        hash.update(&lowercase);
        update_string(&mut hash, header.value)?;
    }
    update_u8(&mut hash, input.cache_mode);
    if input.reload_navigation {
        update_u8(&mut hash, 1);
        update_u8(&mut hash, input.reloaded_document_same_site_status?);
    }
    update_u8(&mut hash, input.include_credentials as u8);
    update_u8(&mut hash, input.same_site_status);
    update_u8(&mut hash, input.is_top_level_navigation as u8);
    update_u8(&mut hash, input.is_safe_method as u8);
    update_utf16_string(&mut hash, input.top_level_site)?;
    // URL-bound HTTP(S) requests require a non-opaque frame site; retain an explicit presence bit
    // in the wire digest.
    update_u8(&mut hash, 1);
    update_utf16_string(&mut hash, input.frame_site)?;
    update_u8(&mut hash, input.is_subframe_document as u8);
    update_u8(&mut hash, input.is_cross_site_main_frame_navigation as u8);
    update_u8(&mut hash, input.has_cross_site_ancestor as u8);

    Some(hash.finalize().into())
}

#[cfg(test)]
mod tests {
    use super::*;

    fn hex(digest: [u8; 32]) -> String {
        let mut out = String::new();
        for byte in digest {
            out.push_str(&format!("{byte:02x}"));
        }
        out
    }

    #[test]
    fn ordinary_get_matches_the_wire_vector() {
        let headers = [
            FingerprintHeader { name: b"Content-Type", value: b"text/plain" },
            FingerprintHeader { name: b"X-Test", value: b"ABC" },
        ];
        let input = FingerprintInput {
            url: b"https://example.com/x",
            headers: &headers,
            cache_mode: 0,
            include_credentials: false,
            same_site_status: 1,
            is_top_level_navigation: true,
            is_safe_method: true,
            reload_navigation: false,
            reloaded_document_same_site_status: None,
            top_level_site: &['e' as u16, 'x' as u16, 'a' as u16, 'm' as u16, 'p' as u16, 'l' as u16, 'e' as u16, '.' as u16, 'c' as u16, 'o' as u16, 'm' as u16],
            frame_site: &['e' as u16, 'x' as u16, 'a' as u16, 'm' as u16, 'p' as u16, 'l' as u16, 'e' as u16, '.' as u16, 'c' as u16, 'o' as u16, 'm' as u16],
            is_subframe_document: false,
            is_cross_site_main_frame_navigation: false,
            has_cross_site_ancestor: false,
        };
        assert_eq!(
            hex(fingerprint(&input).unwrap()),
            "c6c85550ab40a125d05b48f9273ec46be85fa01079fea6781fec24a311477243"
        );
    }

    #[test]
    fn reload_with_empty_headers_matches_the_wire_vector() {
        let input = FingerprintInput {
            url: b"http://127.0.0.1:7777/",
            headers: &[],
            cache_mode: 3,
            include_credentials: true,
            same_site_status: 0,
            is_top_level_navigation: true,
            is_safe_method: true,
            reload_navigation: true,
            reloaded_document_same_site_status: Some(1),
            top_level_site: &[0x0031, 0x0032, 0x0037, 0x002e],
            frame_site: &[0x0031, 0x0032, 0x0037, 0x002e],
            is_subframe_document: false,
            is_cross_site_main_frame_navigation: false,
            has_cross_site_ancestor: false,
        };
        assert_eq!(
            hex(fingerprint(&input).unwrap()),
            "f694117261f1ef6d332a5de5cbd649d1b29fbb88131af8d8bb06c2ed5cdce869"
        );
    }
}
