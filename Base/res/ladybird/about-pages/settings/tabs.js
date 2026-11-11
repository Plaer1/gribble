const tabLayoutGroup = document.querySelector("#tab-layout-group");
const tabLayoutInputs = tabLayoutGroup.querySelectorAll('input[name="tab-layout"]');
const verticalTabsExpandOnHover = document.querySelector("#vertical-tabs-expand-on-hover");
const verticalTabsPosition = document.querySelector("#vertical-tabs-position");
const tabStackPresentation = document.querySelector("#tab-stack-presentation");
const automaticHibernationEnabled = document.querySelector("#automatic-hibernation-enabled");
const automaticHibernationTimeout = document.querySelector("#automatic-hibernation-timeout");

let TAB_SETTINGS = {};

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
    automaticHibernationEnabled.checked = !!TAB_SETTINGS.automaticHibernationEnabled;
    const timeout = String(TAB_SETTINGS.automaticHibernationTimeoutMinutes || 240);
    // A custom interval set elsewhere is shown as its own choice rather than silently replaced.
    if (![...automaticHibernationTimeout.options].some(option => option.value === timeout)) {
        const option = document.createElement("option");
        option.value = timeout;
        option.textContent = `${timeout} minutes (custom)`;
        automaticHibernationTimeout.append(option);
    }
    automaticHibernationTimeout.value = timeout;
    automaticHibernationTimeout.disabled = !automaticHibernationEnabled.checked;
    updateVerticalTabsDependentSettings();
};

function saveTabSettings() {
    ladybird.sendMessage("setTabSettings", TAB_SETTINGS);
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

automaticHibernationEnabled.addEventListener("change", () => {
    TAB_SETTINGS.automaticHibernationEnabled = automaticHibernationEnabled.checked;
    automaticHibernationTimeout.disabled = !automaticHibernationEnabled.checked;
    saveTabSettings();
});

automaticHibernationTimeout.addEventListener("change", () => {
    TAB_SETTINGS.automaticHibernationTimeoutMinutes = Number(automaticHibernationTimeout.value);
    saveTabSettings();
});

document.addEventListener("WebUIMessage", event => {
    if (event.detail.name === "loadFeatures") {
        loadFeatures(event.detail.data);
    } else if (event.detail.name === "loadSettings") {
        loadSettings(event.detail.data);
    }
});
