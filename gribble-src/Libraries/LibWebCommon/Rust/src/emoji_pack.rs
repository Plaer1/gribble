/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

use ak::Span;

const MAGIC: &[u8; 8] = b"GRBEMJ01";
const MAX_IMAGES: u32 = 200_000;
const MAX_IMAGE_BYTES: usize = 256 * 1024;

fn le_u32(bytes: &[u8], offset: usize) -> Option<u32> {
    Some(u32::from_le_bytes(bytes.get(offset..offset + 4)?.try_into().ok()?))
}

fn image_count(pack: &[u8]) -> Option<u32> {
    if !pack.starts_with(MAGIC) {
        return None;
    }
    let count = le_u32(pack, MAGIC.len())?;
    if !(1..=MAX_IMAGES).contains(&count) {
        return None;
    }
    pack.get(..MAGIC.len() + 4 + count as usize * 4)?;
    Some(count)
}

/// # Safety
/// The pack span must remain valid for the call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn emoji_pack_count(pack: Span<'_, u8>) -> u32 {
    crate::rust_panic::abort_on_panic(|| image_count(pack.as_slice()).unwrap_or(0))
}

fn image_range(pack: &[u8], seed: u32) -> Option<core::ops::Range<usize>> {
    let count = image_count(pack)?;
    let index_start = MAGIC.len() + 4;
    let payload_start = index_start + count as usize * 4;
    let index = (seed % count) as usize;
    let end = le_u32(pack, index_start + index * 4)? as usize;
    let start = if index == 0 {
        0
    } else {
        le_u32(pack, index_start + (index - 1) * 4)? as usize
    };
    let size = end.checked_sub(start)?;
    if !(12..=MAX_IMAGE_BYTES).contains(&size) {
        return None;
    }
    let range = payload_start.checked_add(start)?..payload_start.checked_add(end)?;
    let image = pack.get(range.clone())?;
    if !image.starts_with(b"RIFF") || image.get(8..12)? != b"WEBP" {
        return None;
    }
    Some(range)
}

#[repr(C)]
pub struct EmojiPackImage {
    pub offset: usize,
    pub length: usize,
}

/// # Safety
/// The pack span must remain valid for the call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn emoji_pack_find_image(pack: Span<'_, u8>, seed: u32) -> EmojiPackImage {
    crate::rust_panic::abort_on_panic(|| {
        image_range(pack.as_slice(), seed).map_or(EmojiPackImage { offset: 0, length: 0 }, |range| EmojiPackImage {
            offset: range.start,
            length: range.len(),
        })
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn returns_one_member_and_rejects_corrupt_entries() {
        let mut pack = b"GRBEMJ01\x02\0\0\0\x0c\0\0\0\x18\0\0\0RIFF\0\0\0\0WEBPRIFF\0\0\0\0WEBP".to_vec();
        assert_eq!(image_count(&pack), Some(2));
        assert_eq!(image_count(&pack[..19]), None);
        assert_eq!(image_range(&pack, 3), Some(32..44));
        assert_eq!(image_range(&pack, u32::MAX - 1), Some(20..32));
        assert_eq!(image_range(&pack[..43], 1), None);
        pack[16] = 11;
        assert_eq!(image_range(&pack, 1), None);
        assert_eq!(image_range(b"untrusted", 0), None);
    }
}
