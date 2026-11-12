const tabLayoutGroup = document.querySelector("#tab-layout-group");
const tabLayoutInputs = tabLayoutGroup.querySelectorAll('input[name="tab-layout"]');
const verticalTabsExpandOnHover = document.querySelector("#vertical-tabs-expand-on-hover");
const verticalTabsPosition = document.querySelector("#vertical-tabs-position");
const tabStackPresentation = document.querySelector("#tab-stack-presentation");
const automaticHibernationPolicy = document.querySelector("#automatic-hibernation-policy");
const automaticHibernationTimeout = document.querySelector("#automatic-hibernation-timeout");
const tabAudioPolicy = document.querySelector("#tab-audio-policy");
const tabBehaviorControls = [
    ["show-tab-close-button", "showTabCloseButton", "checked"],
    ["tab-close-button-policy", "tabCloseButtonPolicy", "value"],
    ["tab-close-button-side", "tabCloseButtonSide", "value"],
    ["tab-overflow-mode", "tabOverflowMode", "value"],
    ["active-tab-minimum-width", "activeTabMinimumWidth", "value"],
    ["compact-tab-style", "compactTabStyle", "checked"],
    ["stacking-enabled", "stackingEnabled", "checked"],
    ["stacking-drop-delay", "stackingDropDelayMs", "value"],
    ["open-new-tabs-in-current-stack", "openNewTabsInCurrentStack", "checked"],
    ["new-tab-position", "newTabPosition", "value"],
    ["duplicate-tab-position", "duplicateTabPosition", "value"],
    ["open-links-in-background", "openLinksInBackground", "checked"],
    ["focus-page-on-new-tab", "focusPageOnNewTab", "checked"],
    ["activate-related-tab-on-close", "activateRelatedTabOnClose", "checked"],
    ["close-tab-activation-policy", "closeTabActivationPolicy", "value"],
    ["keep-window-open-on-last-tab", "keepWindowOpenOnLastTab", "checked"],
    ["confirm-close-tabs", "confirmCloseTabs", "checked"],
    ["confirm-close-tab-threshold", "confirmCloseTabThreshold", "value"],
    ["leaf-double-click-action", "leafDoubleClickAction", "value"],
];

let TAB_SETTINGS = {};
let customHibernationDraft = null;

const loadFeatures = features => {
    // Without vertical tabs, there is no choice of tab layout to make.
    tabLayoutGroup.classList.toggle("hidden", !features?.verticalTabs);
    if (!features?.verticalTabs) {
        verticalTabsExpandOnHover.parentElement.classList.add("hidden");
        verticalTabsPosition.parentElement.classList.add("hidden");
    }
};

const updateVerticalTabsDependentSettings = () => {
    const verticalTabsEnabled = !!TAB_SETTINGS.verticalTabsEnabled && !tabLayoutGroup.classList.contains("hidden");
    verticalTabsExpandOnHover.parentElement.classList.toggle("hidden", !verticalTabsEnabled);
    // With everything in the sidebar, the sidebar is always on the left.
    verticalTabsPosition.parentElement.classList.toggle(
        "hidden",
        !verticalTabsEnabled || !!TAB_SETTINGS.everythingInSidebar
    );
};

const tabLayout = () => {
    if (!TAB_SETTINGS.verticalTabsEnabled) return "horizontal";
    return TAB_SETTINGS.everythingInSidebar ? "sidebar" : "vertical";
};

const loadSettings = settings => {
    if (!Object.hasOwn(settings, "tabs")) {
        return;
    }

    TAB_SETTINGS = settings.tabs || {};

    const layout = tabLayout();
    for (const input of tabLayoutInputs) input.checked = input.value === layout;
    verticalTabsExpandOnHover.checked = !!TAB_SETTINGS.verticalTabsExpandOnHover;
    verticalTabsPosition.value = TAB_SETTINGS.verticalTabsPosition || "left";
    tabStackPresentation.value = TAB_SETTINGS.tabStackPresentation || "two-level";
    tabAudioPolicy.value = TAB_SETTINGS.audioPolicy || "play-all";
    const timeout = String(TAB_SETTINGS.automaticHibernationTimeoutMinutes || 240);
    const enabled = !!TAB_SETTINGS.automaticHibernationEnabled;
    const preset = ["480", "240", "60"].includes(timeout);
    let customOption = [...automaticHibernationPolicy.options].find(option => option.value === "custom");
    if (customOption) customOption.textContent = `Custom (${timeout} minutes)`;
    if (enabled && !preset) {
        if (!customOption) {
            customOption = document.createElement("option");
            customOption.value = "custom";
            automaticHibernationPolicy.append(customOption);
        }
        customOption.textContent = `Custom (${timeout} minutes)`;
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
    updateVerticalTabsDependentSettings();
};

function saveTabSettings() {
    ladybird.sendMessage("setTabSettings", TAB_SETTINGS);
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
                control.setCustomValidity("Enter a whole number from 60 to 480 pixels.");
                control.reportValidity();
                return;
            }
            if (id === "stacking-drop-delay" && (!Number.isInteger(value) || value < 100 || value > 2000)) {
                control.setCustomValidity("Enter a whole number from 100 to 2000 milliseconds.");
                control.reportValidity();
                return;
            }
            if (id === "confirm-close-tab-threshold" && (!Number.isInteger(value) || value < 1 || value > 9999)) {
                control.setCustomValidity("Enter a whole number from 1 to 9999.");
                control.reportValidity();
                return;
            }
            control.setCustomValidity("");
            TAB_SETTINGS[key] = ["activeTabMinimumWidth", "stackingDropDelayMs", "confirmCloseTabThreshold"].includes(key) ? value : control.value;
        }
        saveTabSettings();
    });
}

for (const input of tabLayoutInputs) {
    input.addEventListener("change", () => {
        if (!input.checked) return;
        TAB_SETTINGS.verticalTabsEnabled = input.value !== "horizontal";
        TAB_SETTINGS.everythingInSidebar = input.value === "sidebar";
        updateVerticalTabsDependentSettings();
        saveTabSettings();
    });
}

verticalTabsExpandOnHover.addEventListener("change", () => {
    TAB_SETTINGS.verticalTabsExpandOnHover = verticalTabsExpandOnHover.checked;
    saveTabSettings();
});

verticalTabsPosition.addEventListener("change", () => {
    TAB_SETTINGS.verticalTabsPosition = verticalTabsPosition.value;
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
        automaticHibernationTimeout.setCustomValidity("Enter a whole number from 1 to 10080 minutes.");
        automaticHibernationTimeout.reportValidity();
        return;
    }
    automaticHibernationTimeout.setCustomValidity("");
    customHibernationDraft = null;
    TAB_SETTINGS.automaticHibernationEnabled = true;
    TAB_SETTINGS.automaticHibernationTimeoutMinutes = value;
    const option = [...automaticHibernationPolicy.options].find(item => item.value === "custom");
    if (option) option.textContent = `Custom (${value} minutes)`;
    automaticHibernationPolicy.value = "custom";
    saveTabSettings();
});

document.addEventListener("WebUIMessage", event => {
    if (event.detail.name === "loadFeatures") {
        loadFeatures(event.detail.data);
    } else if (event.detail.name === "loadSettings") {
        loadSettings(event.detail.data);
    }
});
