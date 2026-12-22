# Open Clank background effect provenance

Rendering algorithms are adapted from the separately supplied Open Clank reference checkout. The **incorporated base** is `e1ddee317b67d85306cbf5b09e5042501311f49e` (the reference worktree was dirty). This revision additionally ports the upstream delta **`e1ddee317..HEAD`** of the `2026-10-29` import (code under `clank-code/static/`). Paths below are repository-relative. Base-revision SHA-256 values: `static/js/theme.js` `6e152b52cdc4ec43337cf3f3c111d54f0d174f949a3cfd9ccaaba37f89eadd7a`; `static/style.css` `e1757c75b55e12d352250715bc61b16d2f95263ef328aa1fb3dc6d51cfd89379`; `static/login.html` `8b02270abd3a24e5438c6b8103dc7abb9202b6c731065272a6a77f20496b5df2`; `static/js/graphics/junction-rain.js` `789a7f98d32d3f08eebbff7495e0f7c8273594d55d9ab5ea42a38486ec48a9d7`. The HEAD-delta files (unhashed here) are `js/theme.js`, `js/themeDefaults.js`, `style.css`, `login.html`, and `js/graphics/{background-canvas,junction-rain,kene-pulse,kene-tail-batch,lcars-status-sweep,drift-sprites,matrix-glyphs,scene-owner,surfaceBudget}.js`.

## Upstream delta `e1ddee317..HEAD` — what changed in this revision

### New local modules under `graphics/`

| File | Upstream source | Note |
|---|---|---|
| `graphics/background-scale.js` | `graphics/background-canvas.js` `backgroundBackingScale` + `graphics/surfaceBudget.js` | `min(dpr, 2, 4096/max(w,h), sqrt(4194304/(w*h)))`. |
| `graphics/kene-pulse.js` | `graphics/kene-pulse.js` | Smooth 1-D value-noise `pulseGain`. |
| `graphics/kene-tail-batch.js` | `graphics/kene-tail-batch.js` | `traceKeneRange` + `createKeneTailBatch` (bundled tails above 64 snakes). |
| `graphics/lcars-status-sweep.js` | `graphics/lcars-status-sweep.js` | 22 s cycle at speed 1.0, styles 0-3, `rtl`. |
| `graphics/drift-sprites.js` | `graphics/drift-sprites.js` | `rasterGem` pre-rasterized shards + native emoji sprites. |
| `graphics/matrix-glyphs.js` | `graphics/matrix-glyphs.js` | Alpha-mask cache. **Adaptation:** advance/ink metrics from Canvas `measureText` instead of `vendor/pretext-matrix.js`; a capped `Map` instead of `graphics/resources.js` `createBoundedCache`. Painted result is unchanged for the BMP glyph set used. |
| `graphics/theme-defaults.js` | `js/themeDefaults.js` | `CLANKER_THEME_DEFAULTS` per-theme pattern/intensity/size/controls. |

### Registry (`background-controls.js`) delta

- **NEW** `clanker-routefield` controls: `gridDensity` 50-200 def 100, `activity` 0-200 def 100, `speed` 0-250 def 100, `trackBrightness` 0-100 def 100.
- **NEW** `clanker-kene-weave` controls: `weaveIntensity`, `snakeIntensity`, `pulseWeave`, `pulseSnakes`, `pulseVariation`, `pulseSpeed`. `snakeCount` max **64 -> 128** (snake pool likewise 64 -> 128).
- **NEW** pattern `clanker-signal-weave` (hybrid kene mount) + `gridResolution` 60-180 def 100, `signalActivity` 0-100 def 50.
- **NEW** `clanker-lcars` registry: `visualMode` select (`classic`/`status-sweep`), the scanner controls, `statusSweepDirection`. Shared sweep keys (`mode`, `sweepStyle`, `scanSpeed`, `beamWidth`, `scanRange`, `sweepBrightness`, `gridDetail`) are now visible in **both** visual modes; the rest are `classic`-only. `statusSweepSpeed` is **dead** — retained for round-tripping old stored values but hidden (`showWhen` value `__legacy__`, never selectable).
- **REMOVED** code-rain controls: `splashRainBounceSides`, `splashBounce`, `splashGravity`, `splashCollisionForce` (the bounce/gravity/collision model is gone from the physics too).
- **NEW** shared `speedGain` (25-200%, def 100%) on every animated pattern — see "Speed slider" below.
- Emoji-drift `driftSpeed` range narrowed to 0-200 (upstream), gem-drift stays 25-500.

### Defaults (from `themeDefaults.js`)

| | base | HEAD (ported) |
|---|---|---|
| pattern dark | `clanker-emoji-drift` | **`clanker-signal-weave`** |
| pattern light | `clanker-lcars` | **`clanker-kene-weave`** |
| intensity dark | 0.65 | **0.2** |
| intensity light | 0.55 | **0.70** |
| size light | 1 | **1.8** (dark is 1.8 too) |

Effect ink is unchanged: `#62C7E8` dark / `#2469D8` light. Per-pattern control defaults from `themeDefaults.js` are applied in `graphics/theme-defaults.js` as the base layer under user-stored controls.

### Renderers

- `clanker-routefield`: lazy bead seeding and the junction handoff fix are ported; the static raster layer for grid/routes/nodes is **partial** (see "Unfinished").
- `clanker-kene-weave`: snake pool 64->128, `pulseGain` pulse on weave/snakes, DOM-layered static raster retained. The upstream shared `_mountKeneWeave` head-clearance spawn/handoff helpers and `createKeneTailBatch` batching above 64 snakes are **partial** (batch helper is ported as a module but the mount still uses the per-snake tail path).
- `clanker-signal-weave` (**NEW**): hybrid mode of the kene mount — `gridResolution` tile spacing, up to 24 signal lanes on the transverse strands, golden-ratio packet phase, 3-ring glow heads, square lane terminals.
- `clanker-lcars`: new `status-sweep` visual mode via `graphics/lcars-status-sweep.js`; the CSS sweep animation is not used.
- `clanker-gem-drift`: `graphics/drift-sprites.js` `rasterGem` is ported as a module; the draw loop still traces the polygon per frame (**partial**).
- `clanker-emoji-drift`: pattern-specific backgrounds **`#282828` dark / `#dedede` light**. The upstream placeholder cross-fade (220 ms), native-only shard wrapping and glow-only-for-real-artwork changes are **not** ported (see "Unfinished").
- `clanker-matrix-rain` / `clanker-emoji-rain`: junction-rain physics rewritten to **constant-speed per-paint travel** (60 Hz accumulator removed), **DOM obstacle collision removed**, lane cap **4096 -> 640**, `graphics/matrix-glyphs.js` alpha-mask cache available. `requireHardware:true` is upstream-only and not carried over (we have no WebGL consumer).
- `dots`, `clanker-blueprint`: unchanged. `clanker-sweep`: still unimplemented.
- `synapse` / `rain` / `constellations` / `perlin-flow` / `petals` / `sparkles` / `embers`: DPR handling only, via `graphics/background-scale.js`.

### 24 fps ceiling (our ask, not upstream)

Every animated path is capped at **24 fps**. `FRAME_INTERVAL = 1000/24` is the base cadence; `frameInterval()` clamps the drift path's adaptive `1000/(8+16*sqrt(motion))` (which reaches ~125 fps at `motion=0`) to at least `FRAME_INTERVAL`. Upstream per-pattern `maxFps` values that are lower still apply (kene/signal 20, gem-drift 20) via `PATTERN_MAX_FPS`; none exceeds 24.

### Speed slider (our ask, not upstream)

One shared control `speedGain` (label "Speed", 25-200%, default 100%) is registered on every animated pattern and renders in Appearance through the generic per-pattern control panel. It is a **single multiplier composed on top** of the pattern's own speed-ish control — routefield `speed`, drift `driftSpeed`, kene `snakeSpeed`/`pulseSpeed`, rain `splashRainSpeed`, LCARS `scanSpeed` — not a duplicate. `applySpeedGain()` in `effects.js` applies it; 100% is a no-op.

### Visual-parity constants — deliberately relaxed

Our earlier caps made every pattern look sparser than upstream at the same viewport. They are raised as follows. **This is a deliberate relaxation of an earlier bound, not a bug fix** — the perf consequence is a larger backing store and a much denser drift scene.

| Constant | Was | Now | Upstream | Perf consequence |
|---|---|---|---|---|
| `MAX_DPR` | 1.75 | **2** | 2 (`backgroundBackingScale`) | Up to ~1.3x more backing pixels on HiDPI. |
| `MAX_PIXELS` | 1_800_000 | **4_194_304** | 4.19 MP | ~2.3x the RGBA backing per layer. |
| Drift shard cap | 180-family (`MAX_PARTICLES`) | **720** (`MAX_DRIFT_SHARDS`) | `min(720, ceil(max(140, w*h/5600)*2.5))` | Up to 4x the drift shards; this is the main visual-density change. |
| Built-in particle cap (`MAX_PARTICLES`) | 180 | 180 (unchanged) | varies | Upstream changes DPR handling only for these. |

Compare at **DPR 1, 1100x720**; above that our budget can still downscale the backing store for the kene two-layer split.

## Deliberate adaptations we KEEP

- **`gemSizeFloor` / `gemSizeCeiling` / `legacySizeVariation`** drift controls: our extension over upstream's single `gemSizeVariation`. Explicit lower/upper particle-size bounds replace the legacy symmetric spread so a saved floor/ceiling survives re-normalizing. Kept because existing stored settings depend on them.
- **Local emoji artwork subset** (see below): no remote catalogue, identity, consent, or replacement requests. Kept for offline/privacy.
- **Bounded runtime style**: no loop while disabled/hidden/reduced-motion; disposal zeroes canvas w/h on teardown; backpressure probe caps pixel ceiling under late paints. Kept.
- **`clanker-lcars` is selectable in JS but not in the C++ pattern allow-list** — see "Out-of-scope boundary" below.

## Out-of-scope boundary (not changed in this revision)

These files gate the new patterns/controls end-to-end and are **outside the file scope of this change**. They must be updated separately or the new entries will not persist or appear in the picker:

- `Libraries/LibWebView/Settings.cpp` — `supported_patterns` (16 strings) rejects `clanker-signal-weave` and `clanker-lcars` (resets to `none`, `enabled=false`); `BACKGROUND_CONTROL_DEFINITIONS` (84 entries) drops every new control key on save/load.
- `Libraries/LibWebView/Settings.h` — `NewTabBackground` defaults are still `pattern: "clanker-emoji-drift"`, `intensity: 0.65`, `size: 2.3`.
- `Base/res/ladybird/about-pages/settings/appearance.js` — `SUPPORTED_NEW_TAB_PATTERNS` (16 strings) and `DEFAULT_NEW_TAB_BACKGROUND` still use the old pattern/default set.
- `UI/cmake/ResourceFiles.cmake` — **was** edited in this revision, narrowly, to install the new `newtab/graphics/*` files (they would otherwise 404 at import). Flagged here because it sits outside the stated file scope.

## Selector-to-source mapping

| Selector | Reference renderer/core | Port in `effects.js` | Deliberate adaptation |
|---|---|---|---|
| `dots` | `static/style.css` background tile; `_BG_CLASSES` in `theme.js` | Static 20px radial-dot overlay | Canvas draw is one-shot; no frame loop. |
| `clanker-routefield` | `theme.js` `_initClankerRoutefield()` and its grid/route/bead helpers, beginning line 3480 | Grid jitter, quadratic routes, arclength bead travel, branch timing and palette | Caps grid and bead population to bound work; excludes source DOM collision masks and diagnostics. |
| `clanker-kene-weave` | `_initClankerKeneWeave()` and its graph/path/snakes, beginning line 3829 | Mirrored stair-step geometry, rotated junction graph, seeded route walks and seven active traveling snakes | Static backing raster shares the 1.8MP canvas budget. All registered snake count/speed/variation/length/lifetime controls now affect the renderer; bounded route samples provide the optional fading grid trail. |
| `clanker-lcars` | `_initClankerLcars()` plus `static/js/graphics/lcars-scanner.js` `createLcarsScanner()` (all scanner contact/beam helpers), beginning line 4267 | Four corner rails, segmented bars, status tiles and scan motion | Ports the default classic composition; omits optional status-sweep/scanner extensions and their readouts. |
| `clanker-gem-drift` | `_buildClankerDriftScene`, `_clankerDriftState`, `_initClankerGemDrift`, beginning lines 4590/4681 | Source-seeded shard placement, size/stretch, noise, independent drift/rotation phases, four polygon shapes, glow and edge fade | The registered drift/speed variation/size/intensity/middle intensity/quantity/glow/rotation controls now drive scene selection and drawing; glow sprite canvases reserve a bounded part of the 1.8MP combined canvas budget. |
| `clanker-emoji-drift` | `_buildClankerDriftScene`, `_clankerDriftFrameLerp`, `_clankerDriftState`, `_initClankerEmojiDrift`, beginning lines 4590/4827 | Source seed layout, base-count sizing, speed variation, integrated position phase, eased position, rotation, glow/intensity tests and departed-particle lifecycle | The registered drift, variation, quantity, glow, rotation, unified/split-pool, and Kitchen likelihood controls drive local image selection and rendering. A deterministic 96 Standard + 96 Kitchen subset replaces the reference's fetched catalogue; no remote catalogue, identity, consent, or replacement requests are carried over. Local decoded images are bounded to 192 files per active renderer and references are cleared when disabled/disposed. |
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

The source's default effect ink is cyan `#62C7E8` for dark mode and blue `#2469D8` for light mode. Its remaining palette swatches are retained; a user color override replaces the primary swatch. Resource adaptations are the **4.19 MP** total backing-pixel budget, **DPR cap 2**, drift shard cap **720** (built-in patterns keep a 180-particle cap), a hard **24 fps** ceiling on every animated path, no loop while disabled/hidden/reduced-motion, and disposal on teardown. The effect module excludes whole-app startup, localStorage controls, user identity, authentication and remote emoji update flows.

The project uses GNU AGPL version 3. This directory ships the full license as `LICENSE.open-clank`; the effect module is marked `AGPL-3.0-only`. It has no runtime dependency on the reference checkout.


## Unfinished in this revision

Exact list of what is **not** ported from `e1ddee317..HEAD`:

1. **Kene shared mount** (`_mountKeneWeave` head-clearance spawn/handoff helpers `keneBirthSites` / `keneBirthSite` / `keneSuccessor`, deferred spawn). The snake pool is 128 and pulse works, but snake spawn still uses the previous random-route selection, so a speed change or the 16 s boundary can still teleport a head.
2. **`createKeneTailBatch` batching above 64 snakes** — the module is ported and imported, but `drawKene` still uses the per-snake tail-bucket path for every snake count.
3. **Routefield static raster layer** for grid/routes/nodes. The lazy bead seeding and junction handoff fix are in; the one-shot static track raster is not, so tracks are redrawn per frame.
4. **Gem-drift `rasterGem` per-frame swap** — `graphics/drift-sprites.js` is ported; `drawGem` still traces the shard polygon per frame rather than `drawImage`-ing a cached sprite.
5. **Emoji-drift placeholder cross-fade (220 ms), native-only shard wrapping, glow-only-for-real-artwork** — not ported. The pattern-specific `#282828`/`#dedede` backgrounds **are** in.
6. **`_retireBackgroundSurface` canvas w/h zeroing on the static backing layer** — teardown zeroes the animated canvas; the kene static backing is removed but not zeroed.
7. **`requireHardware:true`** on matrix/emoji rain (upstream WebGL consumer) — not carried over; we have no WebGL backend.

## Retired pattern selection

The historical LCARS renderer remains in this file for provenance and source traceability, but it is no longer selectable through Appearance. Legacy DashboardStore values using LCARS or the unimplemented sweep pattern are normalized to disabled/none for display when imported into canonical Appearance settings. The original legacy DashboardStore JSON is left untouched so those values remain recoverable.

## Bounded local emoji artwork subset

The renderer packages deterministic local pools of 96 Standard and 96 Kitchen images. The existing 12+12 files are retained; additions are selected at even intervals from the pinned sorted source catalogs. Emoji drift uses a per-scene shuffled deck with no repeats until that selected pool is exhausted. Unified mode shuffles the combined 192-item pool; split mode maintains independent 96-item decks and chooses a pool using the configured Kitchen likelihood. Exhaustion triggers a deterministic reshuffle for that deck. Code-rain restyles consume the same deck semantics. No asset is requested from the network. Images are loaded only when an emoji renderer is active and references are cleared on disable/dispose. At most192 image objects are retained by the per-renderer cache. The nominal SVG viewBox plus WebP source-area estimate is 4,030,464 pixels (96×128×128 SVG viewBox units plus 96×160×160 WebP source areas); actual intrinsic SVG raster size and decoded heap are browser-dependent, and no decoded-heap bound is claimed. Combined packaged artwork, notices and license files total 1,060,539 bytes; artwork payload is 1,058,731 bytes.

### Standard pool (Noto Emoji)

Source: `googlefonts/noto-emoji` commit `e20cbc2bbec1926686be9f9bee7d1d2cfa1fea0e`, directory `2D/svg`. The selected 96 SVGs are covered by `emoji-assets/standard/LICENSE` (Apache License 2.0); `emoji-assets/standard/ATTRIBUTION.md` identifies the subset. This license applies only to these Noto files. The existing 12 retained artwork files include the two historical whitespace-normalized files noted in the attribution. SHA-256 values:

- `emoji_u00a9.svg` — `5a4a7b0c30a491873a772130dafe26f14acd0fe2de2ce0c6e0c4c6d5ce72c296`
- `emoji_u1f197.svg` — `04eca5039d907800a586fbc3d271dc411fd367a64f35719098ce3c2a65f077b2`
- `emoji_u1f30b.svg` — `17c27563ce2a0b783cb0e97bd1dabdde870c4b715ce99670b1334c007ce14f60`
- `emoji_u1f31f.svg` — `e1ec0fe10778c7653094582fb9e343ed6889d80658cf9dca7da1ef5bfc357c4d`
- `emoji_u1f321.svg` — `90803f46249e4d42e4177a5dec1dfe82f6d61b40ccf37c23edadee66af324aaa`
- `emoji_u1f32f.svg` — `0082a61a6a84e5cce9ce04461dbad52a1c125634673e640b60b05fccae6972fc`
- `emoji_u1f337.svg` — `903a426ac185391cf7801b878333aed734692676f7be02a1793f2c3292ab6c9b`
- `emoji_u1f338.svg` — `587438199f316790a9a0f614dcdd7347cccdf4acd8e9ef648d34572b185f2508`
- `emoji_u1f33f.svg` — `34d3dd811644685688b50fa0ef60e772a6b6fa747a5a855e24cf1239d6a5fce6`
- `emoji_u1f347.svg` — `70d1a134e7b55cf3e16ecbfd5f0e71675616cf193ee8e0e00446e8cd8cc97960`
- `emoji_u1f34e.svg` — `b74174d580462c259f2fb0cdceeb3734203cca15f669c5d9c18fc9f2336586a4`
- `emoji_u1f355.svg` — `7f9ce32866b27bc9af776d92b8cf536588622da865bb8f8a9a4a3153d9fcfe59`
- `emoji_u1f359.svg` — `fe6f58affae7b111fb79de529f25c063b10f2e94ccfb4d67b71726220370fbd6`
- `emoji_u1f360.svg` — `3bf1a4e120d314e229c47873abe62dff013e158496a81924ff30917fad4a4374`
- `emoji_u1f367.svg` — `d4dad28015d39d2cf56adef343015eb4ee734ff32c60aa278b7b095480397a3f`
- `emoji_u1f36f.svg` — `05596d61b0c62d48f1b5c0d87802d58efbea61a8a33cfcbf082364e238bd7a14`
- `emoji_u1f377.svg` — `8a3856588d347c0805f4c549bf526e12629c4c47f9bfc20cc4e9a98ce2e2d6ae`
- `emoji_u1f381.svg` — `f8df9f99dd7e8582de860c15f037a141f1b7f4c531e5f80f1624d5aa472ba38b`
- `emoji_u1f39e.svg` — `0f00abdaa6e0dcd843723220ed59ad0cf062a1a71e692ea167af5ebd6842536d`
- `emoji_u1f3a7.svg` — `9dd6e65d930cbea916662c0b876f80e4790e5fbd15d205487e79293046c2fa7a`
- `emoji_u1f3b0.svg` — `77a47dd523bb2fd04c47a5bad73d55ffec5a9e2c5dd14f7cf96fa234d63cb840`
- `emoji_u1f3b9.svg` — `f232cdf4a01744a4177f02d940e81572afec9d8afeb1108a868e4be7b5b7fe5b`
- `emoji_u1f3c9.svg` — `c7fd6def3c46f1e65965d9383cce17f92c36a3f71baaf952fed208918b448d6a`
- `emoji_u1f3d3.svg` — `869fec9adbb6509ed18129cbbd7871dfd58ac3790c2aabd0476805ec7dbd75c4`
- `emoji_u1f3de.svg` — `089a1527f476a23ecba055b59edbe4d0225c06d1c53dcc1fb6967006f3459c75`
- `emoji_u1f40c.svg` — `b71863805c88142f934acf559d083353bca70d82958532204c9e1b04e924ed07`
- `emoji_u1f41d.svg` — `74ee5e4a6515cf61de48b7c30baf381fd5be9cba2051b4cf27f63d0d714785fe`
- `emoji_u1f429.svg` — `ac0e7818ef7ce75e96844be263cc6d4eebd75bb333a55a2f0b5e3ceba3854b21`
- `emoji_u1f431.svg` — `fbb19611e927d40ff0188f5d4da8457e8d83faeb18a3adc66d91cb5ef17f2f1c`
- `emoji_u1f436.svg` — `0716519da2944f445ffe1936ed488dd51eb163e14071e21870f192badc87137c`
- `emoji_u1f438.svg` — `c1f8e79a9862f758a54c4697f4413b1dc66f88a7db5d0ced937f763e0f8b3880`
- `emoji_u1f44a.svg` — `5b8a6be4ec0edc112c334e9e3903e125cb0c134aa1b7ada0f501a45108b7c245`
- `emoji_u1f44d.svg` — `c30d8e01a118cb2dce565d9153cb885111fade63c8191770cce4ced236dfb98a`
- `emoji_u1f463.svg` — `f509512f3d16871ed799adf42aba9847b59b71917efb4e50198f0d4774a37261`
- `emoji_u1f480.svg` — `ad67a7edfb36d64d164231e7bb3a6c8a6a4b3596d2a0a7ab637b87a82fa40799`
- `emoji_u1f495.svg` — `f180286bcb4ce5cba8cb7c1981aa80d472befdb100886e8c44843c83f6c746de`
- `emoji_u1f49c.svg` — `50af2dffeb8c1805d6a735c11ab3918cedde60cd047c06d11c2a3eae80dfc543`
- `emoji_u1f4aa.svg` — `7dc3422399832437476f9ba9e0badbf63a8bf955694b5a568770ce95c97b7a25`
- `emoji_u1f4bf.svg` — `0029e72a7fcfc42e8b3ecf537a39762e2fb55810f18f28917d921540de35ac62`
- `emoji_u1f4e0.svg` — `1a12f5d5b00fc6de0abefaa0769fdcae35b5abc7ca1e071808f67883877e1511`
- `emoji_u1f4fa.svg` — `b3d570cf7e2c0aab4d9a8aaa3e9c1d2cf15ebfde2d9f61027351ec711949d054`
- `emoji_u1f52c.svg` — `48106fe19680cdfb18c7fadbec44a1033322a0ffa14954ea4e302ad6ea83403c`
- `emoji_u1f58d.svg` — `94c3865aaf21e184e5da767553e914dcdef2beedd563be8f2dc6ca9831e1429e`
- `emoji_u1f5e3.svg` — `e099f4e3cfc77542d09fc1da536500a340751b4995a3a93bca0ccc1250a51c41`
- `emoji_u1f600.svg` — `544b36625a90af0b952ead586044d76c00b47e112200533b9b5439c163152d66`
- `emoji_u1f602.svg` — `b553c8c7d447edbd684c436bdf49208ab142f3fc7004eb98fbe8ab6dc68451ab`
- `emoji_u1f604.svg` — `57f531a34e0c021cd6c989a2c68b15979d2a34b5bf3ae3fc0bd68b243824d5b2`
- `emoji_u1f609.svg` — `12f6e171841c75ee34110fd80e1c08d6bd6f29e510e0c26272cf013093bf4bbd`
- `emoji_u1f60d.svg` — `d621a55c839b758a62e2722564dab703f7ad4598466f52f62648ca70b7dfb541`
- `emoji_u1f60e.svg` — `98f1d7f1406ee3ab299a93586be1de0b0987bcbf946fabed082d96699e27e2a8`
- `emoji_u1f615.svg` — `1baf2f60426e8c7f8985cec4fe0fbd958d1be3b9965864ab974f84f5239f4f97`
- `emoji_u1f61c.svg` — `44523e0db4dae40b82b920d14f5d8f507402f719303e3cf88c0b3505926bf84e`
- `emoji_u1f624.svg` — `a311a2da5b0b8befc30799fadd470370a18082959551958ba27031c5496c82f7`
- `emoji_u1f62b.svg` — `ce8cfc544577406cb2fc4caa73240995d3a34c4bdd17f51cdbca9f476e035f79`
- `emoji_u1f631.svg` — `0cdebcbcba7edbc42abf9796db6a9968ca15e2a92b7ae1fa39622d07800a619d`
- `emoji_u1f641.svg` — `d0ed18994072e6caa1025429278322c0546f5d2560f63851a551f08cd133a3da`
- `emoji_u1f64c.svg` — `ec89c9a4ea2a348886d2ea4a4711d79526f792acb06ee71da6a590438ca1c897`
- `emoji_u1f680.svg` — `12fa559cc0d22b47060ae6cbaee1274cd9731f8665c3edc88f5ba12dcb7755cc`
- `emoji_u1f69c.svg` — `731e072e16794fd23e05d53a5efe623382ba29a120e6b0b1c7d1ac8a7f831446`
- `emoji_u1f6d1.svg` — `bafaadf1cba31516427c1e1ed96ec24801ca0d5d4c2ae37cd1d059504fe5d60b`
- `emoji_u1f6f8.svg` — `387a1e0eea71680a57302c27ba1e1116824be85829ab2b4d0105b318a851f9f9`
- `emoji_u1f912.svg` — `157cbeaa43685b9f47ae936db13380ad10e2f0132336c360f9c5aad7daa75ca2`
- `emoji_u1f921.svg` — `1cae785dddb0d1b76fce7995af359e91fbce0bd72f96b7f9571ab3b9aad60e9c`
- `emoji_u1f92a.svg` — `4112526c5f8deee023bdb41a361ede3017cbdb248ee590a8d7b48647b31bc74d`
- `emoji_u1f940.svg` — `89638b74692394791806cb23f16622a3f3a2b424158c33939631047265998fe8`
- `emoji_u1f94a.svg` — `82e587a1261015096431a0b9e28451604843d3111ce39fc06e623a64817f5656`
- `emoji_u1f952.svg` — `dc91a8e13ca0db62ea2142a9d49ca5fc25f3ea09efd5b4df83f9123c5d5f45b4`
- `emoji_u1f95b.svg` — `a2d3f2330aa2d12fbd293be1d9b41a15ae809548ddc4594d67ee4a723f5d76c2`
- `emoji_u1f963.svg` — `0f8207a75516055db51a64a27922709c92aca73832adc79ff05699897b50b827`
- `emoji_u1f96a.svg` — `6de1048f0f04b630118498e4c023445c0b64b4a7bce6bec4d010fc06d409d845`
- `emoji_u1f973.svg` — `4da128d998c66e5f14761c92fd9c61264fdcc0c6840edaf3436fdbd8aa47f5a2`
- `emoji_u1f980.svg` — `a1996ba97bfdb614fc21286112c06a92746f849ec403e238b440309b33832432`
- `emoji_u1f98a.svg` — `9e5321b6dc5e5e7fbcf21994e063f30d2770b6ec41b88ee4543eb84e90934bcd`
- `emoji_u1f98b.svg` — `03a81ca88bd120c65c3ceafd770c036fe046ddc8ba1a992b220bb2ea56c826d7`
- `emoji_u1f9a0.svg` — `f381487d04fb70dde94af053d1b368f003fec6108160280ef60cf026f5a6d877`
- `emoji_u1f9c0.svg` — `053351f4c3032e2369c6b818d60e4e8c90ee2e130374f66517fb249311c4427a`
- `emoji_u1f9c7.svg` — `7cb9bbadc2784d46782275d9776d69d6021c2263a1b371c99f37e1e964128091`
- `emoji_u1f9e6.svg` — `cfd8b86604a82eeb6b7dda9b62abb239756dbf2f923e51369425adde88e400ae`
- `emoji_u1f9f5.svg` — `c5ac348a4ddffda6643dbbeb93233469879af394a84b6df42b16432f3980e4ab`
- `emoji_u1fa75.svg` — `9ddb7ecd9788c1f3b050b6806e8d8ef292b5c200401c5845f10ea45fbfebc6c5`
- `emoji_u1fa82.svg` — `f298c8e6a55cc3c5b991f9a4e5aad9abeefc970388b4f6ebadad34c3c7705131`
- `emoji_u1fa95.svg` — `1afc8e0cb949287bbd59bf895b6315fddac1dbc9f80fd6cbf5d4db5b47004dd8`
- `emoji_u1faab.svg` — `94fc38d114180ca2b0a26dde6269818b3d13ad54b8d6cd142c16c13a6c6a068a`
- `emoji_u1fab8.svg` — `9fd6549a549a1df86f783937e2b96269d36f6b133b608dff9a3a0a0ca6bfa7c9`
- `emoji_u1fad1.svg` — `a8572782afea6d598f1c1d8f1de7c6ed2743afc0e991f94261ee675366de8cf4`
- `emoji_u1fad8.svg` — `8e4a33cbdd3b86164cf6c937e66883ca198f610a95643da244e989fbec311d88`
- `emoji_u1fae3.svg` — `8ecf171da6f36edb73c55fa192d2dae43aa021fe115146f37c22ad092dd2145e`
- `emoji_u231a.svg` — `708e415219f64c49b0496256785fb44f354dd4008b02f351b3846ae602ee4c06`
- `emoji_u260e.svg` — `a120b110f9a02295523339fe92600c828daf870450666bab17a70332186f7bcd`
- `emoji_u263a.svg` — `1b5f30aae3fe1bb90bf8abede4a16a729ab0247c405540aa494495aaf66b2034`
- `emoji_u264e.svg` — `9594dc70cca48bfc030d07785711726cebbe4c79c6e6d77f00a79538fe5d9e14`
- `emoji_u2665.svg` — `50f6f9b05fd129d5e2f15ad8ae1ad4d49727dd386591248380840b0283b027d6`
- `emoji_u26a0.svg` — `040e0a04356c12994f61a7011f47c7f278394f039feb01b5f3b2f82be3c7cc1f`
- `emoji_u26d3.svg` — `08d8e74f65794a789cbb9c3739893e0c267609701bfeb380cc861d4a07d481c7`
- `emoji_u270f.svg` — `5adac2395f2be13ba9bd93cf106597352668126d2b9ac0fa1a72f2365bdb2c60`
- `emoji_u2b50.svg` — `35ba477f2cd01990a2712384b2ad5c2f9b0ec1def9ad94aaec139ed27f5286cf`

### Kitchen pool (Google Emoji Kitchen artwork)

Source: the pinned local reference pack `static/vendor/google-emoji/emoji-assets.pack`, SHA-256 `42adf0a79e4012ae71be7f5b3c348b51cdbfddc254a02829547cb60a58a4074c`; the pack manifest pins Kitchen source commit `062ffca53643d36946336cdc2c7655e2576f0a42`. The 96 identifiers below are actual combinations decoded as lossless WebP from that pack, not Unicode stand-ins. The reference attribution identifies Google Emoji Kitchen and Xavier Salazar's `emoji-kitchen` combination catalogue; the source repositories did not provide a verified artwork redistribution license. This notice records attribution and does not assert one. The Noto Apache license does not apply to Kitchen files. No public redistribution claim is made. SHA-256 values:

- `k_1f004_1f0cf.webp` — `27a1a9a16d3e33c2fc795ff1c22ee86f5ab3bb71e3759e3c676705160d840512`
- `k_1f193_1f4ca.webp` — `cb26c38a41345520bf09589683d3f8b1213b183fb2aec56e5f06c983fdee6ff1`
- `k_1f198_1f440.webp` — `8ea21ca18df6cb17cef53dd182673259017d6fe92cd74251ec5c2eb3ee20244d`
- `k_1f304_1f3ce_fe0f.webp` — `f3d34f9e9d511472cad4c26f10961c8ac92f4a72c325acee114963220b0c22c6`
- `k_1f30a_1f6b2.webp` — `c35d578e11393dc88273c6c323e159a7213276d8d2aaa6f0eed4c678a0dd9c78`
- `k_1f31a_1f337.webp` — `5021dae6c2cdee634f8a5a7dddc30e35595bd8d20138a631c1033b9c684d1427`
- `k_1f31f_1f321_fe0f.webp` — `53781259c6893218732ccd70543c4853052fd68a14b2b2d38cfe894747ac9366`
- `k_1f31f_1f3a4.webp` — `e177d87881b36016e9f98b339ab2ba2f86c0e5ebea8870a7fe00e7af6053d3c4`
- `k_1f329_fe0f_1f947.webp` — `9226e0e4786e72875db2237bbcddfd12e8ded381a98d23e2ad36dbee5e106022`
- `k_1f32d_2764_fe0f_200d_1fa79.webp` — `307b7d92fc0f61b94e9090b6460a873cf598f7b6886ada4db4def26785bc4da1`
- `k_1f333_1f58d_fe0f.webp` — `e4268437f4883180c56b28a408994bd351aabba3a21ef5cd2b936702c15f9d7e`
- `k_1f338_1f339.webp` — `92c55be60f1aa1865508daa013b92379342ab7804a78d37bf598ce66da898626`
- `k_1f338_1f42f.webp` — `e1241b28b13ac56a8ad5938e46273e197d77b3d2843a04bee8c7c29e906546e3`
- `k_1f33c_1f430.webp` — `03194dd7247fbc18b08f1dd187b0ae5b7fbfc659cadb70650a091e38ef525203`
- `k_1f341_1fa70.webp` — `008d0a9b52d45ddf5f17d32ccd0e140ee690dd0c300f4e3bd07b9d496dd63d2b`
- `k_1f347_1f628.webp` — `f95b384fb8a6b56c8542f06abc43a49e9bacf333a5fc42df5ac3d3ae486ac36c`
- `k_1f34c_1f622.webp` — `0142d1a8c055486abb4334e166d1a8eaba65efa8cd685e9e505e9b38b332893c`
- `k_1f353_1f373.webp` — `149dccffffc6ad68f65f69cbccd24124f1fa39208530a719a3cc3425faa36b1f`
- `k_1f355_1f357.webp` — `0d7eb6561191b0941ac71c587eaed704fb451a39c561b753b916f2ae420ac4c8`
- `k_1f358_1f433.webp` — `b6047e0a8fd426b08077b779d21433b4841b7d9a0a317583172d2b051840893d`
- `k_1f35e_1f3a7.webp` — `0a93409e4627f6b11fb81bd578243a644df98476ef26c9d613e662d49673af16`
- `k_1f363_1f4c9.webp` — `c1ba2933ab0519ec6acce47ea300c53f456f8e6ef1f43150079ed749fb284c38`
- `k_1f368_1f642_200d_2194_fe0f.webp` — `89714a655ba02f7e682bbe33bdd8832e5922bf7b7339b7332d377428a42a86b5`
- `k_1f36e_1f636_200d_1f32b_fe0f.webp` — `56bbf91159198407ea5875b7f25e636c9af7254dcb55031707e0f69f5a6a5e71`
- `k_1f373_26ce.webp` — `2cea2ff3aad8ddc54409b783d093d9c59242a86c864526190e9254cce2b42107`
- `k_1f37d_fe0f_1f606.webp` — `66b3faf1d79bb2fb71571b0578e760d48babb51868ea940cc4f94d7ad691be55`
- `k_1f381_1fa70.webp` — `4c441cbfad9f11e8eef0936e4e28966880e5435b65cd62897d6879657ec6f757`
- `k_1f388_1f4f0.webp` — `957f82300b847147ccdd3fac655856a0856abd7dceb644775fd80cd1b57900b1`
- `k_1f39e_fe0f_1f4ab.webp` — `509ca95cb232874823a9acbaf781863d4018f3a90e5c928cd2841d34800967cc`
- `k_1f3a2_1f925.webp` — `634aa386b8b5add78116ed99ae39f43c2f813bf25078189370276f1b9d038064`
- `k_1f3a8_1f451.webp` — `2fc3ffb64e7279b2d94768cd10f7e0cb62c6279b3fb20e1459ef037639ff7749`
- `k_1f3ae_1f92a.webp` — `1db1700b38a0dca074f75f093878969ec2d87399c4cebc1a203cfc0e1812997e`
- `k_1f3b3_1f40d.webp` — `b1c0aa27beee4a2d773078adf7330e89c32ceb43eaff713167cb52c4a158e486`
- `k_1f3ba_1f42e.webp` — `7993e51a4326682f18c4fa0deb575a8624c4d3b84b0ebae21ef72a499fb76586`
- `k_1f3c6_1f508.webp` — `c1e550f66ac34731f3292238beb7dd56eb7968007dd8d3d2f233fa20ed0f77c0`
- `k_1f3cf_1f587_fe0f.webp` — `90b605a64187e1f06c31c21fe386e8596be61dc647120e8a2ebf0be18cc6c1e7`
- `k_1f3d5_fe0f_1f971.webp` — `4f09044f9d847a4ee273019e8b43d06c48e35c707241ff27e282feb22e72506e`
- `k_1f3e0_1f4e0.webp` — `ea5602ebd0ef852b15e4afcc9a920bb563ee9484bd83f395c4c557706e4749a9`
- `k_1f409_1f618.webp` — `af645dad3bae63de855437e1eb5b4444425a16ea669784f617f76efb02b7c267`
- `k_1f414_1f428.webp` — `29de71d88ffd4b206106a63cac64c9c91b23138067849d199aa78f67269a2dcf`
- `k_1f41f_1fada.webp` — `632f4b6e995fb264c8b2637829f02a456a403785414b1c04d931da5394ad9d3c`
- `k_1f42d_1f9a9.webp` — `9f434e1eb2b3734fd2595b822504708744bd489255d49dfedca52c90bc498823`
- `k_1f431_1f433.webp` — `d80bf1b9f8097ee0d966ee06bad37b19cd6f23bc31e3f27b557e0c649bcb2583`
- `k_1f435_1f4a1.webp` — `a49478e61449be625e50f023ca97f1b2770ebfc3988e4eab872ce1ea4922f888`
- `k_1f436_1f437.webp` — `4bb8dfa586d72e4939b22b6341250a644edc0e850d7a81c23cb90519dfe07404`
- `k_1f43c_1fab3.webp` — `5d47056b672d1eebba778f7f113bc92c5439a5b19ae300bd46194b9fceea2584`
- `k_1f44d_1f451.webp` — `b58d62753c8fce8fa5855be286b4bef04fdd1da315c10b8b7a97c212516a904a`
- `k_1f44d_2604_fe0f.webp` — `0934b7fa6e0f9e875d09a21a393281a99557600cd093771048f3b288d44e78a2`
- `k_1f460_1f4a5.webp` — `7551cc18463d12d75c3c80967eb3c905e62c2cd3a5db4db443269fd41410bfb4`
- `k_1f47d_1f497.webp` — `f80ede2b0789115170265d91539cf8080326cf59b02992ca56de4a17d4ad1a8e`
- `k_1f48c_1f680.webp` — `527776ce63e84474df99b49c6ad61f7520eb3279101afe84b640a6947d043611`
- `k_1f494_1f636.webp` — `7179a30f302cd7f2fd31a6d956f2eab9ace024ee44225a80f80d88cbaf721865`
- `k_1f498_1fa75.webp` — `bc3887bd0b29636b03fe8c989e35233dd2d616812ad9373ad5495f1c6a497dd7`
- `k_1f49c_1f49d.webp` — `c8915e74e5abefc2a04530bb9399e8eddcf39a39a312e1d61c137963807be532`
- `k_1f49e_1f9c7.webp` — `1c87f713e89008c2277228a0ba3958d1e604957377a9d5cf2d4637af98500337`
- `k_1f4aa_26f0_fe0f.webp` — `ab5e9b349caf9886fa5053e06e3b8c87166795aad5264bc61b11d262b4dd4c45`
- `k_1f4b8_1f9a0.webp` — `907f3a98b88d4b20e1169f53d17f452424c77308636bad0535044f609b8d27f3`
- `k_1f4c9_1f9e6.webp` — `c247d9f3a66f74124350c25fe304f78a7071cee649d2240ed553b4cf77a13fc8`
- `k_1f4e3_1f6cd_fe0f.webp` — `e13c08348ae84f7b56f8607d9b2464f25945780efc100a98d72c6a80f4296aac`
- `k_1f4f7_1f9f3.webp` — `8a5212344127c318ed89171216a8be63a095ee10b1b1a3421de848f9b7fca2d4`
- `k_1f514_1f602.webp` — `745d6b48a1a19066ea128a1a3cab4b99d31fd7637d70eaa26a9ad9702f6d72f0`
- `k_1f573_fe0f_1f916.webp` — `0cb52befa9fea7cb1da507f1d9420f846005b68d617e3f7baaef2485b8bf5897`
- `k_1f5bc_fe0f_1f911.webp` — `bbc05c028347e3f2518869abc4e30b3f496938af49a10697c56098116fe622ab`
- `k_1f5f3_fe0f_1f916.webp` — `86667c03c083a03f847dc54baf5dcb3fd0dd067e771fd3a9ceb56b8c6a04a153`
- `k_1f600_1f601.webp` — `28917ca1f8bca2f911c1922c4e5391904e117f351bc17f43350b8964f93d5005`
- `k_1f602_1f603.webp` — `7478aca5582615a75ed9f4a24d423f80c84635fbed9b8cc53ef6f28251b16bc7`
- `k_1f603_1f94e.webp` — `60cc39d7fdb8447df0eefe41ece0778c78eecd091c64db40b9d6b71e6e356205`
- `k_1f608_1fa84.webp` — `e89a2316068d531f5b8ab9f75d830972cb051dfb1f03d46bc989b70c9b66b361`
- `k_1f60d_1f60e.webp` — `d5ac9f6b4b7db268da6d41c9640ecd73b9be81fd336ded279a3161ac28fe56f2`
- `k_1f60e_1f61f.webp` — `e41cb68ae21cb313afd84fbbc55a5e86861adaf1b419cd156037992b662f3774`
- `k_1f613_1f9a8.webp` — `3099269a074b63abc61c557feae803224730a015a136e5d497f7c228e284b1ac`
- `k_1f619_1f633.webp` — `16fbb0e954b25c964893a2254ff82c9e3f593a432b9a6e09b9ff726b2050f547`
- `k_1f61e_1fad7.webp` — `ee5df8ccf198282b1dabef74fb7b1e8ce03e204ace76894b54dcb3fb415ee33f`
- `k_1f624_1f9c4.webp` — `9109797a3df7307f0c3649f3eb50c1145184222ca4bf1e69ccc144dc8c6e7f0d`
- `k_1f62a_1f975.webp` — `095b38bad86af87d0dc82a7e849688dad54120f6a447790552bd43f568041d95`
- `k_1f62f_1f97a.webp` — `49caaea0cf30a91b2eb586a179010a60c81a5aa0530e879d237ab6b0086d8c61`
- `k_1f635_1f9e9.webp` — `147651f84dd74d38ccf5991673fcd3c283cbcbe986afba0c25a9cb6189bc8186`
- `k_1f642_200d_2195_fe0f_2651.webp` — `e9cb928b7ff303f3ed78ca824b4453276e2294573ef037dfc7ce25bf66a79a16`
- `k_1f680_1f69a.webp` — `4b2ddfefe2832df04fa7bface0098d42484fcce6a246a0b57ae0bca9d7addea0`
- `k_1f682_1f974.webp` — `8957171ac7c6a3865a7a09c2925d4505396d80fbd82c597e0da5d4148d2989c9`
- `k_1f6b2_1f96d.webp` — `bbcff69e104727525a2add814cb39b8801116cf9e06bc12e2b153674fe0b48ed`
- `k_1f6f6_264b.webp` — `74277c29e48900f0ac9dada075bd0ad7be6b8310468665c92cd84119fb71a331`
- `k_1f913_1f98a.webp` — `d4bf7abfe9ca5ca7aaa5a704ac493909f18d19408ce2927eba78cc2c1ac676cf`
- `k_1f922_1fae0.webp` — `2d7e750b6661afc58475a67a48c598d8252a58d648d963e8d061a2230d8b7748`
- `k_1f92b_1f997.webp` — `841e03080ee21809bf415263af14332831efd795625e8849968464e80b08193d`
- `k_1f945_1fa75.webp` — `170bb895ac4159467af275080a9bc9bf24b1c26e179683f40ad2549b3d7afa8d`
- `k_1f952_1fae6.webp` — `ea196cca91470ea720146863dc743eb8050a9f16390d75469880eef18fd474fb`
- `k_1f968_1faa4.webp` — `55e8211cde0f170b771bc41946a6e2fc62ffa5adf0bcdb5e8cdf9bf0c9a540e2`
- `k_1f976_1f9e9.webp` — `39c1d06bc6fb2c6eb2bb94af5596032ac469b572f3539bfb227082a8255344d8`
- `k_1f98b_1f98c.webp` — `59f1814e90cbcc5add0f3330adaf8ef8bb3561cb10d42700b26faf126dec821a`
- `k_1f98b_26d3_fe0f.webp` — `4fc8037ddc942d6dd28b2129f11be9c366c46d71148fff275f5acc89ab3d978f`
- `k_1f9c7_1fa84.webp` — `ec841885870d801cdaf6a38263684cdc708e18a8699297bd8a45cd6ba94ffb97`
- `k_1f9ff_1fab3.webp` — `e00c2552d97b8c0551be9a8d789b480693e5f0a2f65978c3e1e4c9afb0af6bbe`
- `k_1faab_263a_fe0f.webp` — `6412836ba8a4cb433418bcc6fd7ae57cadb3f30c1470038a6e510a6ff99ee7ea`
- `k_1fae6_26c5.webp` — `cf264d8b2ce8b73c8ef41a8777828883bc7861c2cfbd851191ccd0932d0b6ade`
- `k_2b50_ae_fe0f.webp` — `4b508664f73b71d1909e2e234f49faf45926083fa9f2372bc44fca6c89436ae1`


## Clanker Starfield and background defaults

Starfield rendering in `graphics/starfield.js` and the control definitions in
`../background-controls.js` are adapted from Open Clank revision `fdf655e40`,
`clank-code/static/js/graphics/starfield.js` and
`clank-code/static/js/graphics/backgrounds/clanker-starfield.js`. The port uses
Gribble’s scene clock, pause handling and sprite lifecycle. These portions
retain the Open Clank license in [LICENSE.open-clank](LICENSE.open-clank).
The default overrides contain background control values from the supplied
theme. Profile-specific metadata is excluded.

The randomness refresh follows Open Clank's working tree at fdf655e40
(including local edits under clank-code/static/js/graphics). Shared entropy,
shuffled emoji pools, drift previews, rain glyph sampling, scanner contacts,
weave paths and star placement are adapted for Gribble's offline assets.
Gribble uses numeric slots in its local Kitchen pack and keeps the desktop
window's own seed across tab switches.
