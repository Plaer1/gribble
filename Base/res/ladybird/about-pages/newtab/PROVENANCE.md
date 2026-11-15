# Open Clank background effect provenance

Rendering algorithms are adapted from the separately supplied Open Clank reference checkout at incorporated base `e1ddee317b67d85306cbf5b09e5042501311f49e` (the reference worktree was dirty). Paths below are repository-relative. `static/js/theme.js` SHA-256: `6e152b52cdc4ec43337cf3f3c111d54f0d174f949a3cfd9ccaaba37f89eadd7a`; `static/style.css` SHA-256: `e1757c75b55e12d352250715bc61b16d2f95263ef328aa1fb3dc6d51cfd89379`; `static/login.html` SHA-256: `8b02270abd3a24e5438c6b8103dc7abb9202b6c731065272a6a77f20496b5df2`. The Junction rain core incorporated by Open Clank is `static/js/graphics/junction-rain.js`, SHA-256 `789a7f98d32d3f08eebbff7495e0f7c8273594d55d9ab5ea42a38486ec48a9d7`.

## Selector-to-source mapping

| Selector | Reference renderer/core | Port in `effects.js` | Deliberate adaptation |
|---|---|---|---|
| `dots` | `static/style.css` background tile; `_BG_CLASSES` in `theme.js` | Static 20px radial-dot overlay | Canvas draw is one-shot; no frame loop. |
| `clanker-routefield` | `theme.js` `_initClankerRoutefield()` and its grid/route/bead helpers, beginning line 3480 | Grid jitter, quadratic routes, arclength bead travel, branch timing and palette | Caps grid and bead population to bound work; excludes source DOM collision masks and diagnostics. |
| `clanker-kene-weave` | `_initClankerKeneWeave()` and its graph/path/snakes, beginning line 3829 | Mirrored stair-step geometry, rotated junction graph, seeded route walks and seven active traveling snakes | Static backing raster shares the 1.8MP canvas budget. All registered snake count/speed/variation/length/lifetime controls now affect the renderer; bounded route samples provide the optional fading grid trail. |
| `clanker-lcars` | `_initClankerLcars()` plus `static/js/graphics/lcars-scanner.js` `createLcarsScanner()` (all scanner contact/beam helpers), beginning line 4267 | Four corner rails, segmented bars, status tiles and scan motion | Ports the default classic composition; omits optional status-sweep/scanner extensions and their readouts. |
| `clanker-gem-drift` | `_buildClankerDriftScene`, `_clankerDriftState`, `_initClankerGemDrift`, beginning lines 4590/4681 | Source-seeded shard placement, size/stretch, noise, independent drift/rotation phases, four polygon shapes, glow and edge fade | The registered drift/speed variation/size/intensity/middle intensity/quantity/glow/rotation controls now drive scene selection and drawing; glow sprite canvases reserve a bounded part of the 1.8MP combined canvas budget. |
| `clanker-emoji-drift` | `_buildClankerDriftScene`, `_clankerDriftFrameLerp`, `_clankerDriftState`, `_initClankerEmojiDrift`, beginning lines 4590/4827 | Source seed layout, base-count sizing, speed variation, integrated position phase, eased position, rotation, glow/intensity tests and departed-particle lifecycle | The registered drift, variation, quantity, glow, rotation, unified/split-pool, and Kitchen likelihood controls drive local image selection and rendering. A deterministic 12 Standard + 12 Kitchen subset replaces the reference's fetched catalogue; no remote catalogue, identity, consent, or replacement requests are carried over. Local decoded images are bounded to 24 files per active renderer and references are cleared when disabled/disposed. |
| `clanker-matrix-rain` | `_initClankerMatrixRain` / `_mountClankerCodeRain`; `static/js/graphics/junction-rain.js` `createJunctionRainScene`, `stepJunctionRain`, `sourceControls`, `sourceFrame`, `assignSplashStyle`, and reset/entry helpers | Junction lane/column construction, direction and rare upward spawn, entry bands, charset flicker, opacity/depth, gravity/friction, bounce, respawn and bounded 60Hz accumulator | Registry controls drive lanes, speed, flicker, spread/waves, direction/reverse chance, variety, opacity, size, optional color variation, rare upward events, bounce, gravity, collision and pool mixing. A bounded cache of same-document `.widget-grid > .widget` rectangles supplies local collision hits; DOM is scanned only on structural/resize changes, capped at 48 rectangles, and no body-sized fallback obstacle is used. Optional rare matrix emoji use the same local artwork subset. Source lanes remain capped at 180. |
| `clanker-emoji-rain` | `_initClankerEmojiRain` and same Junction rain core | Same Junction state transitions and rain math with the registered registry controls and local actual Kitchen/Standard artwork pools, plus a Unicode fallback on asset failure | Local glyph fallback replaces fetched artwork. No remote catalogue or DOM collision system. |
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

## Bounded local emoji artwork subset

The renderer uses deterministic 12-file Standard and 12-file Kitchen pools. It loads same-origin packaged files only while an emoji renderer is active; no catalogue, network, account, consent, or update request is made. The combined asset payload is bounded below 2 MB; current assets, notices, and attribution total 226,360 bytes. Standard Noto images use the source 128-unit SVG artwork canvas; Kitchen WebPs are 160×160. At their decoded dimensions, the maximum image pool accounts for 503,808 pixels. The per-renderer cache holds at most 24 images and is cleared when the effect is disabled/disposed or switched to a non-emoji renderer.

### Standard pool (Noto Emoji)

Source: `googlefonts/noto-emoji` commit `e20cbc2bbec1926686be9f9bee7d1d2cfa1fea0e`, directory `2D/svg`. These 12 SVGs are covered by `emoji-assets/standard/LICENSE` (Apache License 2.0); `emoji-assets/standard/ATTRIBUTION.md` identifies the subset. This license applies only to these Noto files. SHA-256 values:

- `emoji_u1f31f.svg` — `e1ec0fe10778c7653094582fb9e343ed6889d80658cf9dca7da1ef5bfc357c4d`
- `emoji_u1f338.svg` — `587438199f316790a9a0f614dcdd7347cccdf4acd8e9ef648d34572b185f2508`
- `emoji_u1f355.svg` — `7f9ce32866b27bc9af776d92b8cf536588622da865bb8f8a9a4a3153d9fcfe59`
- `emoji_u1f431.svg` — `fbb19611e927d40ff0188f5d4da8457e8d83faeb18a3adc66d91cb5ef17f2f1c`
- `emoji_u1f436.svg` — `0716519da2944f445ffe1936ed488dd51eb163e14071e21870f192badc87137c`
- `emoji_u1f44d.svg` — `c30d8e01a118cb2dce565d9153cb885111fade63c8191770cce4ced236dfb98a`
- `emoji_u1f600.svg` — `544b36625a90af0b952ead586044d76c00b47e112200533b9b5439c163152d66`
- `emoji_u1f602.svg` — `b553c8c7d447edbd684c436bdf49208ab142f3fc7004eb98fbe8ab6dc68451ab`
- `emoji_u1f609.svg` — `12f6e171841c75ee34110fd80e1c08d6bd6f29e510e0c26272cf013093bf4bbd`
- `emoji_u1f60d.svg` — `d621a55c839b758a62e2722564dab703f7ad4598466f52f62648ca70b7dfb541`
- `emoji_u1f680.svg` — `12fa559cc0d22b47060ae6cbaee1274cd9731f8665c3edc88f5ba12dcb7755cc`
- `emoji_u1f98b.svg` — `03a81ca88bd120c65c3ceafd770c036fe046ddc8ba1a992b220bb2ea56c826d7`

### Kitchen pool (Google Emoji Kitchen artwork)

Source: the pinned local reference pack `static/vendor/google-emoji/emoji-assets.pack`, SHA-256 `42adf0a79e4012ae71be7f5b3c348b51cdbfddc254a02829547cb60a58a4074c`; the pack manifest pins Kitchen source commit `062ffca53643d36946336cdc2c7655e2576f0a42`. The identifiers below are actual combinations decoded as lossless WebP from that local pack, not Unicode stand-ins. The reference attribution explicitly says the Kitchen source repositories did not provide a verified artwork redistribution license. This private local port preserves that disclosure and does not apply Noto Apache terms to these files. No public redistribution claim is made. SHA-256 values:

- `k_1f31f_1f321_fe0f.webp` — `53781259c6893218732ccd70543c4853052fd68a14b2b2d38cfe894747ac9366`
- `k_1f338_1f339.webp` — `92c55be60f1aa1865508daa013b92379342ab7804a78d37bf598ce66da898626`
- `k_1f355_1f357.webp` — `0d7eb6561191b0941ac71c587eaed704fb451a39c561b753b916f2ae420ac4c8`
- `k_1f431_1f433.webp` — `d80bf1b9f8097ee0d966ee06bad37b19cd6f23bc31e3f27b557e0c649bcb2583`
- `k_1f436_1f437.webp` — `4bb8dfa586d72e4939b22b6341250a644edc0e850d7a81c23cb90519dfe07404`
- `k_1f44d_1f451.webp` — `b58d62753c8fce8fa5855be286b4bef04fdd1da315c10b8b7a97c212516a904a`
- `k_1f49c_1f49d.webp` — `c8915e74e5abefc2a04530bb9399e8eddcf39a39a312e1d61c137963807be532`
- `k_1f600_1f601.webp` — `28917ca1f8bca2f911c1922c4e5391904e117f351bc17f43350b8964f93d5005`
- `k_1f602_1f603.webp` — `7478aca5582615a75ed9f4a24d423f80c84635fbed9b8cc53ef6f28251b16bc7`
- `k_1f60d_1f60e.webp` — `d5ac9f6b4b7db268da6d41c9640ecd73b9be81fd336ded279a3161ac28fe56f2`
- `k_1f680_1f69a.webp` — `4b2ddfefe2832df04fa7bface0098d42484fcce6a246a0b57ae0bca9d7addea0`
- `k_1f98b_1f98c.webp` — `59f1814e90cbcc5add0f3330adaf8ef8bb3561cb10d42700b26faf126dec821a`
