# Open Clank background effect provenance

Rendering algorithms are adapted from the separately supplied Open Clank reference checkout at incorporated base `e1ddee317b67d85306cbf5b09e5042501311f49e` (the reference worktree was dirty). Paths below are repository-relative. `static/js/theme.js` SHA-256: `6e152b52cdc4ec43337cf3f3c111d54f0d174f949a3cfd9ccaaba37f89eadd7a`; `static/style.css` SHA-256: `e1757c75b55e12d352250715bc61b16d2f95263ef328aa1fb3dc6d51cfd89379`; `static/login.html` SHA-256: `8b02270abd3a24e5438c6b8103dc7abb9202b6c731065272a6a77f20496b5df2`. The Junction rain core incorporated by Open Clank is `static/js/graphics/junction-rain.js`, SHA-256 `789a7f98d32d3f08eebbff7495e0f7c8273594d55d9ab5ea42a38486ec48a9d7`.

## Selector-to-source mapping

| Selector | Reference renderer/core | Port in `effects.js` | Deliberate adaptation |
|---|---|---|---|
| `dots` | `static/style.css` background tile; `_BG_CLASSES` in `theme.js` | Static 20px radial-dot overlay | Canvas draw is one-shot; no frame loop. |
| `clanker-routefield` | `theme.js` `_initClankerRoutefield()` and its grid/route/bead helpers, beginning line 3480 | Grid jitter, quadratic routes, arclength bead travel, branch timing and palette | Caps grid and bead population to bound work; excludes source DOM collision masks and diagnostics. |
| `clanker-kene-weave` | `_initClankerKeneWeave()` and its graph/path/snakes, beginning line 3829 | Mirrored stair-step geometry, rotated junction graph, seeded route walks and seven active traveling snakes | Static backing raster shares the 1.8MP canvas budget; omits optional source tuning controls and diagnostics. |
| `clanker-lcars` | `_initClankerLcars()` plus `static/js/graphics/lcars-scanner.js` `createLcarsScanner()` (all scanner contact/beam helpers), beginning line 4267 | Four corner rails, segmented bars, status tiles and scan motion | Ports the default classic composition; omits optional status-sweep/scanner extensions and their readouts. |
| `clanker-gem-drift` | `_buildClankerDriftScene`, `_clankerDriftState`, `_initClankerGemDrift`, beginning lines 4590/4681 | Source-seeded shard placement, size/stretch, noise, independent drift/rotation phases, four polygon shapes, glow and edge fade | Retains the source palette and default control values; caps particles at 180. |
| `clanker-emoji-drift` | `_buildClankerDriftScene`, `_clankerDriftFrameLerp`, `_clankerDriftState`, `_initClankerEmojiDrift`, beginning lines 4590/4827 | Source seed layout, base-count sizing, speed variation, integrated position phase, eased position, rotation, glow/intensity tests and departed-particle lifecycle | The reference's fetched emoji artwork pool is replaced by local Unicode emoji glyphs; no catalogue, download, identity, consent or replacement requests are carried over. |
| `clanker-matrix-rain` | `_initClankerMatrixRain` / `_mountClankerCodeRain`; `static/js/graphics/junction-rain.js` `createJunctionRainScene`, `stepJunctionRain`, `sourceControls`, `sourceFrame`, `assignSplashStyle`, and reset/entry helpers | Junction lane/column construction, direction and rare upward spawn, entry bands, charset flicker, opacity/depth, gravity/friction, bounce, respawn and bounded 60Hz accumulator | Local Katakana charset, no DOM obstacles, extension/remote emoji mixing or network assets; source lane count is capped at 180. Open Clank palette colors drops. |
| `clanker-emoji-rain` | `_initClankerEmojiRain` and same Junction rain core | Same Junction state transitions and rain math with a local emoji grapheme charset | Local glyph fallback replaces fetched artwork. No remote catalogue or DOM collision system. |
| `clanker-blueprint` | `static/login.html` `body.bg-pattern-clanker-blueprint` and `clanker-login-status-sweep` | Source 240% layered bands, source color stops/node marks, 22s ease-in-out alternate sweep | Drawn in the bounded dashboard canvas; reduced-motion paints the static midpoint. |
| `synapse` | `_initSynapse()` beginning line 5343 | Seeded signal mesh, nearest links, pulse placement and gradients | Source's unconstrained neuron formula is capped at 180 nodes. |
| `rain` | `_initRain()` beginning line 5439 | Source-seeded streak count/length/speed/phase/alpha, cached vertical-gradient sprite and travel formula | DPR/backing pixels and sprite work are bounded by the shared canvas budget. |
| `constellations` | `_initConstellations()` beginning line 5518 | Seeded star positions/drift, 148px edge threshold, alpha weighting and twinkle | Star count capped at 180. |
| `perlin-flow` | `_bgNoise2d`, `_bgSmoothNoise`, `_pointOnPolyline`, `_initPerlinFlow()` beginning line 5611 | Source smooth interpolation, 42-step noise-advected streams, polyline arclength heads and source timing | Stream count capped at 180. |
| `petals` | `_initPetals()` beginning line 5668 | Source-seeded twin ellipses, fall speed, wobble, rotation and opacity | Source particle count is preserved. |
| `sparkles` | `_initSparkles()` beginning line 5725 | Source seeded size/phase/speed/lifetime/bright cadence and four-point glow silhouette | Source particle count is preserved. |
| `embers` | `_initEmbers()` beginning line 5780 | Source-seeded lifetime, upward travel, wobble, three-color assignment, bright cadence, cached multi-color shadow sprites and additive compositing | Source particle count is preserved; sprite dimensions respect the shared pixel/DPR cap. |

`clanker-sweep` is present in the reference selector list but has no renderer or style rule in this revision, so it is omitted from the selectable patterns instead of being represented by an invented effect. Legacy values normalize to `none`.

The source's default effect ink is cyan `#62C7E8` for dark mode and blue `#2469D8` for light mode. Its remaining palette swatches are retained; a user color override replaces the primary swatch. Resource adaptations are the 1.8MP total backing-pixel budget, DPR cap 1.75, 180-particle/lane cap, 30fps owner loop, no loop while disabled/hidden/reduced-motion, and disposal on teardown. The effect module excludes whole-app startup, localStorage controls, user identity, authentication and remote emoji update flows.

The project uses GNU AGPL version 3. This directory ships the full license as `LICENSE.open-clank`; the effect module is marked `AGPL-3.0-only`. It has no runtime dependency on the reference checkout.


## Retired pattern selection

The historical LCARS renderer remains in this file for provenance and source traceability, but it is no longer selectable through Appearance. Legacy DashboardStore values using LCARS or the unimplemented sweep pattern are normalized to disabled/none for display when imported into canonical Appearance settings. The original legacy DashboardStore JSON is left untouched so those values remain recoverable.
