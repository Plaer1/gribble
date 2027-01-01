const tabLayoutGroup = document.querySelector("#tab-layout-group");
const discardHiddenTabsAfter = document.querySelector("#discard-hidden-tabs-after");
const tabLoadPolicy = document.querySelector("#tab-load-policy");
const tabLoadThreshold = document.querySelector("#tab-load-threshold");
const tabProcesses = document.querySelector("#tab-processes");
const keepSpareWebContentProcess = document.querySelector("#keep-spare-web-content-process");
const horizontalTabMinWidthPreset = document.querySelector("#horizontal-tab-min-width-preset");
const tabBarPosition = document.querySelector("#tab-bar-position");
const tabsOnTop = document.querySelector("#tabs-on-top");
const verticalTabsExpandOnHover = document.querySelector("#vertical-tabs-expand-on-hover");
const verticalTabsExpandRow = document.querySelector("#vertical-tabs-expand-row");
const tabStackPresentation = document.querySelector("#tab-stack-presentation");
const automaticHibernationPolicy = document.querySelector("#automatic-hibernation-policy");
const automaticHibernationTimeout = document.querySelector("#automatic-hibernation-timeout");
const tabAudioPolicy = document.querySelector("#tab-audio-policy");
const tabThumbnails = document.querySelector("#show-tab-thumbnails");
const tabThumbnailHeight = document.querySelector("#tab-thumbnail-height");
const showUnreadIndicators = document.querySelector("#show-unread-indicators");
const unreadIndicatorStylePreview = document.querySelector("#unread-indicator-style-preview");
const limitTabWidth = document.querySelector("#limit-tab-width");
const maximumTabWidth = document.querySelector("#maximum-tab-width");
const maximumTabWidthRange = document.querySelector("#maximum-tab-width-range");
const tabBehaviorControls = [
    ["settings-new-window", "openSettingsInNewWindow", "checked"],
    ["show-tab-close-button", "showTabCloseButton", "checked"],
    ["reserve-tab-close-space", "reserveTabCloseSpace", "checked"],
    ["tab-inline-address-editing", "inlineAddressEditing", "checked"],
    ["tab-close-button-policy", "tabCloseButtonPolicy", "value"],
    ["tab-close-button-side", "tabCloseButtonSide", "value"],
    ["align-next-close-button", "alignNextCloseButton", "checked"],
    ["remove-tab-spacing-maximized", "removeTabSpacingMaximized", "checked"],
    ["tab-overflow-mode", "tabOverflowMode", "value"],
    ["active-tab-minimum-width", "activeTabMinimumWidth", "value"],
    ["horizontal-tab-alignment", "horizontalTabAlignment", "value"],
    ["limit-tab-width", "limitTabWidth", "checked"],
    ["maximum-tab-width", "maximumTabWidth", "value"],
    ["hide-pinned-tab-titles", "hidePinnedTabTitles", "checked"],
    ["compact-tab-style", "compactTabStyle", "checked"],
    ["stacking-enabled", "stackingEnabled", "checked"],
    ["tiling-enabled", "tilingEnabled", "checked"],
    ["stacking-drop-delay", "stackingDropDelayMs", "value"],
    ["auto-open-stack-editor", "autoOpenStackEditor", "checked"],
    ["open-new-tabs-in-current-stack", "openNewTabsInCurrentStack", "checked"],
    ["new-tab-position", "newTabPosition", "value"],
    ["duplicate-tab-position", "duplicateTabPosition", "value"],
    ["tab-load-policy", "tabLoadPolicy", "value"],
    ["tab-load-threshold", "tabLoadThreshold", "value"],
    ["open-links-in-background", "openLinksInBackground", "checked"],
    ["focus-page-on-new-tab", "focusPageOnNewTab", "checked"],
    ["activate-related-tab-on-close", "activateRelatedTabOnClose", "checked"],
    ["minimize-active-tab", "minimizeActiveTab", "checked"],
    ["close-tab-activation-policy", "closeTabActivationPolicy", "value"],
    ["keep-window-open-on-last-tab", "keepWindowOpenOnLastTab", "checked"],
    ["confirm-close-tabs", "confirmCloseTabs", "checked"],
    ["confirm-close-tab-threshold", "confirmCloseTabThreshold", "value"],
    ["leaf-double-click-action", "leafDoubleClickAction", "value"],
    ["dim-hibernated-tabs", "dimHibernatedTabs", "checked"],
    ["tab-selection-enabled", "tabSelectionEnabled", "checked"],
    ["include-active-tab-in-initial-selection", "includeActiveTabInInitialSelection", "checked"],
    ["tab-load-progress-mode", "loadProgressMode", "value"],
    ["show-tab-preview-popup", "showTabPreviewPopup", "checked"],
    ["show-tab-thumbnails", "showTabThumbnails", "checked"],
    ["tab-thumbnail-height", "tabThumbnailHeight", "value"],
    ["show-tab-cycler", "showTabCycler", "checked"],
    ["tab-cycle-order", "cycleOrder", "value"],
    ["cycler-presentation", "cyclerPresentation", "value"],
    ["show-tab-memory-usage", "showTabMemoryUsage", "checked"],
    ["inactive-tab-days", "inactiveTabDays", "value"],
    ["switch-tabs-by-scrolling", "switchTabsByScrolling", "checked"],
    ["detect-page-title-notifications", "detectPageTitleNotifications", "checked"],
    ["show-unread-indicators", "showUnreadIndicators", "checked"],
    ["unread-indicator-style", "unreadIndicatorStyle", "value"],
];

let TAB_SETTINGS = {};
let customHibernationDraft = null;
let verticalTabsAvailable = false;

const loadFeatures = features => {
    // Horizontal positions remain available even in builds without the vertical-sidebar feature.
    tabLayoutGroup.classList.remove("hidden");
    verticalTabsAvailable = !!features?.verticalTabs;
    updateVerticalTabsDependentSettings();
};

const updateVerticalTabsDependentSettings = () => {
    const position = tabBarPosition.value;
    const verticalTabsEnabled = position === "left" || position === "right";
    document.querySelector("#show-sidebar-button-group").classList.toggle("hidden", !verticalTabsAvailable || !(verticalTabsEnabled || position === "unified"));
    document.querySelector("#show-bookmarks-bar").parentElement.classList.toggle("hidden", position === "unified");
    horizontalTabMinWidthPreset.parentElement.classList.toggle("hidden", verticalTabsEnabled || position === "unified");
    verticalTabsExpandRow.classList.toggle("hidden", !verticalTabsAvailable || !verticalTabsEnabled);
};

const configuredTabBarPosition = () => {
    if (TAB_SETTINGS.everythingInSidebar) return "unified";
    if (TAB_SETTINGS.tabBarPosition) return TAB_SETTINGS.tabBarPosition;
    if (TAB_SETTINGS.verticalTabsEnabled) return TAB_SETTINGS.verticalTabsPosition || "left";
    return "top";
};

const loadSettings = settings => {
    if (!Object.hasOwn(settings, "tabs")) {
        return;
    }

    TAB_SETTINGS = settings.tabs || {};

    horizontalTabMinWidthPreset.value = TAB_SETTINGS.horizontalTabSize || "small";
    const discardMinutes = String(TAB_SETTINGS.discardHiddenTabsAfterMinutes ?? 120);
    // A value set outside this page, such as in the settings file, gets an option of its own, so the menu shows it.
    if (![...discardHiddenTabsAfter.options].some(option => option.value === discardMinutes)) {
        discardHiddenTabsAfter.add(new Option(uiText`After ${discardMinutes} minutes`, discardMinutes));
    }
    discardHiddenTabsAfter.value = discardMinutes;
    tabProcesses.value = TAB_SETTINGS.tabProcesses || "perOrigin";
    keepSpareWebContentProcess.checked = TAB_SETTINGS.keepSpareWebContentProcess ?? false;
    tabBarPosition.value = configuredTabBarPosition();
    tabsOnTop.checked = !!TAB_SETTINGS.tabsOnTop;
    verticalTabsExpandOnHover.checked = !!TAB_SETTINGS.verticalTabsExpandOnHover;
    tabStackPresentation.value = TAB_SETTINGS.tabStackPresentation || "two-level";
    tabAudioPolicy.value = TAB_SETTINGS.audioPolicy || "play-all";
    const timeout = String(TAB_SETTINGS.automaticHibernationTimeoutMinutes || 240);
    const enabled = !!TAB_SETTINGS.automaticHibernationEnabled;
    const preset = ["480", "240", "60"].includes(timeout);
    let customOption = [...automaticHibernationPolicy.options].find(option => option.value === "custom");
    if (customOption) customOption.textContent = uiText`Custom (${timeout} minutes)`;
    if (enabled && !preset) {
        if (!customOption) {
            customOption = document.createElement("option");
            customOption.value = "custom";
            automaticHibernationPolicy.append(customOption);
        }
        customOption.textContent = uiText`Custom (${timeout} minutes)`;
        automaticHibernationPolicy.value = "custom";
    } else {
        automaticHibernationPolicy.value = enabled ? timeout : "never";
    }
    automaticHibernationTimeout.value = customHibernationDraft ?? timeout;
    if (customHibernationDraft !== null) automaticHibernationPolicy.value = "custom";
    automaticHibernationTimeout.disabled = automaticHibernationPolicy.value !== "custom";
    for (const [id, key, property] of tabBehaviorControls) {
        const control = document.querySelector(`#${id}`);
        if (control) control[property] = property === "checked" ? !!TAB_SETTINGS[key] : String(TAB_SETTINGS[key] ?? control.value);
    }
    syncPairedSetting("active-tab-minimum-width", "active-tab-minimum-width-range");
    syncPairedSetting("maximum-tab-width", "maximum-tab-width-range");
    updateTabWidthControls();
    updateTabLoadControls();
    syncPairedSetting("stacking-drop-delay", "stacking-drop-delay-range");
    tabThumbnailHeight.disabled = !tabThumbnails.checked;
    updateUnreadIndicatorPreview();
    updateVerticalTabsDependentSettings();
};

function updateUnreadIndicatorPreview() {
    const selector = document.querySelector("#unread-indicator-style");
    const style = selector.value;
    selector.disabled = !showUnreadIndicators.checked;
    unreadIndicatorStylePreview.style.opacity = showUnreadIndicators.checked ? "1" : "0.45";
    unreadIndicatorStylePreview.dataset.style = style;
    const label = style === "corner" ? uiText("Corner marker") : style === "underline" ? uiText("Underline") : uiText("Dot");
    unreadIndicatorStylePreview.setAttribute("aria-label", uiText`${label} preview`);
}

function saveTabSettings() {
    ladybird.sendMessage("setTabSettings", TAB_SETTINGS);
}

function updateTabLoadControls() {
    tabLoadThreshold.disabled = tabLoadPolicy.value !== "after-threshold";
    tabLoadThreshold.setCustomValidity("");
}

tabLoadPolicy.addEventListener("change", updateTabLoadControls);

function updateTabWidthControls() {
    maximumTabWidth.disabled = maximumTabWidthRange.disabled = !limitTabWidth.checked;
}

limitTabWidth.addEventListener("change", updateTabWidthControls);

function syncPairedSetting(numberId, rangeId) {
    const number = document.querySelector(`#${numberId}`);
    const range = document.querySelector(`#${rangeId}`);
    if (number && range) range.value = number.value;
}

for (const [numberId, rangeId] of [["active-tab-minimum-width", "active-tab-minimum-width-range"], ["maximum-tab-width", "maximum-tab-width-range"], ["stacking-drop-delay", "stacking-drop-delay-range"]]) {
    const number = document.querySelector(`#${numberId}`);
    const range = document.querySelector(`#${rangeId}`);
    if (!number || !range) continue;
    number.addEventListener("input", () => { range.value = number.value; });
    range.addEventListener("input", () => { number.value = range.value; number.setCustomValidity(""); });
    range.addEventListener("change", () => number.dispatchEvent(new Event("change", { bubbles: true })));
}

for (const [id, key, property] of tabBehaviorControls) {
    const control = document.querySelector(`#${id}`);
    if (!control) continue;
    control.addEventListener("change", () => {
        if (property === "checked") {
            TAB_SETTINGS[key] = control.checked;
        } else {
            const value = Number(control.value);
            if (id === "active-tab-minimum-width" && (!Number.isInteger(value) || value < 60 || value > 480)) {
                control.setCustomValidity(uiText("Enter a whole number from 60 to 480 pixels."));
                control.reportValidity();
                return;
            }
            if (id === "maximum-tab-width" && (!Number.isInteger(value) || value < 72 || value > 1200)) {
                control.setCustomValidity(uiText("Enter a whole number from 72 to 1200 pixels."));
                control.reportValidity();
                return;
            }
            if (id === "stacking-drop-delay" && (!Number.isInteger(value) || value < 100 || value > 2000)) {
                control.setCustomValidity(uiText("Enter a whole number from 100 to 2000 milliseconds."));
                control.reportValidity();
                return;
            }
            if (id === "confirm-close-tab-threshold" && (!Number.isInteger(value) || value < 1 || value > 9999)) {
                control.setCustomValidity(uiText("Enter a whole number from 1 to 9999."));
                control.reportValidity();
                return;
            }
            if (id === "tab-load-threshold" && (!Number.isInteger(value) || value < 1 || value > 65535)) {
                control.setCustomValidity(uiText("Enter a whole number from 1 to 65535."));
                control.reportValidity();
                return;
            }
            if (id === "inactive-tab-days" && (!Number.isInteger(value) || value < 1 || value > 3650)) {
                control.setCustomValidity(uiText("Enter a whole number from 1 to 3650 days."));
                control.reportValidity();
                return;
            }
            if (id === "tab-thumbnail-height" && (!Number.isInteger(value) || value < 24 || value > 48)) {
                control.setCustomValidity(uiText("Enter a whole number from 24 to 48 pixels."));
                control.reportValidity();
                return;
            }
            control.setCustomValidity("");
            TAB_SETTINGS[key] = ["activeTabMinimumWidth", "maximumTabWidth", "stackingDropDelayMs", "confirmCloseTabThreshold", "inactiveTabDays", "tabThumbnailHeight", "tabLoadThreshold"].includes(key) ? value : control.value;
        }
        saveTabSettings();
    });
}

document.querySelector("#unread-indicator-style").addEventListener("change", updateUnreadIndicatorPreview);
showUnreadIndicators.addEventListener("change", updateUnreadIndicatorPreview);

tabThumbnails.addEventListener("change", () => {
    tabThumbnailHeight.disabled = !tabThumbnails.checked;
});

tabsOnTop.addEventListener("change", () => {
    TAB_SETTINGS.tabsOnTop = tabsOnTop.checked;
    saveTabSettings();
});

tabBarPosition.addEventListener("change", () => {
    const position = tabBarPosition.value;
    TAB_SETTINGS.tabBarPosition = position === "unified" ? "left" : position;
    TAB_SETTINGS.verticalTabsEnabled = ["left", "right", "unified"].includes(position);
    TAB_SETTINGS.verticalTabsPosition = position === "right" ? "right" : "left";
    TAB_SETTINGS.everythingInSidebar = position === "unified";
    updateVerticalTabsDependentSettings();
    saveTabSettings();
});

verticalTabsExpandOnHover.addEventListener("change", () => {
    TAB_SETTINGS.verticalTabsExpandOnHover = verticalTabsExpandOnHover.checked;
    saveTabSettings();
});

tabStackPresentation.addEventListener("change", () => {
    TAB_SETTINGS.tabStackPresentation = tabStackPresentation.value;
    saveTabSettings();
});

tabAudioPolicy.addEventListener("change", () => {
    TAB_SETTINGS.audioPolicy = tabAudioPolicy.value;
    saveTabSettings();
});

automaticHibernationPolicy.addEventListener("change", () => {
    const policy = automaticHibernationPolicy.value;
    if (policy === "never") {
        customHibernationDraft = null;
        TAB_SETTINGS.automaticHibernationEnabled = false;
        automaticHibernationTimeout.disabled = true;
        saveTabSettings();
    } else if (policy !== "custom") {
        customHibernationDraft = null;
        TAB_SETTINGS.automaticHibernationEnabled = true;
        TAB_SETTINGS.automaticHibernationTimeoutMinutes = Number(policy);
        automaticHibernationTimeout.value = policy;
        automaticHibernationTimeout.disabled = true;
        saveTabSettings();
    } else {
        // Custom is a draft until the user chooses a value. The persisted schema has only
        // enabled+minutes, so persisting 240 here would be indistinguishable from Balanced.
        customHibernationDraft = automaticHibernationTimeout.value;
        automaticHibernationTimeout.disabled = false;
    }
});

automaticHibernationTimeout.addEventListener("change", () => {
    const value = Number(automaticHibernationTimeout.value);
    if (!Number.isInteger(value) || value < 1 || value > 10080) {
        automaticHibernationTimeout.setCustomValidity(uiText("Enter a whole number from 1 to 10080 minutes."));
        automaticHibernationTimeout.reportValidity();
        return;
    }
    automaticHibernationTimeout.setCustomValidity("");
    customHibernationDraft = null;
    TAB_SETTINGS.automaticHibernationEnabled = true;
    TAB_SETTINGS.automaticHibernationTimeoutMinutes = value;
    const option = [...automaticHibernationPolicy.options].find(item => item.value === "custom");
    if (option) option.textContent = uiText`Custom (${value} minutes)`;
    automaticHibernationPolicy.value = "custom";
    saveTabSettings();
});

horizontalTabMinWidthPreset.addEventListener("change", () => {
    TAB_SETTINGS.horizontalTabSize = horizontalTabMinWidthPreset.value;
    saveTabSettings();
});

discardHiddenTabsAfter.addEventListener("change", () => {
    TAB_SETTINGS.discardHiddenTabsAfterMinutes = Number(discardHiddenTabsAfter.value);
    saveTabSettings();
});

tabProcesses.addEventListener("change", () => {
    TAB_SETTINGS.tabProcesses = tabProcesses.value;
    saveTabSettings();
});

keepSpareWebContentProcess.addEventListener("change", () => {
    TAB_SETTINGS.keepSpareWebContentProcess = keepSpareWebContentProcess.checked;
    saveTabSettings();
});

document.addEventListener("WebUIMessage", event => {
    if (event.detail.name === "loadFeatures") {
        loadFeatures(event.detail.data);
    } else if (event.detail.name === "loadSettings") {
        loadSettings(event.detail.data);
    }
});
