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
const compactTabTitles = document.querySelector("#compact-tab-titles");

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
    compactTabTitles.checked = !!APPEARANCE.compactTabTitles;
};

function saveAppearance() {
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

compactTabTitles.addEventListener("change", () => {
    APPEARANCE.compactTabTitles = compactTabTitles.checked;
    saveAppearance();
});

document.addEventListener("WebUIMessage", event => {
    if (event.detail.name === "loadFeatures") {
        loadFeatures(event.detail.data);
    } else if (event.detail.name === "loadSettings") {
        loadSettings(event.detail.data);
    }
});
