/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

//! The exec-launched Android Hub has no Minikin runtime. Keep a coverage index without retaining the font mappings.

use super::font_files::{SystemFontFile, for_each_font_file_in_uri};
use super::matcher::SystemFontMatch;
use crate::face::FfiFaceStyle;
use crate::harfbuzz::HbFace;
use crate::typeface::Typeface;
use ak::Utf16FlyString;
use std::collections::HashSet;
use std::ffi::c_void;
use std::sync::LazyLock;

unsafe extern "C" {
    fn hb_set_create() -> *mut c_void;
    fn hb_set_destroy(set: *mut c_void);
    fn hb_face_collect_unicodes(face: *mut HbFace, set: *mut c_void);
    fn hb_set_next_range(set: *const c_void, first: *mut u32, last: *mut u32) -> i32;
}

fn coverage(face: &Typeface) -> Vec<(u32, u32)> {
    let mut ranges = Vec::new();
    // SAFETY: The borrowed face outlives collection. The set is local, owned here and destroyed after enumeration.
    unsafe {
        let set = hb_set_create();
        hb_face_collect_unicodes(face.face().as_ptr(), set);
        let (mut first, mut last) = (u32::MAX, u32::MAX);
        while hb_set_next_range(set, &raw mut first, &raw mut last) != 0 {
            ranges.push((first, last));
        }
        hb_set_destroy(set);
    }
    ranges
}

struct InstalledFace {
    file: SystemFontFile,
    family: String,
    style: FfiFaceStyle,
    ranges: Vec<(u32, u32)>,
}

static FACES: LazyLock<Vec<InstalledFace>> = LazyLock::new(|| {
    let mut installed = Vec::new();
    for_each_font_file_in_uri(b"file:///system/fonts", &mut HashSet::new(), |_, faces| {
        for (file, face) in faces {
            let family = String::from_utf16_lossy(&face.facts().family.to_utf16());
            if !family.is_empty() {
                installed.push(InstalledFace {
                    file,
                    family,
                    style: face.facts().style,
                    ranges: coverage(&face),
                });
            }
        }
    });
    installed
});

fn best_face(
    family: &Utf16FlyString,
    style: FfiFaceStyle,
    code_point: Option<u32>,
    prefer_color_emoji: bool,
) -> Option<&'static InstalledFace> {
    let name = String::from_utf16_lossy(&family.to_utf16());
    let requested = match name.as_str() {
        "sans-serif" | "system-ui" => "Roboto",
        "serif" => "Noto Serif",
        "monospace" => "Droid Sans Mono",
        other => other,
    };
    FACES
        .iter()
        .filter_map(|face| {
            let exact = face.family.eq_ignore_ascii_case(requested);
            if let Some(cp) = code_point {
                let index = face.ranges.partition_point(|&(_, last)| last < cp);
                if face.ranges.get(index)?.0 > cp {
                    return None;
                }
            } else if !exact {
                return None;
            }
            let mut score = u32::from(face.style.weight.abs_diff(style.weight))
                + 100 * u32::from(face.style.width.abs_diff(style.width))
                + if face.style.slope == style.slope { 0 } else { 1000 };
            if !exact {
                score += if face.family == "Roboto" { 2000 } else { 4000 };
            }
            if code_point.is_some() && (face.family == "Noto Color Emoji") != prefer_color_emoji {
                score += 10000;
            }
            Some((score, face))
        })
        .min_by_key(|&(score, _)| score)
        .map(|(_, face)| face)
}

pub(super) fn match_family_style(family: &Utf16FlyString, style: FfiFaceStyle) -> Option<SystemFontMatch> {
    Some(SystemFontMatch::File(
        best_face(family, style, None, false)?.file.clone(),
    ))
}

pub(super) fn match_code_point(
    code_point: u32,
    base_family: &Utf16FlyString,
    style: FfiFaceStyle,
    prefer_color_emoji: bool,
) -> Option<SystemFontMatch> {
    Some(SystemFontMatch::File(
        best_face(base_family, style, Some(code_point), prefer_color_emoji)?
            .file
            .clone(),
    ))
}

pub(super) fn resolve_family(family: &Utf16FlyString, weight: u16, slope: u8) -> Option<Utf16FlyString> {
    let face = best_face(
        family,
        FfiFaceStyle {
            weight,
            width: 5,
            slope,
        },
        None,
        false,
    )?;
    Some(Utf16FlyString::from_utf8(&face.family))
}
