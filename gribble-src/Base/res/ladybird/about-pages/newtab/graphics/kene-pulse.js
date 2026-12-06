/* Smooth 1-D value noise for the kene/signal weave pulse gain.
 * Local copy of Open Clank `static/js/graphics/kene-pulse.js`.
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Only the neighbouring lattice points are hashed, then eased between, so a
 * pulse has no sharp corners and no fixed repeat period.
 */
function sample(cell, seed) {
    let bits = Math.imul(cell ^ seed, 0x85ebca6b);
    bits = Math.imul(bits ^ (bits >>> 13), 0xc2b2ae35);
    return ((bits ^ (bits >>> 16)) >>> 0) / 0xffffffff;
}

export function pulseGain(phase, depth, seed) {
    const cell = Math.floor(phase);
    const t = phase - cell;
    const blend = t * t * (3 - 2 * t);
    const from = sample(cell, seed);
    const to = sample(cell + 1, seed);
    return 1 - depth * (from + (to - from) * blend);
}
