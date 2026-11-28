/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

use crate::rust_panic::abort_on_panic;

const RIGHT: u8 = 0;
const DOWN: u8 = 1;
const LEFT: u8 = 2;
const UP: u8 = 3;
const BELOW_THRESHOLD: u8 = 4;
const HYSTERESIS_SLOPE: f64 = 1.428_148_006_742_114_4; // tan(55°)

#[unsafe(no_mangle)]
pub extern "C" fn gesture_motion_direction(
    start_x: f64,
    start_y: f64,
    end_x: f64,
    end_y: f64,
    threshold: f64,
    previous: u8,
) -> u8 {
    abort_on_panic(|| {
        let mut dx = end_x - start_x;
        let mut dy = end_y - start_y;
        if dx.abs() < threshold && dy.abs() < threshold && dx * dx + dy * dy < threshold * threshold {
            return BELOW_THRESHOLD;
        }
        if !dx.is_finite() || !dy.is_finite() {
            // Finite input coordinates can still overflow on subtraction.
            dx = end_x * 0.5 - start_x * 0.5;
            dy = end_y * 0.5 - start_y * 0.5;
        }
        let (forward, sideways) = match previous {
            RIGHT => (dx, dy),
            DOWN => (dy, dx),
            LEFT => (-dx, dy),
            UP => (-dy, dx),
            _ => (0.0, 0.0),
        };
        if forward > 0.0 && sideways.abs() / forward <= HYSTERESIS_SLOPE {
            return previous;
        }
        let (x, y) = (dx.abs(), dy.abs());
        // At a diagonal, select the direction clockwise from the diagonal.
        match (dx >= 0.0, dy >= 0.0) {
            (true, true) if y >= x => DOWN,
            (false, true) if y <= x => LEFT,
            (false, false) if y >= x => UP,
            (true, false) if y <= x => RIGHT,
            (true, true) => RIGHT,
            (false, true) => DOWN,
            (false, false) => LEFT,
            (true, false) => UP,
        }
    })
}

#[cfg(test)]
mod tests {
    use super::*;

    #[test]
    fn stroke_distance_and_diagonals() {
        let direction = |x, y| gesture_motion_direction(0.0, 0.0, x, y, 5.0, BELOW_THRESHOLD);
        assert_eq!(direction(2.0, 2.0), BELOW_THRESHOLD);
        assert_eq!(direction(3.0, 4.0), DOWN);
        assert_eq!(direction(5.0, 5.0), DOWN);
        assert_eq!(direction(-5.0, 5.0), LEFT);
        assert_eq!(direction(-5.0, -5.0), UP);
        assert_eq!(direction(5.0, -5.0), RIGHT);
    }

    #[test]
    fn stroke_direction_keeps_hysteresis() {
        assert_eq!(gesture_motion_direction(0.0, 0.0, 5.0, 6.0, 5.0, RIGHT), RIGHT);
        assert_eq!(gesture_motion_direction(0.0, 0.0, 5.0, 8.0, 5.0, RIGHT), DOWN);
    }
}
