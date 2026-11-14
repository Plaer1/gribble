# Open Clank background effect provenance

The listed selectors and rendering families are adapted from `static/js/theme.js` in the separately supplied Open Clank reference checkout, HEAD `e1ddee317b67d85306cbf5b09e5042501311f49e` (dirty reference tree). Source paths are repository-relative. `theme.js` SHA-256: `6e152b52cdc4ec43337cf3f3c111d54f0d174f949a3cfd9ccaaba37f89eadd7a`; its static background sheet `static/style.css` SHA-256: `e1757c75b55e12d352250715bc61b16d2f95263ef328aa1fb3dc6d51cfd89379`.

## Selector-to-source mapping

| Selector | Reference rendering core | Adaptation in this module |
|---|---|---|
| `dots` | `theme.js` `_BG_CLASSES` lines 718–723; `static/style.css` 236–239 | Static 20px radial-dot tile, rendered to the bounded overlay. |
| `clanker-routefield` | `theme.js` `_initClankerRoutefield()` line 3480 and following | Jittered grid nodes, quadratic paths and a bounded traveling-bead pool. No source DOM obstacle field, branch/collision diagnostics, or theme scene cache. |
| `clanker-kene-weave` | `_initClankerKeneWeave()` line 3829 and following | Source's upper stair-step motif and mirrored lower motif, with repeated offset/rotated junctions. Uses bounded viewport tiling; omits source graph/palette controls. |
| `clanker-lcars` | `_initClankerLcars()` line 4267 and following | Asymmetric corner rails, segmented status bars, tiles and moving scan line. Omits scanner modes/readouts and advanced source controls. |
| `clanker-gem-drift` | `_initClankerGemDrift()` line 4681; shard draw path immediately after | Four faceted shard silhouettes with rotating/drifting particles. Uses local theme ink instead of source's multi-color theme palette/scene state. |
| `clanker-emoji-drift` | `_initClankerEmojiDrift()` line 4827 and following | Slowly drifting glyph particles. Remote emoji catalogs, downloads, consent and replacement lifecycle are intentionally absent; glyphs are local Unicode. |
| `clanker-matrix-rain` | `_initClankerMatrixRain()` line 5323 and shared `_mountClankerCodeRain` renderer | Falling local Katakana/Latin glyph columns. |
| `clanker-emoji-rain` | `_initClankerEmojiRain()` line 5332 and shared code-rain renderer | Falling locally generated decorative glyphs; no fetched artwork. |
| `clanker-sweep` | Selector in `_BG_CLASSES` line 720; no dedicated `_init` function in this reference revision; related moving sweep in login stylesheet lines 105–118 | Bounded horizontal color-band sweep. |
| `clanker-blueprint` | Selector in `_BG_CLASSES` line 720; login stylesheet lines 105–118 | Same source status-sweep gradient plus the two source node marks, drawn on canvas. |
| `synapse` | `_initSynapse()` line 5343 and following | Moving signal nodes with a short-range connection mesh. |
| `rain` | `_initRain()` line 5439 and following | Falling angled rain strokes. |
| `constellations` | `_initConstellations()` line 5518 and following | Sparse nodes with distance-limited connecting lines and slow twinkle. |
| `perlin-flow` | `_initPerlinFlow()` line 5611 and following | Layered smooth flow trajectories; no external noise library. |
| `petals` | `_initPetals()` line 5668 and following | Rotating falling petal particles. |
| `sparkles` | `_initSparkles()` line 5725 and following | Pulsing crossed-star particles. |
| `embers` | `_initEmbers()` line 5780 and following | Rising warm particle family represented with bounded local-ink particles. |

The source uses the Open Clank repository `LICENSE`, GNU AGPL version 3. This directory ships the full license as `LICENSE.open-clank`; `effects.js` is marked `AGPL-3.0-only`. There is no source checkout/runtime dependency in the Ladybird page. The effect module excludes whole-app startup, localStorage controls, user identity, authentication and remote emoji update flows.
