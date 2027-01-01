import { BACKGROUND_EFFECT_CONTROLS, getBackgroundControls, normalizeBackgroundControls } from "../background-controls.js";

const showAllTabsButton = document.querySelector("#show-all-tabs-button");
const showSidebarButton = document.querySelector("#show-sidebar-button");
const showHomeButton = document.querySelector("#show-home-button");
const showMenuBar = document.querySelector("#show-menu-bar");
const alwaysShowScrollbars = document.querySelector("#always-show-scrollbars");
const videoUpscaling = document.querySelector("#video-upscaling");
const canvasUpscaling = document.querySelector("#canvas-upscaling");
const vsync = document.querySelector("#vsync");
const fpsCapEnabled = document.querySelector("#fps-cap-enabled");
const fpsCap = document.querySelector("#fps-cap");
const videoFrameGeneration = document.querySelector("#video-frame-generation");
let upscalingMask = 1;

function refreshUpscaling(select, requested) {
    // The compositor reports a snapshot of the active device. Unknown modes
    // stay disabled even if an older profile requested one.
    for (const option of select.options) {
        const id = Number(option.value);
        option.disabled = id !== 0 && !([1, 2, 3, 7, 8].includes(id)
            && (id !== 7 || select === videoUpscaling) && (upscalingMask & (1 << id)));
    }
    select.value = String(requested ?? 0);
    if (!select.selectedOptions[0] || select.selectedOptions[0].disabled)
        select.value = "0";
}
const showMenuBarGroup = document.querySelector("#show-menu-bar-group");
const windowDecorations = document.querySelector("#use-client-side-window-decorations");
const windowDecorationsGroup = document.querySelector("#window-decorations-group");
const showBookmarksBar = document.querySelector("#show-bookmarks-bar");
const bookmarksBarOnlyOnNewTab = document.querySelector("#bookmarks-bar-only-on-new-tab");
const interfaceTheme = document.querySelector("#interface-theme");
const websiteColorScheme = document.querySelector("#website-color-scheme");
const colorTheme = document.querySelector("#color-theme");
const reducedEmojis = document.querySelector("#reduced-emojis");
const browserUIFontFamily = document.querySelector("#browser-ui-font-family");
const browserUIFontSize = document.querySelector("#browser-ui-font-size");
const browserUIDensity = document.querySelector("#browser-ui-density");
const macWindowControlStyle = document.querySelector("#mac-window-control-style");
const macWindowControlsOnLeft = document.querySelector("#mac-window-controls-on-left");
const resetWindowControls = document.querySelector("#reset-window-controls");
const specifyEdgeHardness = document.querySelector("#specify-edge-hardness");
const chromeRoundness = document.querySelector("#chrome-roundness");
const chromeRoundnessRange = document.querySelector("#chrome-roundness-range");
const lowMotion = document.querySelector("#low-motion");
const brandBandBelowTabs = document.querySelector("#brand-band-below-tabs");
const showStatusBar = document.querySelector("#show-status-bar");
const compactTabTitles = document.querySelector("#compact-tab-titles");
const newTabBackgroundBaseColor = document.querySelector("#new-tab-background-base-color");
const newTabBackgroundBaseAuto = document.querySelector("#new-tab-background-base-auto");
const newTabBackgroundEnabled = document.querySelector("#new-tab-background-enabled");
const newTabBackgroundPattern = document.querySelector("#new-tab-background-pattern");
const newTabBackgroundAutoColor = document.querySelector("#new-tab-background-auto-color");
const newTabBackgroundColor = document.querySelector("#new-tab-background-color");
const newTabBackgroundIntensity = document.querySelector("#new-tab-background-intensity");
const newTabBackgroundIntensityValue = document.querySelector("#new-tab-background-intensity-value");
const newTabBackgroundSize = document.querySelector("#new-tab-background-size");
const newTabBackgroundSizeValue = document.querySelector("#new-tab-background-size-value");
const newTabBackgroundAdvancedControls = document.querySelector("#new-tab-background-advanced-controls");
const newTabBackgroundControlList = document.querySelector("#new-tab-background-control-list");
const newTabBackgroundControlsEmpty = document.querySelector("#new-tab-background-controls-empty");
const newTabBackgroundResetControls = document.querySelector("#new-tab-background-reset-controls");
const DEFAULT_NEW_TAB_BACKGROUND = Object.freeze({ baseColor: "", enabled: false, pattern: "clanker-signal-weave", color: "", intensity: 0.2, size: 1.8, controls: {} });
const SUPPORTED_NEW_TAB_PATTERNS = new Set(["none", "dots", "clanker-routefield", "clanker-kene-weave", "clanker-signal-weave", "clanker-lcars", "clanker-gem-drift", "clanker-emoji-drift", "clanker-matrix-rain", "clanker-emoji-rain", "clanker-starfield", "clanker-blueprint", "synapse", "rain", "constellations", "perlin-flow", "petals", "sparkles", "embers"]);

const WINDOW_DECORATIONS_VARIABLE = "ui.window.use_client_side_decorations";

function segmentedValue(control) {
    return control.querySelector("input:checked")?.value;
}

function setSegmentedValue(control, value) {
    for (const input of control.querySelectorAll("input")) input.checked = input.value === value;
}

function syncReducedEmojisControl() {
    reducedEmojis.checked = APPEARANCE.reducedEmojis !== false;
}

const BACKGROUND_GAIN_BASELINES = Object.freeze({ intensity: 0.65, size: 2.3 });
const gainFromRaw = (value, baseline) => value * 100 / baseline;
const rawFromGain = (value, baseline) => value * baseline / 100;
const gainLabel = value => `${Number(value.toFixed(2))}%`;
const configureGainRange = (control, minimum, maximum, step, baseline) => {
    control.min = String(gainFromRaw(minimum, baseline));
    control.max = String(gainFromRaw(maximum, baseline));
    control.step = String(gainFromRaw(step, baseline));
};
configureGainRange(newTabBackgroundIntensity, 0, 1, 0.01, BACKGROUND_GAIN_BASELINES.intensity);
configureGainRange(newTabBackgroundSize, 0.25, 3, 0.05, BACKGROUND_GAIN_BASELINES.size);

let APPEARANCE = {};
let chromeRoundnessSaveTimer = null;
let lastSubmittedChromeRoundness = null;
let macWindowControlsByDefault = false;
let AVAILABLE_BROWSER_FONT_FAMILIES = [];
let renderedBackgroundControlPattern = "";
let renderedBackgroundControlValues = "";

const loadFeatures = features => {
    showMenuBarGroup.classList.toggle("hidden", !features?.menuBar);
    macWindowControlsByDefault = features?.macWindowControlsByDefault === true;
    for (const control of [macWindowControlStyle, macWindowControlsOnLeft, resetWindowControls])
        control.closest(".card-group").classList.toggle("hidden", macWindowControlsByDefault);
    updateWindowControls();
};

function updateWindowControls() {
    macWindowControlStyle.checked = APPEARANCE.macWindowControlStyle ?? macWindowControlsByDefault;
    macWindowControlsOnLeft.checked = APPEARANCE.macWindowControlsOnLeft ?? macWindowControlsByDefault;
    resetWindowControls.disabled = APPEARANCE.macWindowControlStyle == null
        && APPEARANCE.macWindowControlsOnLeft == null;
}

function updateEdgeHardnessControls() {
    specifyEdgeHardness.checked = APPEARANCE.specifyEdgeHardness === true;
    chromeRoundness.disabled = chromeRoundnessRange.disabled = !specifyEdgeHardness.checked;
}

function backgroundControlsForSelectedPattern()
{
    const background = currentNewTabBackground();
    const pattern = SUPPORTED_NEW_TAB_PATTERNS.has(background.pattern) ? background.pattern : "none";
    return { pattern, definitions: BACKGROUND_EFFECT_CONTROLS[pattern] || [], values: getBackgroundControls(pattern, background.controls) };
}

function syncBackgroundSizeEndpointConstraints(pattern, committedKey)
{
    if (pattern !== "clanker-gem-drift" && pattern !== "clanker-emoji-drift")
        return;
    const values = getBackgroundControls(pattern, currentNewTabBackground().controls);
    for (const key of ["gemSizeFloor", "gemSizeCeiling"]) {
        const definition = BACKGROUND_EFFECT_CONTROLS[pattern].find(candidate => candidate.key === key);
        const minimum = key === "gemSizeFloor" ? definition.min : values.gemSizeFloor;
        const maximum = key === "gemSizeFloor" ? values.gemSizeCeiling : definition.max;
        const displayedValue = Number.isFinite(definition.displayBase) && definition.displayBase > 0
            ? gainFromRaw(values[key], definition.displayBase)
            : values[key];
        for (const suffix of ["-range", ""]) {
            const input = document.getElementById(`background-control-${pattern}-${key}${suffix}`);
            if (!input)
                continue;
            input.min = String(minimum);
            input.max = String(maximum);
            if (key !== committedKey && input !== document.activeElement)
                input.value = String(displayedValue);
        }
    }
}

function updateBackgroundControlValue(pattern, key, value, shouldSave)
{
    const background = currentNewTabBackground();
    const controls = normalizeBackgroundControls(background.controls);
    const patternValues = { ...(controls[pattern] || {}) };
    if (key === "gemSizeVariation") {
        delete patternValues.gemSizeFloor;
        delete patternValues.gemSizeCeiling;
    } else if (key === "gemSizeFloor" || key === "gemSizeCeiling") {
        const bounds = getBackgroundControls(pattern, controls);
        patternValues.gemSizeFloor = bounds.gemSizeFloor;
        patternValues.gemSizeCeiling = bounds.gemSizeCeiling;
    }
    patternValues[key] = value;
    controls[pattern] = patternValues;
    APPEARANCE.newTabBackground = { ...background, controls };
    syncBackgroundSizeEndpointConstraints(pattern, key);
    renderedBackgroundControlPattern = pattern;
    renderedBackgroundControlValues = JSON.stringify(getBackgroundControls(pattern, controls));
    if (shouldSave)
        saveAppearance();
}

function controlValueIsVisible(definition, values)
{
    if (definition.visibleWhen && !definition.visibleWhen(key => values[key]))
        return false;
    if (!definition.showWhen)
        return true;
    return values[definition.showWhen.key] === definition.showWhen.value;
}

function renderBackgroundControls({ preserveFocused = true } = {})
{
    if (!newTabBackgroundControlList)
        return;
    const { pattern, definitions, values } = backgroundControlsForSelectedPattern();
    const serializedValues = JSON.stringify(values);
    const hasControls = definitions.length > 0;
    newTabBackgroundAdvancedControls.hidden = !hasControls;
    const desiredOpen = hasControls && (Object.hasOwn(values, "advancedSettings")
        ? values.advancedSettings === true
        : renderedBackgroundControlPattern !== pattern || newTabBackgroundAdvancedControls.open);
    if (newTabBackgroundAdvancedControls.open !== desiredOpen)
        newTabBackgroundAdvancedControls.open = desiredOpen;
    if (preserveFocused && renderedBackgroundControlPattern === pattern && renderedBackgroundControlValues === serializedValues)
        return;
    if (preserveFocused && renderedBackgroundControlPattern === pattern && newTabBackgroundControlList.contains(document.activeElement))
        return;

    renderedBackgroundControlPattern = pattern;
    renderedBackgroundControlValues = serializedValues;
    newTabBackgroundControlList.replaceChildren();
    let count = 0;
    for (const definition of definitions) {
        // Keep old mix preferences intact when saving unrelated settings.
        if (definition.key === "useOneEmojiPool") {
            const hint = document.createElement("small");
            hint.className = "description";
            hint.textContent = uiText("Emoji Kitchen artwork is used exclusively when available. Otherwise, standard emojis appear.");
            newTabBackgroundControlList.append(hint);
            continue;
        }
        if (definition.key === "emojiKitchenLikelihood")
            continue;
        // advancedSettings is the disclosure's persisted open state, not an individual control.
        if (definition.key === "advancedSettings" || definition.hidden === true)
            continue;
        if (!controlValueIsVisible(definition, values))
            continue;

        const row = document.createElement("div");
        row.className = "new-tab-background-control-row";
        row.dataset.backgroundControlKey = definition.key;
        row.dataset.backgroundControlPattern = pattern;
        row.id = `background-control-row-${pattern}-${definition.key}`;
        const label = document.createElement("label");
        label.htmlFor = `background-control-${pattern}-${definition.key}`;
        label.textContent = uiText(definition.label);
        if (definition.help) {
            const hint = document.createElement("small");
            hint.className = "description";
            hint.textContent = uiText(definition.help);
            label.append(document.createElement("br"), hint);
        }
        row.append(label);

        const inputs = document.createElement("div");
        inputs.className = "control-inputs";
        const id = `background-control-${pattern}-${definition.key}`;
        if (definition.type === "select" || definition.labels) {
            const input = document.createElement("select");
            input.id = id;
            input.dataset.backgroundControlKey = definition.key;
            input.dataset.backgroundControlPattern = pattern;
            const choices = definition.options ?? Object.entries(definition.labels).map(([value, label]) => ({ value, label }));
            for (const choice of choices)
                input.add(new Option(uiText(choice.label), choice.value));
            const selected = String(values[definition.key]);
            if (!choices.some(choice => String(choice.value) === selected))
                input.add(new Option(selected, selected));
            input.value = selected;
            input.addEventListener("change", () => {
                const value = definition.type === "select" ? input.value : Number(input.value);
                updateBackgroundControlValue(pattern, definition.key, value, true);
                renderBackgroundControls({ preserveFocused: false });
            });
            inputs.append(input);
        } else if (definition.type === "toggle") {
            const input = document.createElement("input");
            input.type = "checkbox";
            input.setAttribute("switch", "");
            input.id = id;
            input.checked = values[definition.key] === true;
            input.dataset.backgroundControlKey = definition.key;
            input.dataset.backgroundControlPattern = pattern;
            input.addEventListener("change", () => {
                updateBackgroundControlValue(pattern, definition.key, input.checked, true);
                renderBackgroundControls({ preserveFocused: false });
            });
            inputs.append(input);
        } else if (definition.type === "select") {
            const input = document.createElement("select");
            input.id = id;
            input.dataset.backgroundControlKey = definition.key;
            input.dataset.backgroundControlPattern = pattern;
            for (const choice of definition.options) {
                const option = document.createElement("option");
                option.value = choice.value;
                option.textContent = uiText(choice.label);
                input.append(option);
            }
            input.value = values[definition.key];
            input.addEventListener("change", () => {
                updateBackgroundControlValue(pattern, definition.key, input.value, true);
                renderBackgroundControls({ preserveFocused: false });
            });
            inputs.append(input);
        } else {
            const displayBase = Number.isFinite(definition.displayBase) && definition.displayBase > 0 ? definition.displayBase : null;
            const toDisplay = value => displayBase ? gainFromRaw(value, displayBase) : value;
            const fromDisplay = value => displayBase ? rawFromGain(value, displayBase) : value;
            const currentDisplayBounds = () => {
                const currentValues = getBackgroundControls(pattern, currentNewTabBackground().controls);
                const minimum = definition.key === "gemSizeCeiling" ? currentValues.gemSizeFloor : definition.min;
                const maximum = definition.key === "gemSizeFloor" ? currentValues.gemSizeCeiling : definition.max;
                return { minimum: toDisplay(minimum), maximum: toDisplay(maximum) };
            };
            const initialBounds = currentDisplayBounds();
            const displayStep = definition.step === "any" ? "any" : toDisplay(definition.step);
            const range = document.createElement("input");
            range.type = "range";
            range.min = String(initialBounds.minimum);
            range.max = String(initialBounds.maximum);
            range.step = String(displayStep);
            range.value = String(toDisplay(values[definition.key]));
            range.id = `${id}-range`;
            range.setAttribute("aria-label", uiText`${uiText(definition.label)} slider`);
            range.dataset.backgroundControlKey = definition.key;
            range.dataset.backgroundControlPattern = pattern;
            const number = document.createElement("input");
            number.type = "number";
            number.min = String(initialBounds.minimum);
            number.max = String(initialBounds.maximum);
            number.step = "any";
            number.value = String(toDisplay(values[definition.key]));
            number.id = id;
            number.setAttribute("aria-label", uiText`${uiText(definition.label)} value`);
            number.dataset.backgroundControlKey = definition.key;
            number.dataset.backgroundControlPattern = pattern;
            const output = document.createElement("output");
            output.htmlFor = `${id}-range ${id}`;
            output.textContent = definition.unit || "";
            let lastDisplayedRangeValue = range.value;
            const updatePairedControl = (raw, source) => {
                if (source === number && !raw.trim())
                    return;
                const parsed = Number(raw);
                if (!Number.isFinite(parsed))
                    return;
                const { minimum, maximum } = currentDisplayBounds();
                const bounded = Math.max(minimum, Math.min(maximum, parsed));
                if (source === range) {
                    number.value = range.value;
                } else {
                    range.value = String(bounded);
                    lastDisplayedRangeValue = range.value;
                }
                output.textContent = definition.unit || "";
            };
            if (definition.step === "any") {
                range.addEventListener("keydown", event => {
                    const { minimum, maximum } = currentDisplayBounds();
                    const span = maximum - minimum;
                    const current = Number(range.value);
                    if (!Number.isFinite(minimum) || !Number.isFinite(maximum) || !Number.isFinite(current) || span <= 0)
                        return;
                    const arrowIncrement = span / 100;
                    let next;
                    switch (event.key) {
                    case "ArrowLeft":
                    case "ArrowDown":
                        next = current - arrowIncrement;
                        break;
                    case "ArrowRight":
                    case "ArrowUp":
                        next = current + arrowIncrement;
                        break;
                    case "PageDown":
                        next = current - span / 10;
                        break;
                    case "PageUp":
                        next = current + span / 10;
                        break;
                    case "Home":
                        next = minimum;
                        break;
                    case "End":
                        next = maximum;
                        break;
                    default:
                        return;
                    }
                    event.preventDefault();
                    range.value = String(Math.max(minimum, Math.min(maximum, next)));
                    range.dispatchEvent(new Event("input", { bubbles: true }));
                });
            }
            let rangeDirty = false;
            range.addEventListener("input", () => {
                const displayedValue = range.value;
                if (displayedValue === lastDisplayedRangeValue)
                    return;
                lastDisplayedRangeValue = displayedValue;
                updatePairedControl(displayedValue, range);
                rangeDirty = true;
            });
            number.addEventListener("input", () => updatePairedControl(number.value, number));
            const rawStepPrecision = (() => {
                if (definition.step === "any")
                    return null;
                const text = String(definition.step).toLowerCase();
                const [coefficient, exponentText] = text.split("e");
                const fractionalDigits = coefficient.includes(".") ? coefficient.length - coefficient.indexOf(".") - 1 : 0;
                const exponent = exponentText ? Number(exponentText) : 0;
                return Math.max(0, Math.min(12, fractionalDigits - exponent));
            })();
            const commitRangeValue = () => {
                if (!rangeDirty)
                    return;
                rangeDirty = false;
                const displayed = Number(range.value);
                if (!Number.isFinite(displayed))
                    return;
                const { minimum, maximum } = currentDisplayBounds();
                const boundedDisplay = Math.max(minimum, Math.min(maximum, displayed));
                const rawValue = fromDisplay(boundedDisplay);
                const precisionScale = rawStepPrecision === null ? null : 10 ** rawStepPrecision;
                const value = precisionScale === null ? rawValue : Math.round(rawValue * precisionScale) / precisionScale;
                const displayedValue = toDisplay(value);
                number.value = String(displayedValue);
                range.value = String(displayedValue);
                lastDisplayedRangeValue = range.value;
                const lastValid = getBackgroundControls(pattern, currentNewTabBackground().controls)[definition.key];
                if (Object.is(lastValid, value))
                    return;
                updateBackgroundControlValue(pattern, definition.key, value, true);
            };
            range.addEventListener("change", commitRangeValue);
            range.addEventListener("pointerup", commitRangeValue);
            range.addEventListener("keyup", commitRangeValue);
            range.addEventListener("blur", commitRangeValue);
            number.addEventListener("change", () => {
                const lastValid = getBackgroundControls(pattern, currentNewTabBackground().controls)[definition.key];
                const raw = number.value.trim();
                let parsed = raw ? Number(raw) : Number.NaN;
                if (definition.wrap)
                    parsed = ((parsed % definition.wrap) + definition.wrap) % definition.wrap;
                if (definition.snap)
                    parsed = Math.round(parsed / definition.step) * definition.step;
                if (!Number.isFinite(parsed)) {
                    number.value = String(toDisplay(lastValid));
                    range.value = String(toDisplay(lastValid));
                    lastDisplayedRangeValue = range.value;
                    return;
                }
                const { minimum, maximum } = currentDisplayBounds();
                const boundedDisplay = Math.max(minimum, Math.min(maximum, parsed));
                const value = fromDisplay(boundedDisplay);
                const displayedValue = toDisplay(value);
                number.value = String(displayedValue);
                range.value = String(displayedValue);
                lastDisplayedRangeValue = range.value;
                if (!Object.is(lastValid, value))
                    updateBackgroundControlValue(pattern, definition.key, value, true);
            });
            inputs.append(range, number, output);
        }
        row.append(inputs);
        newTabBackgroundControlList.append(row);
        count++;
    }
    newTabBackgroundControlsEmpty.classList.toggle("hidden", count > 0);
    newTabBackgroundResetControls.disabled = definitions.length === 0;
}

newTabBackgroundAdvancedControls.addEventListener("toggle", () => {
    const { pattern, definitions, values } = backgroundControlsForSelectedPattern();
    if (!definitions.some(definition => definition.key === "advancedSettings"))
        return;
    const open = newTabBackgroundAdvancedControls.open;
    if (values.advancedSettings === open)
        return;
    updateBackgroundControlValue(pattern, "advancedSettings", open, true);
});

const loadSettings = settings => {
    if (Object.hasOwn(settings, "upscalingMask")) {
        upscalingMask = settings.upscalingMask;
        refreshUpscaling(videoUpscaling, APPEARANCE.videoUpscaling);
        refreshUpscaling(canvasUpscaling, APPEARANCE.canvasUpscaling);
    }
    const windowDecorationsVariable = settings.configVariableDefinitions?.find(
        variable => variable.name === WINDOW_DECORATIONS_VARIABLE
    );
    if (windowDecorationsVariable) {
        windowDecorations.checked = windowDecorationsVariable.value;
        windowDecorationsGroup.classList.remove("hidden");
    }

    if (!Object.hasOwn(settings, "appearance")) {
        return;
    }

    const incomingAppearance = settings.appearance || {};
    const pendingChromeRoundness = chromeRoundnessSaveTimer !== null
        ? APPEARANCE.chromeRoundness
        : null;
    lastSubmittedChromeRoundness = Number.isInteger(incomingAppearance.chromeRoundness)
        ? incomingAppearance.chromeRoundness
        : 50;
    APPEARANCE = { ...incomingAppearance };
    if (APPEARANCE.specifyEdgeHardness !== true && chromeRoundnessSaveTimer !== null) {
        clearTimeout(chromeRoundnessSaveTimer);
        chromeRoundnessSaveTimer = null;
    }
    if (APPEARANCE.specifyEdgeHardness === true && Number.isInteger(pendingChromeRoundness)) {
        // A reply for an earlier Appearance write must not erase a newer drag
        // that is still waiting for its coalesced write.
        APPEARANCE.chromeRoundness = pendingChromeRoundness;
        if (pendingChromeRoundness === lastSubmittedChromeRoundness) {
            clearTimeout(chromeRoundnessSaveTimer);
            chromeRoundnessSaveTimer = null;
        }
    }

    showAllTabsButton.checked = !!APPEARANCE.showAllTabsButton;
    showSidebarButton.checked = !!APPEARANCE.showSidebarButton;
    showHomeButton.checked = !!APPEARANCE.showHomeButton;
    showMenuBar.checked = !!APPEARANCE.showMenuBar;
    alwaysShowScrollbars.checked = !!APPEARANCE.alwaysShowScrollbars;
    refreshUpscaling(videoUpscaling, APPEARANCE.videoUpscaling);
    refreshUpscaling(canvasUpscaling, APPEARANCE.canvasUpscaling);
    vsync.checked = APPEARANCE.vsync !== false;
    fpsCapEnabled.checked = APPEARANCE.fpsCap > 0;
    fpsCap.disabled = !fpsCapEnabled.checked;
    if (fpsCapEnabled.checked)
        fpsCap.value = String(APPEARANCE.fpsCap);
    videoFrameGeneration.value = APPEARANCE.videoFrameGeneration ? "1" : "0";
    showBookmarksBar.value = APPEARANCE.showBookmarksBar || "never";
    bookmarksBarOnlyOnNewTab.checked = !!APPEARANCE.bookmarksBarOnlyOnNewTab;
    setSegmentedValue(interfaceTheme, APPEARANCE.interfaceTheme || "system");
    setSegmentedValue(websiteColorScheme, APPEARANCE.websiteColorScheme || "system");
    setSegmentedValue(colorTheme, APPEARANCE.colorTheme || "open-clank");
    syncReducedEmojisControl();
    if (Object.hasOwn(settings, "availableBrowserFontFamilies")) {
        const families = settings.availableBrowserFontFamilies;
        AVAILABLE_BROWSER_FONT_FAMILIES = Array.isArray(families) ? families.filter(family => typeof family === "string") : [];
    }
    const hasSelectedFamily = typeof APPEARANCE.browserFontFamily === "string";
    const selectedFamily = APPEARANCE.browserFontFamily ?? "";
    const themeFont = APPEARANCE.colorTheme === "open-clank" ? "Comic Clank" : uiText("System");
    if (Object.hasOwn(settings, "availableBrowserFontFamilies") || browserUIFontFamily.options[0]?.value !== "theme") {
        browserUIFontFamily.replaceChildren(new Option("", "theme"), new Option(uiText("System default"), "system"));
        for (const family of AVAILABLE_BROWSER_FONT_FAMILIES) browserUIFontFamily.add(new Option(family, `family:${family}`));
    }
    browserUIFontFamily.options[0].text = uiText`Theme default (${themeFont})`;
    if (selectedFamily && !Array.from(browserUIFontFamily.options).some(option => option.value === `family:${selectedFamily}`))
        browserUIFontFamily.add(new Option(uiText`${selectedFamily} (unavailable; using fallback)`, `family:${selectedFamily}`));
    browserUIFontFamily.value = hasSelectedFamily ? (selectedFamily ? `family:${selectedFamily}` : "system") : "theme";
    browserUIFontSize.value = APPEARANCE.browserFontSize ? String(APPEARANCE.browserFontSize) : "";
    browserUIDensity.value = APPEARANCE.density || "regular";
    chromeRoundness.value = String(Number.isInteger(APPEARANCE.chromeRoundness) ? APPEARANCE.chromeRoundness : 50);
    chromeRoundnessRange.value = chromeRoundness.value;
    updateEdgeHardnessControls();
    updateWindowControls();
    lowMotion.checked = APPEARANCE.lowMotion === true;
    brandBandBelowTabs.checked = APPEARANCE.brandBandBelowTabs === true;
    showStatusBar.checked = APPEARANCE.showStatusBar === true;
    compactTabTitles.checked = !!APPEARANCE.compactTabTitles;
    const background = APPEARANCE.newTabBackground || DEFAULT_NEW_TAB_BACKGROUND;
    newTabBackgroundBaseAuto.checked = !/^#[0-9a-f]{6}$/i.test(background.baseColor || "");
    newTabBackgroundBaseColor.disabled = newTabBackgroundBaseAuto.checked;
    newTabBackgroundBaseColor.value = newTabBackgroundBaseAuto.checked ? "#f3eedb" : background.baseColor;
    newTabBackgroundEnabled.checked = background.enabled === true;
    newTabBackgroundPattern.value = SUPPORTED_NEW_TAB_PATTERNS.has(background.pattern) ? background.pattern : "none";
    newTabBackgroundAutoColor.checked = !/^#[0-9a-f]{6}$/i.test(background.color || "");
    newTabBackgroundColor.disabled = newTabBackgroundAutoColor.checked;
    newTabBackgroundColor.value = newTabBackgroundAutoColor.checked ? "#62c7e8" : background.color;
    newTabBackgroundIntensity.value = String(gainFromRaw(background.intensity ?? BACKGROUND_GAIN_BASELINES.intensity, BACKGROUND_GAIN_BASELINES.intensity));
    newTabBackgroundIntensityValue.value = gainLabel(Number(newTabBackgroundIntensity.value));
    newTabBackgroundSize.value = String(gainFromRaw(background.size ?? BACKGROUND_GAIN_BASELINES.size, BACKGROUND_GAIN_BASELINES.size));
    newTabBackgroundSizeValue.value = gainLabel(Number(newTabBackgroundSize.value));
    renderBackgroundControls();
};

function saveAppearance() {
    if (chromeRoundnessSaveTimer !== null) {
        clearTimeout(chromeRoundnessSaveTimer);
        chromeRoundnessSaveTimer = null;
    }
    // An explicit Appearance edit establishes the new canonical background setting.
    APPEARANCE.newTabBackground ||= { ...DEFAULT_NEW_TAB_BACKGROUND };
    ladybird.sendMessage("setAppearance", APPEARANCE);
    lastSubmittedChromeRoundness = Number.isInteger(APPEARANCE.chromeRoundness)
        ? APPEARANCE.chromeRoundness
        : lastSubmittedChromeRoundness;
}

function scheduleChromeRoundnessSave() {
    if (!specifyEdgeHardness.checked) return;
    const value = chromeRoundnessRange.valueAsNumber;
    if (!Number.isInteger(value) || value < 0 || value > 100)
        return;

    chromeRoundness.value = String(value);
    APPEARANCE.chromeRoundness = value;
    if (chromeRoundnessSaveTimer !== null)
        clearTimeout(chromeRoundnessSaveTimer);
    chromeRoundnessSaveTimer = setTimeout(() => {
        chromeRoundnessSaveTimer = null;
        if (APPEARANCE.chromeRoundness !== lastSubmittedChromeRoundness)
            saveAppearance();
    }, 120);
}

function flushChromeRoundnessSave() {
    if (chromeRoundnessSaveTimer !== null)
        clearTimeout(chromeRoundnessSaveTimer);
    chromeRoundnessSaveTimer = null;
    if (specifyEdgeHardness.checked && Number.isInteger(APPEARANCE.chromeRoundness)
        && APPEARANCE.chromeRoundness !== lastSubmittedChromeRoundness)
        saveAppearance();
}

showAllTabsButton.addEventListener("change", () => {
    APPEARANCE.showAllTabsButton = showAllTabsButton.checked;
    saveAppearance();
});

showSidebarButton.addEventListener("change", () => {
    APPEARANCE.showSidebarButton = showSidebarButton.checked;
    saveAppearance();
});

showHomeButton.addEventListener("change", () => {
    APPEARANCE.showHomeButton = showHomeButton.checked;
    saveAppearance();
});

showMenuBar.addEventListener("change", () => {
    APPEARANCE.showMenuBar = showMenuBar.checked;
    saveAppearance();
});

windowDecorations.addEventListener("change", () => {
    ladybird.sendMessage("setConfigVariable", {
        name: WINDOW_DECORATIONS_VARIABLE,
        value: windowDecorations.checked,
    });
});

vsync.addEventListener("change", () => {
    APPEARANCE.vsync = vsync.checked;
    saveAppearance();
});

function saveFrameLimit() {
    const limit = Number(fpsCap.value);
    if (!Number.isInteger(limit) || limit < 1 || limit > 1000) {
        fpsCap.value = String(APPEARANCE.fpsCap || 60);
        return;
    }
    fpsCap.disabled = !fpsCapEnabled.checked;
    APPEARANCE.fpsCap = fpsCapEnabled.checked ? limit : 0;
    saveAppearance();
}

fpsCapEnabled.addEventListener("change", saveFrameLimit);
fpsCap.addEventListener("change", saveFrameLimit);

videoFrameGeneration.addEventListener("change", () => {
    APPEARANCE.videoFrameGeneration = videoFrameGeneration.value === "1";
    saveAppearance();
});

videoUpscaling.addEventListener("change", () => {
    APPEARANCE.videoUpscaling = Number(videoUpscaling.value);
    saveAppearance();
});
canvasUpscaling.addEventListener("change", () => {
    APPEARANCE.canvasUpscaling = Number(canvasUpscaling.value);
    saveAppearance();
});
alwaysShowScrollbars.addEventListener("change", () => {
    APPEARANCE.alwaysShowScrollbars = alwaysShowScrollbars.checked;
    saveAppearance();
});

showBookmarksBar.addEventListener("change", () => {
    APPEARANCE.showBookmarksBar = showBookmarksBar.value;
    saveAppearance();
});

bookmarksBarOnlyOnNewTab.addEventListener("change", () => {
    APPEARANCE.bookmarksBarOnlyOnNewTab = bookmarksBarOnlyOnNewTab.checked;
    if (bookmarksBarOnlyOnNewTab.checked && showBookmarksBar.value === "never") {
        showBookmarksBar.value = "always";
        APPEARANCE.showBookmarksBar = "always";
    }
    saveAppearance();
});

interfaceTheme.addEventListener("change", () => {
    APPEARANCE.interfaceTheme = segmentedValue(interfaceTheme);
    saveAppearance();
});

colorTheme.addEventListener("change", () => {
    const previousTheme = APPEARANCE.colorTheme || "open-clank";
    APPEARANCE.colorTheme = segmentedValue(colorTheme);
    if (previousTheme !== "open-clank" && APPEARANCE.colorTheme === "open-clank")
        APPEARANCE.reducedEmojis = false;
    syncReducedEmojisControl();
    saveAppearance();
});

reducedEmojis.addEventListener("change", () => {
    APPEARANCE.reducedEmojis = reducedEmojis.checked;
    saveAppearance();
});

websiteColorScheme.addEventListener("change", () => {
    APPEARANCE.websiteColorScheme = segmentedValue(websiteColorScheme);
    saveAppearance();
});

browserUIFontFamily.addEventListener("change", () => {
    if (browserUIFontFamily.value === "theme")
        APPEARANCE.browserFontFamily = null;
    else if (browserUIFontFamily.value === "system")
        APPEARANCE.browserFontFamily = "";
    else
        APPEARANCE.browserFontFamily = browserUIFontFamily.value.slice("family:".length);
    saveAppearance();
});

browserUIFontSize.addEventListener("change", () => {
    APPEARANCE.browserFontSize = browserUIFontSize.value ? Number(browserUIFontSize.value) : "";
    saveAppearance();
});

browserUIDensity.addEventListener("change", () => {
    APPEARANCE.density = browserUIDensity.value;
    saveAppearance();
});

macWindowControlStyle.addEventListener("change", () => {
    APPEARANCE.macWindowControlStyle = macWindowControlStyle.checked;
    updateWindowControls();
    saveAppearance();
});
macWindowControlsOnLeft.addEventListener("change", () => {
    APPEARANCE.macWindowControlsOnLeft = macWindowControlsOnLeft.checked;
    updateWindowControls();
    saveAppearance();
});
resetWindowControls.addEventListener("click", () => {
    APPEARANCE.macWindowControlStyle = null;
    APPEARANCE.macWindowControlsOnLeft = null;
    updateWindowControls();
    saveAppearance();
});
specifyEdgeHardness.addEventListener("change", () => {
    APPEARANCE.specifyEdgeHardness = specifyEdgeHardness.checked;
    updateEdgeHardnessControls();
    saveAppearance();
});
chromeRoundness.addEventListener("input", () => { chromeRoundnessRange.value = chromeRoundness.value; });
chromeRoundnessRange.addEventListener("input", scheduleChromeRoundnessSave);
chromeRoundnessRange.addEventListener("change", () => chromeRoundness.dispatchEvent(new Event("change", { bubbles: true })));
chromeRoundnessRange.addEventListener("pointerup", flushChromeRoundnessSave);
chromeRoundnessRange.addEventListener("keyup", flushChromeRoundnessSave);
chromeRoundnessRange.addEventListener("blur", flushChromeRoundnessSave);
chromeRoundness.addEventListener("change", () => {
    if (!specifyEdgeHardness.checked || chromeRoundness.value.trim() === "" || !chromeRoundness.checkValidity()) return;
    const value = Number(chromeRoundness.value);
    if (!Number.isInteger(value) || value < 0 || value > 100) return;
    chromeRoundnessRange.value = String(value);
    APPEARANCE.chromeRoundness = value;
    flushChromeRoundnessSave();
});

lowMotion.addEventListener("change", () => {
    APPEARANCE.lowMotion = lowMotion.checked;
    saveAppearance();
});

brandBandBelowTabs.addEventListener("change", () => {
    APPEARANCE.brandBandBelowTabs = brandBandBelowTabs.checked;
    saveAppearance();
});

showStatusBar.addEventListener("change", () => {
    APPEARANCE.showStatusBar = showStatusBar.checked;
    saveAppearance();
});

compactTabTitles.addEventListener("change", () => {
    APPEARANCE.compactTabTitles = compactTabTitles.checked;
    saveAppearance();
});

function currentNewTabBackground() {
    return { ...DEFAULT_NEW_TAB_BACKGROUND, ...(APPEARANCE.newTabBackground || {}) };
}

function updateNewTabBackground(key, value) {
    APPEARANCE.newTabBackground = { ...currentNewTabBackground(), [key]: value };
    saveAppearance();
}

newTabBackgroundBaseColor.addEventListener("change", () => {
    newTabBackgroundBaseAuto.checked = false;
    updateNewTabBackground("baseColor", newTabBackgroundBaseColor.value.toLowerCase());
});
newTabBackgroundBaseAuto.addEventListener("change", () => {
    newTabBackgroundBaseColor.disabled = newTabBackgroundBaseAuto.checked;
    updateNewTabBackground("baseColor", newTabBackgroundBaseAuto.checked ? "" : newTabBackgroundBaseColor.value.toLowerCase());
});
newTabBackgroundEnabled.addEventListener("change", () => updateNewTabBackground("enabled", newTabBackgroundEnabled.checked));
newTabBackgroundPattern.addEventListener("change", () => {
    if (!SUPPORTED_NEW_TAB_PATTERNS.has(newTabBackgroundPattern.value))
        return;
    updateNewTabBackground("pattern", newTabBackgroundPattern.value);
    renderedBackgroundControlPattern = "";
    renderBackgroundControls({ preserveFocused: false });
});
newTabBackgroundResetControls.addEventListener("click", () => {
    const background = currentNewTabBackground();
    const controls = { ...normalizeBackgroundControls(background.controls) };
    delete controls[background.pattern];
    APPEARANCE.newTabBackground = { ...background, controls };
    renderedBackgroundControlPattern = "";
    saveAppearance();
    renderBackgroundControls({ preserveFocused: false });
});
newTabBackgroundAutoColor.addEventListener("change", () => {
    newTabBackgroundColor.disabled = newTabBackgroundAutoColor.checked;
    updateNewTabBackground("color", newTabBackgroundAutoColor.checked ? "" : newTabBackgroundColor.value.toLowerCase());
});
newTabBackgroundColor.addEventListener("change", () => updateNewTabBackground("color", newTabBackgroundColor.value.toLowerCase()));
newTabBackgroundIntensity.addEventListener("input", () => { newTabBackgroundIntensityValue.value = gainLabel(Number(newTabBackgroundIntensity.value)); });
newTabBackgroundIntensity.addEventListener("change", () => updateNewTabBackground("intensity", rawFromGain(Number(newTabBackgroundIntensity.value), BACKGROUND_GAIN_BASELINES.intensity)));
newTabBackgroundSize.addEventListener("input", () => { newTabBackgroundSizeValue.value = gainLabel(Number(newTabBackgroundSize.value)); });
newTabBackgroundSize.addEventListener("change", () => updateNewTabBackground("size", rawFromGain(Number(newTabBackgroundSize.value), BACKGROUND_GAIN_BASELINES.size)));

document.addEventListener("WebUIMessage", event => {
    if (event.detail.name === "loadFeatures") {
        loadFeatures(event.detail.data);
    } else if (event.detail.name === "loadSettings") {
        loadSettings(event.detail.data);
    }
});
