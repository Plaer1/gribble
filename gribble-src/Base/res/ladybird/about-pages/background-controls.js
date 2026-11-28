/*
 * Derived control metadata from Open Clank `static/js/theme.js` (AGPL-3.0-or-later).
 * Reference source commit: e1ddee317b67d85306cbf5b09e5042501311f49e
 * Reference file SHA-256: 6e152b52cdc4ec43337cf3f3c111d54f0d174f949a3cfd9ccaaba37f89eadd7a
 * The local normalization helpers are a Ladybird implementation; the registry
 * metadata retains the referenced source provenance and license.
 */

const BACKGROUND_CONTROL_DEFINITIONS = {
    "clanker-kene-weave": [
        {
            "key": "advancedSettings",
            "label": "Advanced settings",
            "type": "toggle",
            "default": false
        },
        {
            "key": "snakeCount",
            "label": "Number of snakes",
            "min": 1,
            "max": 64,
            "step": 1,
            "default": 36,
            "advanced": true
        },
        {
            "key": "snakeSpeed",
            "label": "Snake speed gain",
            "min": 25,
            "max": 500,
            "step": 5,
            "default": 35,
            "displayBase": 35,
            "unit": "%",
            "advanced": true
        },
        {
            "key": "snakeSpeedVariationToggle",
            "label": "Vary speed per snake",
            "type": "toggle",
            "default": true,
            "advanced": true
        },
        {
            "key": "snakeSpeedVariation",
            "label": "Speed variation amount",
            "min": 0,
            "max": 100,
            "step": 5,
            "default": 30,
            "unit": "%",
            "advanced": true,
            "showWhen": {
                "key": "snakeSpeedVariationToggle",
                "value": true
            }
        },
        {
            "key": "snakePaintTrail",
            "label": "Paint trail on grid",
            "type": "toggle",
            "default": false,
            "advanced": true
        },
        {
            "key": "snakeLengthVariation",
            "label": "Snake length variation",
            "min": 0,
            "max": 100,
            "step": 5,
            "default": 45,
            "unit": "%",
            "advanced": true
        },
        {
            "key": "snakeLifetimeVariation",
            "label": "Snake lifetime variation",
            "min": 0,
            "max": 100,
            "step": 5,
            "default": 0,
            "unit": "%",
            "advanced": true
        },
        {
            "key": "shorterLastLonger",
            "label": "Shorter snakes last longer",
            "type": "toggle",
            "default": true,
            "advanced": true
        },
        {
            "key": "shorterLifetimeScale",
            "label": "Short snake lifetime scale",
            "min": 0,
            "max": 200,
            "step": 5,
            "default": 100,
            "unit": "%",
            "advanced": true,
            "showWhen": {
                "key": "shorterLastLonger",
                "value": true
            }
        },
        {
            "key": "longerDisappearSooner",
            "label": "Longer snakes disappear sooner",
            "type": "toggle",
            "default": true,
            "advanced": true
        },
        {
            "key": "longerLifetimeScale",
            "label": "Long snake lifetime scale",
            "min": 0,
            "max": 200,
            "step": 5,
            "default": 100,
            "unit": "%",
            "advanced": true,
            "showWhen": {
                "key": "longerDisappearSooner",
                "value": true
            }
        }
    ],
    "clanker-gem-drift": [
        {
            "key": "advancedSettings",
            "label": "Advanced settings",
            "type": "toggle",
            "default": false
        },
        {
            "key": "driftSpeed",
            "label": "Drift speed",
            "min": 25,
            "max": 500,
            "step": 5,
            "default": 100,
            "unit": "%",
            "advanced": true
        },
        {
            "key": "driftSpeedVariation",
            "label": "Drift speed variation",
            "min": 0,
            "max": 100,
            "step": 1,
            "default": 20,
            "unit": "%",
            "advanced": true
        },
        {
            "key": "gemSizeVariation",
            "label": "Legacy size variation",
            "min": 0,
            "max": 999,
            "step": 1,
            "default": 100,
            "unit": "%",
            "advanced": true,
            "hidden": true
        },
        {
            "key": "gemSizeFloor",
            "label": "Minimum particle size",
            "min": 0,
            "max": 1000,
            "step": "any",
            "default": 44.44444444444444,
            "unit": "%",
            "advanced": true
        },
        {
            "key": "gemSizeCeiling",
            "label": "Maximum particle size",
            "min": 0,
            "max": 1000,
            "step": "any",
            "default": 155.55555555555556,
            "unit": "%",
            "advanced": true
        },
        {
            "key": "intensityVariation",
            "label": "Intensity variation",
            "min": 0,
            "max": 999,
            "step": 1,
            "default": 100,
            "unit": "%",
            "advanced": true
        },
        {
            "key": "middleIntensity",
            "label": "Middle intensity",
            "min": 0,
            "max": 200,
            "step": 1,
            "default": 100,
            "unit": "%",
            "advanced": true
        },
        {
            "key": "totalQuantity",
            "label": "Total quantity",
            "min": 0,
            "max": 250,
            "step": 5,
            "default": 100,
            "unit": "%",
            "advanced": true
        },
        {
            "key": "glowLikelihood",
            "label": "Glow likelihood",
            "min": 0,
            "max": 100,
            "step": 1,
            "default": 11,
            "unit": "%",
            "advanced": true
        },
        {
            "key": "rotationLikelihood",
            "label": "Rotation likelihood",
            "min": 0,
            "max": 100,
            "step": 1,
            "default": 35,
            "unit": "%",
            "advanced": true
        },
        {
            "key": "rotationSpeed",
            "label": "Rotation speed",
            "min": 0,
            "max": 500,
            "step": 5,
            "default": 100,
            "unit": "%",
            "advanced": true
        },
        {
            "key": "rotationSpeedVariation",
            "label": "Rotation speed variation",
            "min": 0,
            "max": 100,
            "step": 1,
            "default": 30,
            "unit": "%",
            "advanced": true
        }
    ],
    "clanker-emoji-drift": [
        {
            "key": "advancedSettings",
            "label": "Advanced settings",
            "type": "toggle",
            "default": false
        },
        {
            "key": "driftSpeed",
            "label": "Drift speed gain",
            "min": 0,
            "max": 200,
            "step": 5,
            "default": 10,
            "displayBase": 10,
            "unit": "%",
            "advanced": true
        },
        {
            "key": "driftSpeedVariation",
            "label": "Drift speed variation",
            "min": 0,
            "max": 100,
            "step": 1,
            "default": 20,
            "unit": "%",
            "advanced": true
        },
        {
            "key": "gemSizeVariation",
            "label": "Legacy size variation",
            "min": 0,
            "max": 999,
            "step": 1,
            "default": 69,
            "unit": "%",
            "advanced": true,
            "hidden": true
        },
        {
            "key": "gemSizeFloor",
            "label": "Minimum particle size",
            "min": 0,
            "max": 1000,
            "step": "any",
            "default": 61.66666666666667,
            "unit": "%",
            "advanced": true
        },
        {
            "key": "gemSizeCeiling",
            "label": "Maximum particle size",
            "min": 0,
            "max": 1000,
            "step": "any",
            "default": 138.33333333333334,
            "unit": "%",
            "advanced": true
        },
        {
            "key": "intensityVariation",
            "label": "Intensity variation",
            "min": 0,
            "max": 999,
            "step": 1,
            "default": 0,
            "unit": "%",
            "advanced": true
        },
        {
            "key": "middleIntensity",
            "label": "Middle intensity",
            "min": 0,
            "max": 200,
            "step": 1,
            "default": 100,
            "unit": "%",
            "advanced": true
        },
        {
            "key": "totalQuantity",
            "label": "Quantity gain",
            "min": 0,
            "max": 250,
            "step": 5,
            "default": 145,
            "displayBase": 145,
            "unit": "%",
            "advanced": true
        },
        {
            "key": "glowLikelihood",
            "label": "Glow likelihood",
            "min": 0,
            "max": 100,
            "step": 1,
            "default": 11,
            "unit": "%",
            "advanced": true
        },
        {
            "key": "rotationLikelihood",
            "label": "Rotation likelihood",
            "min": 0,
            "max": 100,
            "step": 1,
            "default": 82,
            "unit": "%",
            "advanced": true
        },
        {
            "key": "rotationSpeed",
            "label": "Rotation speed gain",
            "min": 0,
            "max": 500,
            "step": "any",
            "default": 3,
            "displayBase": 3,
            "unit": "%",
            "advanced": true
        },
        {
            "key": "rotationSpeedVariation",
            "label": "Rotation speed variation",
            "min": 0,
            "max": 100,
            "step": 1,
            "default": 33,
            "unit": "%",
            "advanced": true
        },
        {
            "key": "useOneEmojiPool",
            "label": "Use one emoji pool",
            "type": "toggle",
            "default": true,
            "advanced": true
        },
        {
            "key": "emojiKitchenLikelihood",
            "label": "Emoji Kitchen likelihood",
            "min": 0,
            "max": 100,
            "step": 1,
            "default": 50,
            "unit": "%",
            "advanced": true,
            "showWhen": {
                "key": "useOneEmojiPool",
                "value": false
            }
        }
    ],
    "clanker-matrix-rain": [
        {
            "key": "advancedSettings",
            "label": "Advanced settings",
            "type": "toggle",
            "default": false
        },
        {
            "key": "splashQuantity",
            "label": "Quantity",
            "min": 0.3,
            "max": 4,
            "step": 0.1,
            "default": 4,
            "unit": "x",
            "advanced": true
        },
        {
            "key": "splashRainSpeed",
            "label": "Rain speed",
            "min": 0.1,
            "max": 4,
            "step": 0.1,
            "default": 1.6,
            "unit": "x",
            "advanced": true
        },
        {
            "key": "splashRainFlicker",
            "label": "Flicker",
            "min": 0,
            "max": 1,
            "step": 0.01,
            "default": 0.27,
            "advanced": true
        },
        {
            "key": "splashRainSpread",
            "label": "Spread",
            "min": 0,
            "max": 4,
            "step": 0.05,
            "default": 1,
            "unit": "x",
            "advanced": true
        },
        {
            "key": "splashRainDown",
            "label": "Rain downward",
            "type": "toggle",
            "default": true,
            "advanced": true
        },
        {
            "key": "splashRainReverseChance",
            "label": "Reverse chance",
            "min": 0,
            "max": 100,
            "step": 0.1,
            "default": 0,
            "unit": "%",
            "advanced": true
        },
        {
            "key": "splashRainWaves",
            "label": "Spawn in waves",
            "type": "toggle",
            "default": false,
            "advanced": true
        },
        {
            "key": "splashRainBounceSides",
            "label": "Bounce off sides",
            "type": "toggle",
            "default": true,
            "advanced": true
        },
        {
            "key": "splashCharVariety",
            "label": "Character variety",
            "min": 0.05,
            "max": 1,
            "step": 0.05,
            "default": 1,
            "advanced": true
        },
        {
            "key": "splashMinOpacity",
            "label": "Minimum opacity",
            "min": 0.02,
            "max": 1,
            "step": 0.02,
            "default": 0.2,
            "advanced": true
        },
        {
            "key": "splashMaxOpacity",
            "label": "Maximum opacity",
            "min": 0.02,
            "max": 1,
            "step": 0.02,
            "default": 1,
            "advanced": true
        },
        {
            "key": "splashSizeVariance",
            "label": "Size variance",
            "min": 0,
            "max": 1.4,
            "step": 0.05,
            "default": 0.45,
            "advanced": true
        },
        {
            "key": "splashColorVarianceEnabled",
            "label": "Extra palette variation",
            "type": "toggle",
            "default": false,
            "advanced": true
        },
        {
            "key": "splashColorVariance",
            "label": "Extra palette variation amount",
            "min": 0,
            "max": 1,
            "step": 0.05,
            "default": 0.32,
            "advanced": true
        },
        {
            "key": "splashRareUpward",
            "label": "Rare upward drop (1 in 10,000)",
            "type": "toggle",
            "default": true,
            "advanced": true
        },
        {
            "key": "splashBounce",
            "label": "Bounce force",
            "min": 0,
            "max": 3,
            "step": 0.1,
            "default": 1.3,
            "advanced": true
        },
        {
            "key": "splashGravity",
            "label": "Gravity",
            "min": 0.1,
            "max": 4,
            "step": 0.1,
            "default": 0.2,
            "advanced": true
        },
        {
            "key": "splashCollisionForce",
            "label": "Collision force",
            "min": 0,
            "max": 4,
            "step": 0.1,
            "default": 2.2,
            "advanced": true
        },
        {
            "key": "splashEmojiMix",
            "label": "Rare emoji mix",
            "type": "toggle",
            "default": false,
            "advanced": true
        },
        {
            "key": "splashEmojiRarity",
            "label": "Emoji rarity (1 in)",
            "min": 1,
            "max": 10000000,
            "step": 1,
            "default": 10000000,
            "showWhen": {
                "key": "splashEmojiMix",
                "value": true
            },
            "advanced": true
        },
        {
            "key": "useOneEmojiPool",
            "label": "Use one emoji pool",
            "type": "toggle",
            "default": true,
            "advanced": true
        },
        {
            "key": "emojiKitchenLikelihood",
            "label": "Emoji Kitchen likelihood",
            "min": 0,
            "max": 100,
            "step": 1,
            "default": 50,
            "unit": "%",
            "advanced": true,
            "showWhen": {
                "key": "useOneEmojiPool",
                "value": false
            }
        }
    ],
    "clanker-emoji-rain": [
        {
            "key": "advancedSettings",
            "label": "Advanced settings",
            "type": "toggle",
            "default": false
        },
        {
            "key": "splashQuantity",
            "label": "Quantity",
            "min": 0.3,
            "max": 4,
            "step": 0.1,
            "default": 4,
            "unit": "x",
            "advanced": true
        },
        {
            "key": "splashRainSpeed",
            "label": "Rain speed",
            "min": 0.1,
            "max": 4,
            "step": 0.1,
            "default": 1.6,
            "unit": "x",
            "advanced": true
        },
        {
            "key": "splashRainFlicker",
            "label": "Flicker",
            "min": 0,
            "max": 1,
            "step": 0.01,
            "default": 0.27,
            "advanced": true
        },
        {
            "key": "splashRainSpread",
            "label": "Spread",
            "min": 0,
            "max": 4,
            "step": 0.05,
            "default": 1,
            "unit": "x",
            "advanced": true
        },
        {
            "key": "splashRainDown",
            "label": "Rain downward",
            "type": "toggle",
            "default": true,
            "advanced": true
        },
        {
            "key": "splashRainReverseChance",
            "label": "Reverse chance",
            "min": 0,
            "max": 100,
            "step": 0.1,
            "default": 0,
            "unit": "%",
            "advanced": true
        },
        {
            "key": "splashRainWaves",
            "label": "Spawn in waves",
            "type": "toggle",
            "default": false,
            "advanced": true
        },
        {
            "key": "splashRainBounceSides",
            "label": "Bounce off sides",
            "type": "toggle",
            "default": true,
            "advanced": true
        },
        {
            "key": "splashCharVariety",
            "label": "Character variety",
            "min": 0.05,
            "max": 1,
            "step": 0.05,
            "default": 1,
            "advanced": true
        },
        {
            "key": "splashMinOpacity",
            "label": "Minimum opacity",
            "min": 0.02,
            "max": 1,
            "step": 0.02,
            "default": 0.2,
            "advanced": true
        },
        {
            "key": "splashMaxOpacity",
            "label": "Maximum opacity",
            "min": 0.02,
            "max": 1,
            "step": 0.02,
            "default": 1,
            "advanced": true
        },
        {
            "key": "splashSizeVariance",
            "label": "Size variance",
            "min": 0,
            "max": 1.4,
            "step": 0.05,
            "default": 0.45,
            "advanced": true
        },
        {
            "key": "splashColorVarianceEnabled",
            "label": "Extra palette variation",
            "type": "toggle",
            "default": false,
            "advanced": true
        },
        {
            "key": "splashColorVariance",
            "label": "Extra palette variation amount",
            "min": 0,
            "max": 1,
            "step": 0.05,
            "default": 0.32,
            "advanced": true
        },
        {
            "key": "splashRareUpward",
            "label": "Rare upward drop (1 in 10,000)",
            "type": "toggle",
            "default": true,
            "advanced": true
        },
        {
            "key": "splashBounce",
            "label": "Bounce force",
            "min": 0,
            "max": 3,
            "step": 0.1,
            "default": 1.3,
            "advanced": true
        },
        {
            "key": "splashGravity",
            "label": "Gravity",
            "min": 0.1,
            "max": 4,
            "step": 0.1,
            "default": 0.2,
            "advanced": true
        },
        {
            "key": "splashCollisionForce",
            "label": "Collision force",
            "min": 0,
            "max": 4,
            "step": 0.1,
            "default": 2.2,
            "advanced": true
        },
        {
            "key": "useOneEmojiPool",
            "label": "Use one emoji pool",
            "type": "toggle",
            "default": true,
            "advanced": true
        },
        {
            "key": "emojiKitchenLikelihood",
            "label": "Emoji Kitchen likelihood",
            "min": 0,
            "max": 100,
            "step": 1,
            "default": 50,
            "unit": "%",
            "advanced": true,
            "showWhen": {
                "key": "useOneEmojiPool",
                "value": false
            }
        }
    ]
};

for (const definitions of Object.values(BACKGROUND_CONTROL_DEFINITIONS)) {
    for (const definition of definitions)
        Object.freeze(definition);
    Object.freeze(definitions);
}

export const BACKGROUND_EFFECT_CONTROLS = Object.freeze(BACKGROUND_CONTROL_DEFINITIONS);

function isRecord(value)
{
    return value !== null && typeof value === "object" && !Array.isArray(value);
}

function normalizeValue(definition, value)
{
    if (definition.type === "toggle")
        return typeof value === "boolean" ? value : undefined;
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
