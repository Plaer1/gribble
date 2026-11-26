/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

use ak::Span;

use crate::rust_panic::abort_on_panic;

fn glob_matches(pattern: &[u8], input: &[u8], ignore_ascii_case: bool, remaining: &mut usize) -> Option<bool> {
    if pattern == b"*" {
        return Some(true);
    }
    let (mut pattern_index, mut input_index) = (0, 0);
    let mut last_star = None;
    while input_index < input.len() {
        *remaining = remaining.checked_sub(1)?;
        match pattern.get(pattern_index) {
            Some(b'*') => {
                pattern_index += 1;
                last_star = Some((pattern_index, input_index));
            }
            Some(byte)
                if *byte == input[input_index]
                    || (ignore_ascii_case && byte.eq_ignore_ascii_case(&input[input_index])) =>
            {
                pattern_index += 1;
                input_index += 1;
            }
            _ => {
                let Some((retry_pattern, retry_input)) = last_star else {
                    return Some(false);
                };
                pattern_index = retry_pattern;
                input_index = retry_input + 1;
                last_star = Some((pattern_index, input_index));
            }
        }
    }
    Some(pattern[pattern_index..].iter().all(|byte| *byte == b'*'))
}

/// # Safety
/// The spans and the exclusive budget reference must be valid for the duration of the call.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn customization_glob_matches(
    pattern: Span<'_, u8>,
    input: Span<'_, u8>,
    ignore_ascii_case: bool,
    remaining: &mut usize,
) -> i8 {
    abort_on_panic(
        || match glob_matches(pattern.as_slice(), input.as_slice(), ignore_ascii_case, remaining) {
            Some(true) => 1,
            Some(false) => 0,
            None => -1,
        },
    )
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn wildcard_respects_shared_budget_and_only_folds_ascii() {
        let mut budget = 16;
        assert_eq!(glob_matches(b"*.EXAMPLE", b"c.example", true, &mut budget), Some(true));
        assert_eq!(budget, 6);
        assert_eq!(glob_matches(b"*", b"shortcut", false, &mut budget), Some(true));
        assert_eq!(budget, 6);
        assert_eq!(glob_matches(b"abcabcx", b"abcabcx", false, &mut budget), None);
        assert_eq!(glob_matches("É".as_bytes(), "é".as_bytes(), true, &mut 4), Some(false));
    }
}
