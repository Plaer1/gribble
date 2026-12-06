/* Backing-store scale for the pattern background canvases.
 * Derived from Open Clank `static/js/graphics/background-canvas.js`
 * (backgroundBackingScale) and `static/js/graphics/surfaceBudget.js`
 * (GRAPHICAL_SURFACE_LIMITS.canvasPixels / dpr).
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * Full-viewport decoration stays inside one 4 MiB RGBA surface per layer and
 * one 4096 px edge, so CSS coordinates remain viewport units on ultrawide and
 * HiDPI screens without allocating an unbounded raster.
 */
export function backgroundBackingScale(width, height, pixelRatio) {
    const w = Math.max(1, width);
    const h = Math.max(1, height);
    return Math.min(pixelRatio || 1, 2, 4096 / Math.max(w, h), Math.sqrt(4194304 / (w * h)));
}
