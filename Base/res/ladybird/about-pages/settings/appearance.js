const showMenuBar = document.querySelector("#show-menu-bar");
const showMenuBarGroup = document.querySelector("#show-menu-bar-group");
const showBookmarksBar = document.querySelector("#show-bookmarks-bar");
const bookmarksBarOnlyOnNewTab = document.querySelector("#bookmarks-bar-only-on-new-tab");
const interfaceTheme = document.querySelector("#interface-theme");
const websiteColorScheme = document.querySelector("#website-color-scheme");
const colorTheme = document.querySelector("#color-theme");
const browserUIFontFamily = document.querySelector("#browser-ui-font-family");
const browserUIFontSize = document.querySelector("#browser-ui-font-size");
const browserUIDensity = document.querySelector("#browser-ui-density");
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
const DEFAULT_NEW_TAB_BACKGROUND = Object.freeze({ baseColor: "", enabled: false, pattern: "none", color: "", intensity: 0.65, size: 1 });
const SUPPORTED_NEW_TAB_PATTERNS = new Set(["none", "dots", "clanker-routefield", "clanker-kene-weave", "clanker-gem-drift", "clanker-emoji-drift", "clanker-matrix-rain", "clanker-emoji-rain", "clanker-blueprint", "synapse", "rain", "constellations", "perlin-flow", "petals", "sparkles", "embers"]);

function segmentedValue(control) {
    return control.querySelector("input:checked")?.value;
}

function setSegmentedValue(control, value) {
    for (const input of control.querySelectorAll("input")) input.checked = input.value === value;
}

let APPEARANCE = {};
let AVAILABLE_BROWSER_FONT_FAMILIES = [];

const loadFeatures = features => {
    showMenuBarGroup.classList.toggle("hidden", !features?.menuBar);
};

const loadSettings = settings => {
    if (!Object.hasOwn(settings, "appearance")) {
        return;
    }

    APPEARANCE = settings.appearance || {};

    showMenuBar.checked = !!APPEARANCE.showMenuBar;
    showBookmarksBar.value = APPEARANCE.showBookmarksBar || "never";
    bookmarksBarOnlyOnNewTab.checked = !!APPEARANCE.bookmarksBarOnlyOnNewTab;
    setSegmentedValue(interfaceTheme, APPEARANCE.interfaceTheme || "system");
    setSegmentedValue(websiteColorScheme, APPEARANCE.websiteColorScheme || "system");
    setSegmentedValue(colorTheme, APPEARANCE.colorTheme || "neutral");
    if (Object.hasOwn(settings, "availableBrowserFontFamilies")) {
        const families = settings.availableBrowserFontFamilies;
        AVAILABLE_BROWSER_FONT_FAMILIES = Array.isArray(families) ? families.filter(family => typeof family === "string") : [];
    }
    const selectedFamily = APPEARANCE.browserFontFamily || "";
    if (Object.hasOwn(settings, "availableBrowserFontFamilies") || browserUIFontFamily.options.length === 0) {
        browserUIFontFamily.replaceChildren(new Option("System default", ""));
        for (const family of AVAILABLE_BROWSER_FONT_FAMILIES) browserUIFontFamily.add(new Option(family, family));
        if (selectedFamily && !AVAILABLE_BROWSER_FONT_FAMILIES.includes(selectedFamily)) browserUIFontFamily.add(new Option(`${selectedFamily} (unavailable; using fallback)`, selectedFamily));
    }
    browserUIFontFamily.value = selectedFamily;
    browserUIFontSize.value = APPEARANCE.browserFontSize ? String(APPEARANCE.browserFontSize) : "";
    browserUIDensity.value = APPEARANCE.density || "regular";
    chromeRoundness.value = String(Number.isInteger(APPEARANCE.chromeRoundness) ? APPEARANCE.chromeRoundness : 50);
    chromeRoundnessRange.value = chromeRoundness.value;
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
    newTabBackgroundIntensity.value = String(background.intensity ?? 0.65);
    newTabBackgroundIntensityValue.value = Number(newTabBackgroundIntensity.value).toFixed(2);
    newTabBackgroundSize.value = String(background.size ?? 1);
    newTabBackgroundSizeValue.value = `${Number(newTabBackgroundSize.value).toFixed(2)}×`;
};

function saveAppearance() {
    // An explicit Appearance edit establishes the new canonical background setting.
    APPEARANCE.newTabBackground ||= { ...DEFAULT_NEW_TAB_BACKGROUND };
    ladybird.sendMessage("setAppearance", APPEARANCE);
}

showMenuBar.addEventListener("change", () => {
    APPEARANCE.showMenuBar = showMenuBar.checked;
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
    APPEARANCE.colorTheme = segmentedValue(colorTheme);
    saveAppearance();
});

websiteColorScheme.addEventListener("change", () => {
    APPEARANCE.websiteColorScheme = segmentedValue(websiteColorScheme);
    saveAppearance();
});

browserUIFontFamily.addEventListener("change", () => {
    APPEARANCE.browserFontFamily = browserUIFontFamily.value;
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

chromeRoundness.addEventListener("input", () => { chromeRoundnessRange.value = chromeRoundness.value; });
chromeRoundnessRange.addEventListener("input", () => { chromeRoundness.value = chromeRoundnessRange.value; });
chromeRoundnessRange.addEventListener("change", () => chromeRoundness.dispatchEvent(new Event("change", { bubbles: true })));
chromeRoundness.addEventListener("change", () => {
    if (chromeRoundness.value.trim() === "" || !chromeRoundness.checkValidity()) return;
    const value = Number(chromeRoundness.value);
    if (!Number.isInteger(value) || value < 0 || value > 100) return;
    APPEARANCE.chromeRoundness = value;
    saveAppearance();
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
    if (SUPPORTED_NEW_TAB_PATTERNS.has(newTabBackgroundPattern.value)) updateNewTabBackground("pattern", newTabBackgroundPattern.value);
});
newTabBackgroundAutoColor.addEventListener("change", () => {
    newTabBackgroundColor.disabled = newTabBackgroundAutoColor.checked;
    updateNewTabBackground("color", newTabBackgroundAutoColor.checked ? "" : newTabBackgroundColor.value.toLowerCase());
});
newTabBackgroundColor.addEventListener("change", () => updateNewTabBackground("color", newTabBackgroundColor.value.toLowerCase()));
newTabBackgroundIntensity.addEventListener("input", () => { newTabBackgroundIntensityValue.value = Number(newTabBackgroundIntensity.value).toFixed(2); });
newTabBackgroundIntensity.addEventListener("change", () => updateNewTabBackground("intensity", Number(newTabBackgroundIntensity.value)));
newTabBackgroundSize.addEventListener("input", () => { newTabBackgroundSizeValue.value = `${Number(newTabBackgroundSize.value).toFixed(2)}×`; });
newTabBackgroundSize.addEventListener("change", () => updateNewTabBackground("size", Number(newTabBackgroundSize.value)));

document.addEventListener("WebUIMessage", event => {
    if (event.detail.name === "loadFeatures") {
        loadFeatures(event.detail.data);
    } else if (event.detail.name === "loadSettings") {
        loadSettings(event.detail.data);
    }
});
