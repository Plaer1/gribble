/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

use core::ffi::c_void;

use crate::rust_panic::abort_on_panic;

// Visit the hex perimeter in column and row order, preserving placement sort ties.
fn for_each_lattice_cell(ring: i32, mut visit: impl FnMut(i32, i32)) {
    if !(1..=128).contains(&ring) {
        return;
    }
    for q in -ring..=ring {
        let first = (-ring).max(-ring - q);
        let last = ring.min(ring - q);
        if q.abs() == ring {
            for r in first..=last {
                visit(q, r);
            }
        } else {
            visit(q, first);
            visit(q, last);
        }
    }
}

/// # Safety
/// The callback and its context must remain valid through all synchronous visits.
#[unsafe(no_mangle)]
pub unsafe extern "C" fn radial_for_each_lattice_cell(
    ring: i32,
    context: *mut c_void,
    visit: unsafe extern "C" fn(*mut c_void, i32, i32),
) {
    abort_on_panic(|| {
        // SAFETY: The callback is used synchronously under the caller's contract.
        for_each_lattice_cell(ring, |q, r| unsafe { visit(context, q, r) });
    });
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn perimeter_visits_equal_the_original_order() {
        for ring in [1_i32, 2, 3, 12, 128] {
            let expected: Vec<_> = (-ring..=ring)
                .flat_map(|q| (-ring..=ring).map(move |r| (q, r)))
                .filter(|&(q, r)| q.abs().max(r.abs()).max((q + r).abs()) == ring)
                .collect();
            let mut cells = Vec::new();
            for_each_lattice_cell(ring, |q, r| cells.push((q, r)));
            assert_eq!(cells.len(), (6 * ring) as usize);
            assert_eq!(cells, expected);
        }
    }
}
