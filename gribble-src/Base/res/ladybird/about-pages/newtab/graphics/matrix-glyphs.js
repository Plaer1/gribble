/* Alpha-mask cache for matrix rain glyphs.
 * Local copy of Open Clank `static/js/graphics/matrix-glyphs.js`.
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * One white alpha mask per glyph at a fixed 48 px raster, then the reusable
 * mask is painted with a colour tint at drop size. Adaptation from upstream:
 * the advance/ink metrics come from Canvas `measureText` directly instead of
 * the `vendor/pretext-matrix.js` text shaper, and the cache is a plain Map
 * with an entry cap instead of `graphics/resources.js` `createBoundedCache`.
 * Neither difference changes the painted result for the BMP glyph set this
 * renderer uses (Katakana + ASCII).
 */
const RASTER_SIZE = 48;
const MATRIX_FONT = '400 48px monospace';
const MAX_RASTER_EDGE = 128;
const MAX_GLYPHS = 160;

export function createMatrixGlyphCache(doc) {
    const measure = doc.createElement('canvas').getContext('2d');
    const glyphs = new Map();
    let disposed = false;
    if (measure) {
        measure.font = MATRIX_FONT;
        measure.textAlign = 'left';
        measure.textBaseline = 'alphabetic';
    }

    function rasterize(text) {
        const advance = measure.measureText(text).width;
        if (!Number.isFinite(advance) || advance <= 0) return null;
        const ink = measure.measureText(text);
        const metric = (name, fallback) => Number.isFinite(ink[name]) ? ink[name] : fallback;
        const left = Math.floor(Math.min(0, -metric('actualBoundingBoxLeft', 0))) - 1;
        const right = Math.ceil(Math.max(advance, metric('actualBoundingBoxRight', advance))) + 1;
        const top = Math.floor(Math.min(0, -metric('actualBoundingBoxAscent', RASTER_SIZE * .8))) - 1;
        const bottom = Math.ceil(Math.max(0, metric('actualBoundingBoxDescent', RASTER_SIZE * .2))) + 1;
        const width = right - left;
        const height = bottom - top;
        if (width > MAX_RASTER_EDGE || height > MAX_RASTER_EDGE) return null;

        const source = doc.createElement('canvas');
        source.width = width;
        source.height = height;
        const ctx = source.getContext('2d');
        if (!ctx) return null;
        ctx.font = MATRIX_FONT;
        ctx.textAlign = 'left';
        ctx.textBaseline = 'alphabetic';
        ctx.fillStyle = '#fff';
        ctx.fillText(text, -left, -top);
        return {
            source,
            x: left / RASTER_SIZE,
            y: top / RASTER_SIZE,
            width: width / RASTER_SIZE,
            height: height / RASTER_SIZE,
        };
    }

    return {
        get size() { return glyphs.size; },
        get(text) {
            if (disposed || !measure || typeof text !== 'string' || !text) return null;
            if (glyphs.has(text)) return glyphs.get(text);
            let result = null;
            try { result = rasterize(text); } catch (_) { /* Ordinary text fallback remains available. */ }
            if (glyphs.size >= MAX_GLYPHS) {
                const oldest = glyphs.keys().next();
                if (!oldest.done) glyphs.delete(oldest.value);
            }
            glyphs.set(text, result);
            return result;
        },
        dispose() {
            if (disposed) return;
            disposed = true;
            glyphs.clear();
        },
    };
}
