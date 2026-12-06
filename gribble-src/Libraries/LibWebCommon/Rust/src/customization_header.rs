/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

use ak::Span;
use std::ffi::c_void;

const SCRIPT_START: &[u8] = b"==UserScript==";
const SCRIPT_END: &[u8] = b"==/UserScript==";
const STYLE_START: &[u8] = b"==UserStyle==";
const STYLE_END: &[u8] = b"==/UserStyle==";
const SCRIPT_HEADER_LIMIT: usize = 256 * 1024;
const DIRECTIVE_LIMIT: usize = 4096;

#[derive(Clone, Copy, Debug, Default, PartialEq, Eq)]
#[repr(C)]
pub struct MetadataHeaderBounds {
    pub comment_start: usize,
    pub content_start: usize,
    pub end_marker_start: usize,
    pub comment_end: usize,
    pub uses_line_comments: bool,
}

#[derive(Clone, Copy, Debug, PartialEq, Eq)]
#[repr(u8)]
pub enum MetadataHeaderEvent {
    Directive,
    ScriptUnexpectedEnd,
    ScriptTrailingText,
    ScriptNestedHeader,
    ScriptMissingHeader,
    ScriptUnterminated,
    ScriptHeaderTooLarge,
    ScriptTooManyDirectives,
    StyleUnterminatedComment,
    StyleMissingEnd,
    StyleDuplicateHeader,
    StyleMissingHeader,
}

type Emit<'a> = dyn FnMut(MetadataHeaderEvent, usize, usize, usize) + 'a;

fn space(byte: u8) -> bool {
    byte.is_ascii_whitespace() || byte == 0x0b
}

fn left_trim(bytes: &[u8]) -> &[u8] {
    &bytes[bytes.iter().position(|&b| !space(b)).unwrap_or(bytes.len())..]
}

fn trim(bytes: &[u8]) -> &[u8] {
    let start = left_trim(bytes);
    let end = start.iter().rposition(|&b| !space(b)).map_or(0, |i| i + 1);
    &start[..end]
}

fn line_end(source: &[u8], start: usize) -> usize {
    source[start..]
        .iter()
        .position(|&b| b == b'\n')
        .map_or(source.len(), |i| start + i)
}

fn bom_len(source: &[u8]) -> usize {
    if source.starts_with(b"\xef\xbb\xbf") { 3 } else { 0 }
}

fn newlines(bytes: &[u8]) -> usize {
    bytes.iter().filter(|&&b| b == b'\n').count()
}

// Both metadata formats allow /*! headers, leading stars and a marker on the next line.
fn block_marker(source: &[u8], open: usize, close: usize, marker: &[u8], ignore_case: bool) -> Option<usize> {
    let body = &source[open + 2..close];
    let body = body.strip_prefix(b"!").unwrap_or(body);
    let skip = body.iter().position(|&b| !space(b) && b != b'*')?;
    let candidate = body.get(skip..skip + marker.len())?;
    let matches = if ignore_case {
        candidate.eq_ignore_ascii_case(marker)
    } else {
        candidate == marker
    };
    matches.then_some(close - body.len() + skip)
}

fn block_end(source: &[u8], open: usize) -> Option<usize> {
    source[open + 2..]
        .windows(2)
        .position(|s| s == b"*/")
        .map(|i| open + 2 + i)
}

fn comment_line(line: &[u8], block: bool) -> &[u8] {
    let line = trim(line);
    if block {
        trim(line.strip_prefix(b"*").unwrap_or(line))
    } else {
        line.strip_prefix(b"//").map_or(&[], trim)
    }
}

fn script_header(source: &[u8], emit: &mut Emit<'_>) -> Option<MetadataHeaderBounds> {
    use MetadataHeaderEvent::*;
    let mut start = bom_len(source);
    let mut line = 1;
    let (open, mut pos, close, is_block) = loop {
        if start > source.len() {
            emit(ScriptMissingHeader, 0, 0, 0);
            return None;
        }
        let end = line_end(source, start);
        let raw = &source[start..end];
        let trimmed = left_trim(raw);
        if trimmed.starts_with(b"/*") {
            let opener = end - trimmed.len();
            let close = block_end(source, opener);
            let limit = close.unwrap_or(source.len());
            if let Some(marker) = block_marker(source, opener, limit, SCRIPT_START, false) {
                let after_marker = marker + SCRIPT_START.len();
                let marker_end = line_end(source, after_marker);
                if trim(&source[after_marker..marker_end.min(limit)]).is_empty() {
                    line += newlines(&source[start..marker_end]);
                    break (start, marker_end + 1, close, true);
                }
            }
            let Some(close) = close else {
                emit(ScriptMissingHeader, 0, 0, 0);
                return None;
            };
            let skip_to = line_end(source, close + 2);
            line += newlines(&source[start..skip_to]) + 1;
            start = skip_to + 1;
            continue;
        }
        let body = comment_line(raw, false);
        if body == SCRIPT_START {
            break (start, end + 1, None, false);
        }
        if body == SCRIPT_END {
            emit(ScriptUnexpectedEnd, start, end, line);
        }
        start = end + 1;
        line += 1;
    };
    let content_start = pos.min(source.len());
    if (if is_block { pos } else { content_start }) - open > SCRIPT_HEADER_LIMIT {
        emit(ScriptHeaderTooLarge, open, open, line);
        return None;
    }
    let mut directives = 0;
    while pos <= source.len() {
        line += 1;
        let end = line_end(source, pos);
        let closed = close.filter(|&i| i <= end);
        let content_end = closed.unwrap_or(end);
        if content_end < pos {
            break;
        }
        let consumed = closed.map_or((end + 1).min(source.len()), |i| i + 2);
        if consumed - open > SCRIPT_HEADER_LIMIT {
            emit(ScriptHeaderTooLarge, pos, end, line);
            return None;
        }
        let body = comment_line(&source[pos..content_end], is_block);
        if body == SCRIPT_END {
            let comment_end = if is_block {
                let Some(close) = close else { break };
                if close > end && !trim(&source[end..close]).is_empty() {
                    emit(ScriptTrailingText, pos, end, line);
                    break;
                }
                close + 2
            } else {
                end
            };
            if comment_end - open > SCRIPT_HEADER_LIMIT {
                emit(ScriptHeaderTooLarge, pos, end, line);
                return None;
            }
            return Some(MetadataHeaderBounds {
                comment_start: open,
                content_start,
                end_marker_start: pos,
                comment_end,
                uses_line_comments: !is_block,
            });
        }
        if body == SCRIPT_START || (is_block && comment_line(&source[pos..end], false) == SCRIPT_START) {
            emit(ScriptNestedHeader, pos, end, line);
        } else if closed.is_some() {
            break;
        } else if body.starts_with(b"@") {
            if directives == DIRECTIVE_LIMIT {
                emit(ScriptTooManyDirectives, pos, end, line);
                return None;
            }
            directives += 1;
            let offset = body.as_ptr() as usize - source.as_ptr() as usize;
            emit(Directive, offset, offset + body.len(), line);
        }
        pos = end + 1;
    }
    emit(ScriptUnterminated, open, open, line);
    None
}

fn style_header(source: &[u8], emit: &mut Emit<'_>) -> Option<MetadataHeaderBounds> {
    use MetadataHeaderEvent::*;
    let mut i = bom_len(source);
    let mut line_start = true;
    let mut quote = None;
    let mut found = None;
    while i + 1 < source.len() {
        let byte = source[i];
        let at_line_start = line_start;
        if byte == b'\n' {
            line_start = true;
        } else if !space(byte) {
            line_start = false;
        }
        if byte == b'\\' {
            i += 2;
        } else if let Some(delimiter) = quote {
            if byte == delimiter {
                quote = None;
            }
            i += 1;
        } else if matches!(byte, b'\'' | b'"') {
            quote = Some(byte);
            i += 1;
        } else if source[i..].starts_with(b"/*") {
            let Some(close) = block_end(source, i) else {
                emit(StyleUnterminatedComment, i, i, 1);
                return None;
            };
            if let Some(marker) = block_marker(source, i, close, STYLE_START, true) {
                let content = marker + STYLE_START.len();
                let Some(end) = source[content..close]
                    .windows(STYLE_END.len())
                    .position(|v| v.eq_ignore_ascii_case(STYLE_END))
                else {
                    emit(StyleMissingEnd, marker, marker, 1);
                    return None;
                };
                if found.is_some() {
                    emit(StyleDuplicateHeader, marker, marker, 1);
                    return None;
                }
                found = Some(MetadataHeaderBounds {
                    comment_start: i,
                    content_start: content,
                    end_marker_start: content + end,
                    comment_end: close + 2,
                    uses_line_comments: false,
                });
            }
            i = close + 2;
        } else if at_line_start
            && source[i..].starts_with(b"//")
            && comment_line(&source[i..line_end(source, i)], false).eq_ignore_ascii_case(STYLE_START)
        {
            if found.is_some() {
                emit(StyleDuplicateHeader, i, i, 1 + newlines(&source[..i]));
                return None;
            }
            let first_end = line_end(source, i);
            let mut pos = first_end + 1;
            loop {
                if pos >= source.len() {
                    emit(StyleMissingEnd, i, i, 1 + newlines(&source[..i]));
                    return None;
                }
                let end = line_end(source, pos);
                let line = trim(&source[pos..end]);
                if !line.is_empty() && !line.starts_with(b"//") {
                    emit(StyleMissingEnd, i, i, 1 + newlines(&source[..i]));
                    return None;
                }
                let body = comment_line(line, false);
                if body.eq_ignore_ascii_case(STYLE_START) {
                    emit(StyleDuplicateHeader, pos, pos, 1 + newlines(&source[..pos]));
                    return None;
                }
                if body.eq_ignore_ascii_case(STYLE_END) {
                    found = Some(MetadataHeaderBounds {
                        comment_start: i,
                        content_start: first_end,
                        end_marker_start: pos,
                        comment_end: end,
                        uses_line_comments: true,
                    });
                    i = end;
                    break;
                }
                pos = end + 1;
            }
        } else {
            i += 1;
        }
    }
    if found.is_none() {
        emit(StyleMissingHeader, 0, 0, 1);
    }
    found
}

/// # Safety
/// Source and context must stay valid throughout the synchronous scan and callback.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn customization_scan_header(
    source: Span<'_, u8>,
    user_style: bool,
    context: *mut c_void,
    on_event: extern "C" fn(*mut c_void, MetadataHeaderEvent, usize, usize, usize),
) -> MetadataHeaderBounds {
    crate::rust_panic::abort_on_panic(|| {
        let mut emit = |kind, start, end, line| on_event(context, kind, start, end, line);
        let source = source.as_slice();
        if user_style {
            style_header(source, &mut emit)
        } else {
            script_header(source, &mut emit)
        }
        .unwrap_or_default()
    })
}

#[cfg(test)]
mod tests {
    use super::*;
    #[test]
    fn both_kinds_and_comment_forms_keep_exact_byte_bounds() {
        for (marker, is_style) in [("UserScript", false), ("UserStyle", true)] {
            for block in [true, false] {
                let header = if block {
                    format!("/**\r\n * =={marker}==\r\n * @name Café\r\n * ==/{marker}==\r\n */")
                } else {
                    format!("// =={marker}==\r\n// @name Café\r\n// ==/{marker}==\r")
                };
                let source = format!("\u{feff}{header}\nbody");
                let bytes = source.as_bytes();
                let mut lines = Vec::new();
                let mut emit = |kind, start, end, line| lines.push((kind, &bytes[start..end], line));
                let bounds = if is_style {
                    style_header(bytes, &mut emit)
                } else {
                    script_header(bytes, &mut emit)
                }
                .unwrap();
                assert_eq!(&bytes[bounds.comment_start..bounds.comment_end], header.as_bytes());
                assert_eq!(bounds.uses_line_comments, !block);
                if !is_style {
                    assert_eq!(
                        lines,
                        [(
                            MetadataHeaderEvent::Directive,
                            "@name Café".as_bytes(),
                            if block { 3 } else { 2 }
                        )]
                    );
                } else {
                    assert!(lines.is_empty());
                }
            }
        }
    }

    #[test]
    fn duplicate_and_case_policy_differ_by_dialect() {
        let source = b"div::after {content: '/* ==UserStyle== */'}\n// ==userstyle==\n// ==/USERSTYLE==\n/* ==UserStyle== ==/UserStyle== */";
        let mut errors = Vec::new();
        assert!(style_header(source, &mut |event, offset, _, _| errors.push((event, offset))).is_none());
        assert_eq!(
            errors,
            [(
                MetadataHeaderEvent::StyleDuplicateHeader,
                source.len() - b"==UserStyle== ==/UserStyle== */".len()
            )]
        );

        let source = b"// ==userscript==\n// ==UserScript==\n// ==/UserScript==\n/* ==UserScript== */";
        let header = script_header(source, &mut |_, _, _, _| panic!("no diagnostic")).unwrap();
        assert_eq!(
            &source[header.comment_start..header.comment_end],
            b"// ==UserScript==\n// ==/UserScript=="
        );
    }
}
