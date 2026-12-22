/*
 * Derived control metadata from Open Clank `static/js/theme.js`
 * (AGPL-3.0-or-later), reference commit range e1ddee317..HEAD of the
 * 2026-10-29 import. Reference source commit for the incorporated base:
 * e1ddee317b67d85306cbf5b09e5042501311f49e.
 * The local normalization helpers are a Ladybird implementation; the registry
 * metadata retains the referenced source provenance and license.
 *
 * Registry delta from the incorporated base (see ../newtab/PROVENANCE.md):
 *  - NEW clanker-routefield controls: gridDensity, activity, speed,
 *    trackBrightness.
 *  - clanker-kene-weave NEW: weaveIntensity, snakeIntensity, pulseWeave,
 *    pulseSnakes, pulseVariation, pulseSpeed; snakeCount max 64 -> 128.
 *  - NEW pattern clanker-signal-weave (hybrid kene mount) + gridResolution,
 *    signalActivity.
 *  - code-rain REMOVED controls: splashRainBounceSides, splashBounce,
 *    splashGravity, splashCollisionForce.
 *  - NEW clanker-lcars registry (visualMode select, shared sweep keys visible
 *    in both visual modes, statusSweepSpeed hidden/dead).
 *  - NEW shared `speedGain` multiplier on every animated pattern (our ask).
 */

const SPEED_GAIN_CONTROL = Object.freeze({
    "key": "speedGain",
    "label": "Speed",
    "min": 0,
    "max": 200,
    "step": 5,
    "default": 100,
    "unit": "%"
});

function withSpeedGain(definitions) {
    return [SPEED_GAIN_CONTROL, ...definitions];
}

const ADVANCED_SETTINGS = Object.freeze({
    "key": "advancedSettings",
    "label": "Advanced settings",
    "type": "toggle",
    "default": false
});

function withAdvancedSettings(definitions) {
    return [ADVANCED_SETTINGS, ...definitions.map(definition => ({ ...definition, "advanced": true }))];
}

function range(key, label, min, max, step, defaultValue, extra = {}) {
    return { key, label, min, max, step, default: defaultValue, ...extra };
}

function toggle(key, label, defaultValue, extra = {}) {
    return { key, label, type: "toggle", default: defaultValue, ...extra };
}

function select(key, label, defaultValue, options, extra = {}) {
    return { key, label, type: "select", default: defaultValue, options, ...extra };
}

const KENE_CONTROLS = [
    toggle("pulseWeave", "Pulse background", false),
    toggle("pulseSnakes", "Pulse snakes", false),
    range("pulseVariation", "Pulse variation", 0, 100, 1, 30, { unit: "%" }),
    range("pulseSpeed", "Pulse speed", 10, 400, 5, 100, { unit: "%" }),
    range("weaveIntensity", "Background intensity", 0, 100, 1, 100, { unit: "%" }),
    range("snakeIntensity", "Snake intensity", 0, 100, 1, 100, { unit: "%" }),
    range("snakeCount", "Number of snakes", 1, 128, 1, 7, { advanced: true }),
    range("snakeSpeed", "Snake speed", 25, 500, 5, 100, { unit: "%", advanced: true }),
    toggle("snakeSpeedVariationToggle", "Vary speed per snake", false, { advanced: true }),
    range("snakeSpeedVariation", "Speed variation amount", 0, 100, 5, 30, {
        unit: "%", advanced: true,
        showWhen: { key: "snakeSpeedVariationToggle", value: true }
    }),
    toggle("snakePaintTrail", "Paint trail on grid", false, { advanced: true }),
    range("snakeLengthVariation", "Snake length variation", 0, 100, 5, 0, { unit: "%", advanced: true }),
    range("snakeLifetimeVariation", "Snake lifetime variation", 0, 100, 5, 0, { unit: "%", advanced: true }),
    toggle("shorterLastLonger", "Shorter snakes last longer", false, { advanced: true }),
    range("shorterLifetimeScale", "Short snake lifetime scale", 0, 200, 5, 100, {
        unit: "%", advanced: true,
        showWhen: { key: "shorterLastLonger", value: true }
    }),
    toggle("longerDisappearSooner", "Longer snakes disappear sooner", false, { advanced: true }),
    range("longerLifetimeScale", "Long snake lifetime scale", 0, 200, 5, 100, {
        unit: "%", advanced: true,
        showWhen: { key: "longerDisappearSooner", value: true }
    }),
];

// Upstream registers the signal-weave variant with every kene control marked
// advanced (the advancedSettings toggle itself stays top-level) plus its two
// hybrid-specific knobs.
const SIGNAL_WEAVE_CONTROLS = [
    ...KENE_CONTROLS.map(definition => ({ ...definition, advanced: true })),
    range("gridResolution", "Grid resolution", 60, 180, 10, 100, { unit: "%", advanced: true }),
    range("signalActivity", "Signal traffic", 0, 100, 5, 50, { unit: "%", advanced: true }),
];

const LCARS_SCANNER_CONTROL_DEFS = [
    range("mode", "Scanner mode", 0, 3, 1, 0, { labels: { 0: "Science", 1: "Navigation", 2: "Engineering", 3: "Tactical" } }),
    range("sweepStyle", "Sweep style", 0, 3, 1, 0, { labels: { 0: "Linear", 1: "Return", 2: "Dual", 3: "Sector" } }),
    range("scanSpeed", "Scan speed", 0, 300, 5, 100, { unit: "%" }),
    range("beamWidth", "Beam width", 5, 80, 1, 20, { unit: "%" }),
    range("scanRange", "Scan range", 20, 100, 1, 80, { unit: "%" }),
    range("sensitivity", "Sensitivity", 0, 100, 1, 65, { unit: "%" }),
    range("contactDensity", "Contact density", 0, 48, 1, 14),
    range("persistence", "Contact persistence", 1, 15, 1, 5, { unit: " s" }),
    range("contactSize", "Contact size", 50, 200, 1, 100, { unit: "%" }),
    range("sweepBrightness", "Sweep brightness", 0, 100, 1, 45, { unit: "%" }),
    range("gridDetail", "Grid detail", 0, 100, 1, 35, { unit: "%" }),
    range("scannerHeight", "Scanner strip height", 10, 40, 1, 22, { unit: "%" }),
    toggle("showReadouts", "Show readouts", true),
    toggle("showTrails", "Show trails", true),
    range("anomalyChance", "Anomaly chance", 0, 30, 1, 5, { unit: "%" }),
];

// These drive the composition immediately and stay visible without the
// advanced gate. The shared sweep keys are visible in BOTH visual modes so the
// Status Sweep mode can drive them too (upstream `_LCARS_SHARED_SWEEP_KEYS`).
const LCARS_IMMEDIATE_CONTROL_KEYS = new Set(["mode", "sweepStyle", "scanSpeed"]);
const LCARS_SHARED_SWEEP_KEYS = new Set([
    "mode", "sweepStyle", "scanSpeed", "beamWidth", "scanRange", "sweepBrightness", "gridDetail",
]);

const LCARS_CONTROLS = [
    select("visualMode", "Mode", "classic", [
        { value: "classic", label: "Classic" },
        { value: "status-sweep", label: "Status Sweep" },
    ]),
    toggle("advancedSettings", "Advanced settings", false),
    ...LCARS_SCANNER_CONTROL_DEFS.map(definition => ({
        ...definition,
        advanced: !LCARS_IMMEDIATE_CONTROL_KEYS.has(definition.key),
        // Shared sweep keys stay visible in both visual modes; every other
        // scanner control belongs to the classic composition only.
        ...(LCARS_SHARED_SWEEP_KEYS.has(definition.key) ? {} : {
            showWhen: { key: "visualMode", value: "classic" }
        }),
    })),
    // Dead upstream key: retained in the registry and in the themeDefaults
    // snapshot so older stored values round-trip, but never shown (`__legacy__`
    // is not a selectable visualMode). See PROVENANCE.md.
    range("statusSweepSpeed", "Sweep speed", 25, 400, 5, 100, {
        unit: "%", advanced: true,
        showWhen: { key: "visualMode", value: "__legacy__" }
    }),
    select("statusSweepDirection", "Sweep direction", "ltr", [
        { value: "ltr", label: "Left to right" },
        { value: "rtl", label: "Right to left" },
    ], {
        advanced: true,
        showWhen: { key: "visualMode", value: "status-sweep" }
    }),
];

const DRIFT_CONTROLS = [
    range("driftSpeed", "Drift speed", 25, 500, 5, 100, { unit: "%" }),
    range("driftSpeedVariation", "Drift speed variation", 0, 100, 1, 20, { unit: "%" }),
    range("gemSizeVariation", "Size variation", 0, 999, 1, 100, { unit: "%", hidden: true }),
    // Our deliberate extension over upstream `gemSizeVariation` (see
    // PROVENANCE.md): explicit lower/upper particle size bounds replace the
    // legacy symmetric spread so a saved floor/ceiling survives re-normalizing.
    range("gemSizeFloor", "Minimum particle size", 0, 1000, 1, 0, { unit: "%" }),
    range("gemSizeCeiling", "Maximum particle size", 0, 1000, 1, 200, { unit: "%" }),
    range("intensityVariation", "Intensity variation", 0, 999, 1, 100, { unit: "%" }),
    range("middleIntensity", "Middle intensity", 0, 200, 1, 100, { unit: "%" }),
    range("totalQuantity", "Total quantity", 0, 250, 5, 100, { unit: "%" }),
    range("glowLikelihood", "Glow likelihood", 0, 100, 1, 11, { unit: "%" }),
    range("rotationLikelihood", "Rotation likelihood", 0, 100, 1, 35, { unit: "%" }),
    range("rotationSpeed", "Rotation speed", 0, 500, 5, 100, { unit: "%" }),
    range("rotationSpeedVariation", "Rotation speed variation", 0, 100, 1, 30, { unit: "%" }),
];

const EMOJI_POOL_CONTROLS = [
    toggle("useOneEmojiPool", "Use one emoji pool", true),
    range("emojiKitchenLikelihood", "Emoji Kitchen likelihood", 0, 100, 1, 50, {
        unit: "%",
        showWhen: { key: "useOneEmojiPool", value: false }
    }),
];

const CODE_RAIN_CONTROLS = [
    range("splashQuantity", "Quantity", 0.3, 4, 0.1, 4, { unit: "x" }),
    range("splashRainSpeed", "Rain speed", 0.1, 4, 0.01, 0.33, { unit: "x" }),
    range("splashRainFlicker", "Flicker", 0, 1, 0.01, 0.27),
    range("splashRainSpread", "Spread", 0, 4, 0.05, 1, { unit: "x" }),
    toggle("splashRainDown", "Rain downward", true),
    range("splashRainReverseChance", "Reverse chance", 0, 100, 0.1, 0, { unit: "%" }),
    toggle("splashRainWaves", "Spawn in waves", false),
    range("splashCharVariety", "Character variety", 0.05, 1, 0.05, 1),
    range("splashMinOpacity", "Minimum opacity", 0.02, 1, 0.02, 0.2),
    range("splashMaxOpacity", "Maximum opacity", 0.02, 1, 0.02, 1),
    range("splashSizeVariance", "Size variance", 0, 1.4, 0.05, 0.45),
    // Upstream note (S24): full-palette rain stays on; this control only adds
    // extra variation on top of the palette.
    toggle("splashColorVarianceEnabled", "Extra palette variation", false),
    range("splashColorVariance", "Extra palette variation amount", 0, 1, 0.05, 0.32),
    // Upstream note (S24): separate rare-effect toggle, default ON, sampled
    // once per spawn at 1/10,000 — never the coarse reverse-chance slider.
    toggle("splashRareUpward", "Rare upward drop (1 in 10,000)", true),
    // REMOVED relative to the incorporated base (and to upstream HEAD):
    // splashRainBounceSides, splashBounce, splashGravity, splashCollisionForce.
    // The junction-rain core now travels at constant speed per paint, so the
    // bounce/gravity/collision model is gone.
];

const starfieldPerspective = { key: "projection", value: "perspective" };
const starfieldSymmetryVisible = read => read("projection") === "perspective" && read("symmetry") !== "none";
const starfieldCenterVisible = read => read("projection") === "perspective" || read("center") !== "stars" || read("tunnelBackground") !== "none";

const STARFIELD_CONTROLS = [
    { key: 'projection', label: 'Projection', type: 'select', default: 'parallel',
      options: [{ value: 'perspective', label: 'Perspective' }, { value: 'parallel', label: 'Parallel streaks' }] },
    { key: 'direction', label: 'Travel direction', type: 'select', default: 'inward',
      options: [{ value: 'outward', label: 'Outward' }, { value: 'inward', label: 'Inward' }] },
    { key: 'flightTilt', label: 'Toward or away', min: -90, max: 90, step: 1, default: 90, unit: '°', snap: true, numericInput: true,
      help: '0° travels across the screen. Positive angles come toward you. Negative angles move away.',
      showWhen: { key: 'projection', value: 'parallel' } },
    { key: 'heading', label: 'Direction around screen', min: 0, max: 359, step: 1, default: 0, unit: '°', snap: true, numericInput: true, wrap: 360,
      help: 'Turn the field around the center. This also steers when looking straight ahead or back.',
      showWhen: { key: 'projection', value: 'parallel' } },
    { key: 'speed', label: 'Speed', min: 0, max: 3, step: 0.05, default: 1, unit: "x" },
    { key: 'colorMode', label: 'Trail colors', type: 'select', default: 'theme',
      options: [{ value: 'theme', label: 'Theme colors' }, { value: 'white', label: 'White only' }] },
    { key: 'headStyle', label: 'Star heads', type: 'select', default: 'point',
      options: [{ value: 'point', label: 'Point' }, { value: 'emoji', label: 'Emoji' }, { value: 'ascii', label: 'ASCII' }] },
    { key: 'whiteTips', label: 'White tips', type: 'toggle', default: true },
    { key: 'center', label: 'Center effect', type: 'select', default: 'stars',
      options: [{ value: 'stars', label: 'Starfield' }, { value: 'light', label: 'Central light' }, { value: 'hole', label: 'Black hole' }] },
    { key: 'tunnelBackground', label: 'Tunnel background', type: 'select', default: 'none',
      options: [{ value: 'none', label: 'None' }, { value: 'rings', label: 'Rings' }, { value: 'grid', label: 'Tunnel grid' }] },
    { key: 'thickness', label: 'Streak thickness', min: 0.25, max: 3, step: 0.05, default: 1.05, unit: "x" },
    { key: 'trailLength', label: 'Trail length', min: 0.1, max: 5, step: 0.05, default: 1, unit: "x" },
    { key: 'twist', label: 'Twist', min: -1, max: 1, step: 0.02, default: 0.12, showWhen: starfieldPerspective },
    { key: 'noise', label: 'Perlin noise', min: 0, max: 1, step: 0.02, default: 0, showWhen: starfieldPerspective },
    { key: 'symmetry', label: 'Symmetry', type: 'select', default: 'none', showWhen: starfieldPerspective,
      options: [{ value: 'none', label: 'None' }, { value: 'radial', label: 'Radial' }, { value: 'kaleidoscope', label: 'Kaleidoscope' }] },
    { key: 'orientation', label: 'Symmetry angle', min: -180, max: 180, step: 15, default: 0, unit: '°', snap: true, visibleWhen: starfieldSymmetryVisible },
    { ...ADVANCED_SETTINGS, default: true },
    { key: 'density', label: 'Star density', min: 0.1, max: 6, step: 0.05, default: 2, unit: "x", advanced: true },
    { key: 'folds', label: 'Sectors', min: 2, max: 12, step: 1, default: 10, advanced: true, visibleWhen: starfieldSymmetryVisible },
    { key: 'radialSpread', label: 'Radial spread', min: 0.25, max: 2, step: 0.05, default: 1, unit: "x", advanced: true, showWhen: starfieldPerspective },
    { key: 'centerX', label: 'Center X', min: 0.05, max: 0.95, step: 0.05, default: 0.5, displayBase: 1, unit: "%", advanced: true, visibleWhen: starfieldCenterVisible },
    { key: 'centerY', label: 'Center Y', min: 0.05, max: 0.95, step: 0.05, default: 0.5, displayBase: 1, unit: "%", advanced: true, visibleWhen: starfieldCenterVisible },
    { key: 'animateTwist', label: 'Animate twist', type: 'toggle', default: false, advanced: true, showWhen: starfieldPerspective },
    { key: 'animateNoise', label: 'Animate noise', type: 'toggle', default: false, advanced: true, showWhen: starfieldPerspective },
    { key: 'animateSymmetry', label: 'Animate symmetry', type: 'toggle', default: true, advanced: true, visibleWhen: starfieldSymmetryVisible },
];

// Sanitized background controls from the live Open Clank theme.
const EFFECT_DEFAULT_OVERRIDES = {
    "clanker-routefield": {
        "activity": 100,
        "gridDensity": 100,
        "speed": 100,
        "trackBrightness": 100
    },
    "clanker-kene-weave": {
        "advancedSettings": true,
        "longerDisappearSooner": true,
        "longerLifetimeScale": 65,
        "pulseSnakes": false,
        "pulseSpeed": 85,
        "pulseVariation": 83,
        "pulseWeave": true,
        "shorterLastLonger": true,
        "shorterLifetimeScale": 135,
        "snakeCount": 8,
        "snakeIntensity": 54,
        "snakeLengthVariation": 0,
        "snakeLifetimeVariation": 0,
        "snakePaintTrail": true,
        "snakeSpeed": 100,
        "snakeSpeedVariation": 30,
        "snakeSpeedVariationToggle": true,
        "weaveIntensity": 13
    },
    "clanker-signal-weave": {
        "advancedSettings": true,
        "gridResolution": 100,
        "longerDisappearSooner": false,
        "longerLifetimeScale": 100,
        "pulseSnakes": false,
        "pulseSpeed": 100,
        "pulseVariation": 30,
        "pulseWeave": true,
        "shorterLastLonger": false,
        "shorterLifetimeScale": 100,
        "signalActivity": 100,
        "snakeCount": 7,
        "snakeIntensity": 100,
        "snakeLengthVariation": 0,
        "snakeLifetimeVariation": 0,
        "snakePaintTrail": false,
        "snakeSpeed": 100,
        "snakeSpeedVariation": 30,
        "snakeSpeedVariationToggle": false,
        "weaveIntensity": 56
    },
    "clanker-lcars": {
        "advancedSettings": false,
        "anomalyChance": 5,
        "beamWidth": 20,
        "contactDensity": 14,
        "contactSize": 100,
        "gridDetail": 35,
        "mode": 0,
        "persistence": 5,
        "scanRange": 80,
        "scanSpeed": 100,
        "scannerHeight": 22,
        "sensitivity": 65,
        "showReadouts": true,
        "showTrails": true,
        "statusSweepDirection": "ltr",
        "statusSweepSpeed": 100,
        "sweepBrightness": 45,
        "sweepStyle": 0,
        "visualMode": "classic"
    },
    "clanker-gem-drift": {
        "advancedSettings": false,
        "driftSpeed": 100,
        "driftSpeedVariation": 20,
        "gemSizeVariation": 100,
        "glowLikelihood": 11,
        "intensityVariation": 100,
        "middleIntensity": 100,
        "rotationLikelihood": 35,
        "rotationSpeed": 100,
        "rotationSpeedVariation": 30,
        "totalQuantity": 100
    },
    "clanker-emoji-drift": {
        "advancedSettings": true,
        "driftSpeed": 5,
        "driftSpeedVariation": 12,
        "emojiKitchenLikelihood": 50,
        "gemSizeVariation": 100,
        "glowLikelihood": 6,
        "intensityVariation": 0,
        "middleIntensity": 200,
        "rotationLikelihood": 71,
        "rotationSpeed": 5,
        "rotationSpeedVariation": 18,
        "totalQuantity": 115,
        "useOneEmojiPool": true
    },
    "clanker-matrix-rain": {
        "advancedSettings": true,
        "emojiKitchenLikelihood": 50,
        "splashCharVariety": 1,
        "splashColorVariance": 0.32,
        "splashColorVarianceEnabled": false,
        "splashEmojiMix": false,
        "splashEmojiRarity": 10000000,
        "splashMaxOpacity": 1,
        "splashMinOpacity": 0.2,
        "splashQuantity": 4,
        "splashRainDown": true,
        "splashRainFlicker": 0.27,
        "splashRainReverseChance": 0,
        "splashRainSpeed": 1.6,
        "splashRainSpread": 1,
        "splashRainWaves": false,
        "splashRareUpward": true,
        "splashSizeVariance": 0.45,
        "useOneEmojiPool": true
    },
    "clanker-emoji-rain": {
        "advancedSettings": false,
        "emojiKitchenLikelihood": 50,
        "splashCharVariety": 1,
        "splashColorVariance": 0.32,
        "splashColorVarianceEnabled": false,
        "splashMaxOpacity": 1,
        "splashMinOpacity": 0.2,
        "splashQuantity": 4,
        "splashRainDown": true,
        "splashRainFlicker": 0.27,
        "splashRainReverseChance": 0,
        "splashRainSpeed": 1.6,
        "splashRainSpread": 1,
        "splashRainWaves": false,
        "splashRareUpward": true,
        "splashSizeVariance": 0.45,
        "useOneEmojiPool": true
    },
    "clanker-starfield": {
        "advancedSettings": true,
        "animateNoise": false,
        "animateSymmetry": true,
        "animateTwist": false,
        "center": "stars",
        "density": 2,
        "direction": "inward",
        "flightTilt": 90,
        "folds": 10,
        "heading": 0,
        "noise": 0,
        "projection": "parallel",
        "symmetry": "none",
        "thickness": 1.05,
        "tunnelBackground": "none"
    }
};

const BACKGROUND_CONTROL_DEFINITIONS = {
    "clanker-routefield": withSpeedGain([
        range("gridDensity", "Grid density", 50, 200, 5, 100, { unit: "%" }),
        range("activity", "Signal activity", 0, 200, 5, 100, { unit: "%" }),
        range("speed", "Signal speed", 0, 250, 5, 100, { unit: "%" }),
        range("trackBrightness", "Track brightness", 0, 100, 5, 100, { unit: "%" }),
    ]),
    "clanker-kene-weave": withSpeedGain([
        ADVANCED_SETTINGS,
        ...KENE_CONTROLS,
    ]),
    "clanker-signal-weave": withSpeedGain([
        ADVANCED_SETTINGS,
        ...SIGNAL_WEAVE_CONTROLS,
    ]),
    "clanker-lcars": withSpeedGain(LCARS_CONTROLS),
    "clanker-gem-drift": withSpeedGain(withAdvancedSettings(DRIFT_CONTROLS)),
    "clanker-emoji-drift": withSpeedGain(withAdvancedSettings([
        // Upstream narrows the emoji-drift driftSpeed range to 0..200.
        ...DRIFT_CONTROLS.map(definition => definition.key === "driftSpeed"
            ? { ...definition, min: 0, max: 200 } : definition),
        ...EMOJI_POOL_CONTROLS,
    ])),
    "clanker-matrix-rain": withSpeedGain([
        ADVANCED_SETTINGS,
        ...[
            ...CODE_RAIN_CONTROLS,
            toggle("splashEmojiMix", "Rare emoji mix", false),
            range("splashEmojiRarity", "Emoji rarity (1 in)", 1, 10000000, 1, 10000000, {
                showWhen: { key: "splashEmojiMix", value: true }
            }),
            ...EMOJI_POOL_CONTROLS,
        ].map(definition => ({ ...definition, advanced: true })),
    ]),
    "clanker-emoji-rain": withSpeedGain(withAdvancedSettings([
        ...CODE_RAIN_CONTROLS,
        ...EMOJI_POOL_CONTROLS,
    ])),
    // The classic built-ins animate too, so the shared speed multiplier is
    // registered for them as well. They have no other controls.
    "clanker-starfield": STARFIELD_CONTROLS,
    "clanker-blueprint": withSpeedGain([]),
    "synapse": withSpeedGain([]),
    "rain": withSpeedGain([]),
    "constellations": withSpeedGain([]),
    "perlin-flow": withSpeedGain([]),
    "petals": withSpeedGain([]),
    "sparkles": withSpeedGain([]),
    "embers": withSpeedGain([]),
};

for (const [pattern, definitions] of Object.entries(BACKGROUND_CONTROL_DEFINITIONS)) {
    const overrides = EFFECT_DEFAULT_OVERRIDES[pattern] ?? {};
    BACKGROUND_CONTROL_DEFINITIONS[pattern] = Object.freeze(definitions.map(definition => {
        const value = Object.hasOwn(overrides, definition.key)
            ? normalizeValue(definition, overrides[definition.key])
            : undefined;
        return Object.freeze({ ...definition, default: value ?? definition.default });
    }));
}

export const BACKGROUND_EFFECT_CONTROLS = Object.freeze(BACKGROUND_CONTROL_DEFINITIONS);

export function isRecord(value)
{
    return value !== null && typeof value === "object" && !Array.isArray(value);
}

function normalizeValue(definition, value)
{
    if (definition.type === "toggle")
        return typeof value === "boolean" ? value : undefined;
    if (definition.type === "select") {
        const choices = Array.isArray(definition.options)
            ? definition.options.map(option => String(option.value))
            : [];
        const fallback = String(definition.default ?? choices[0] ?? "");
        const candidate = String(value ?? fallback);
        return choices.includes(candidate) ? candidate : undefined;
    }
    if (typeof value !== "number" || !Number.isFinite(value))
        return undefined;

    // `step` is presentation metadata for the editor, not a persistence rule.
    // Preserve valid off-step values such as splashColorVariance=0.32.
    return Math.max(definition.min, Math.min(definition.max, value));
}

export function normalizeBackgroundControls(raw)
{
    if (!isRecord(raw))
        return {};

    const normalized = {};
    for (const [pattern, definitions] of Object.entries(BACKGROUND_EFFECT_CONTROLS)) {
        if (!Object.hasOwn(raw, pattern) || !isRecord(raw[pattern]))
            continue;
        const input = raw[pattern];
        const values = {};
        for (const definition of definitions) {
            if (!Object.hasOwn(input, definition.key))
                continue;
            const value = normalizeValue(definition, input[definition.key]);
            if (value !== undefined)
                values[definition.key] = value;
        }
        if ((pattern === "clanker-gem-drift" || pattern === "clanker-emoji-drift")
            && typeof values.gemSizeFloor === "number" && typeof values.gemSizeCeiling === "number"
            && values.gemSizeFloor > values.gemSizeCeiling)
            values.gemSizeFloor = values.gemSizeCeiling;
        if (Object.keys(values).length > 0)
            normalized[pattern] = values;
    }
    return normalized;
}

export function getBackgroundControls(pattern, allControls)
{
    const definitions = BACKGROUND_EFFECT_CONTROLS[pattern];
    if (!definitions)
        return {};

    const values = Object.fromEntries(definitions.map(definition => [definition.key, definition.default]));
    const normalized = normalizeBackgroundControls(allControls);
    const stored = isRecord(allControls) && isRecord(allControls[pattern]) ? allControls[pattern] : {};
    Object.assign(values, normalized[pattern] || {});
    if (pattern === "clanker-gem-drift" || pattern === "clanker-emoji-drift") {
        const normalizedValues = normalized[pattern] || {};
        const hasExplicitFloor = Object.hasOwn(normalizedValues, "gemSizeFloor");
        const hasExplicitCeiling = Object.hasOwn(normalizedValues, "gemSizeCeiling");
        const hasExplicitBounds = hasExplicitFloor || hasExplicitCeiling;
        if (!hasExplicitBounds && Object.hasOwn(stored, "gemSizeVariation")) {
            const legacyVariation = normalizeValue(BACKGROUND_EFFECT_CONTROLS[pattern].find(definition => definition.key === "gemSizeVariation"), stored.gemSizeVariation);
            if (legacyVariation !== undefined) {
                const span = legacyVariation * (5 / 9);
                values.gemSizeFloor = Math.max(100 / 6, 100 - span);
                values.gemSizeCeiling = 100 + span;
                values.legacySizeVariation = legacyVariation;
            }
        } else {
            const legacyVariation = Object.hasOwn(normalizedValues, "gemSizeVariation") ? normalizedValues.gemSizeVariation : values.gemSizeVariation;
            const span = legacyVariation * (5 / 9);
            if (!hasExplicitFloor)
                values.gemSizeFloor = Math.max(100 / 6, 100 - span);
            if (!hasExplicitCeiling)
                values.gemSizeCeiling = 100 + span;
        }
        if (values.gemSizeFloor > values.gemSizeCeiling)
            values.gemSizeFloor = values.gemSizeCeiling;
    }
    return values;
}
