const startupMode = document.querySelector("#startup-mode");
const startupHomepage = document.querySelector("#startup-homepage");
const startupStartPage = document.querySelector("#startup-start-page");
const startupPages = document.querySelector("#startup-pages");
const startupPagesError = document.querySelector("#startup-pages-error");
const lazyRestoreTabs = document.querySelector("#lazy-restore-tabs");
const newTabPageMode = document.querySelector("#new-tab-page-mode");
const specificNewTabPageURL = document.querySelector("#specific-new-tab-page-url");
const startupSettings = { startupURLs: [] };

function updateStartupVisibility() {
    document.querySelector("#startup-homepage-row").classList.toggle("hidden", startupMode.value !== "homepage");
    document.querySelector("#startup-start-page-row").classList.toggle("hidden", startupMode.value !== "start-page");
    document.querySelector("#startup-specific-pages-row").classList.toggle("hidden", startupMode.value !== "specific-pages");
    document.querySelector("#specific-new-tab-page-row").classList.toggle("hidden", newTabPageMode.value !== "specific");
}

function saveStartupSettings() {
    ladybird.sendMessage("setStartupSettings", startupSettings);
}

function loadSettings(settings) {
    if (!settings.startup) return;
    Object.assign(startupSettings, settings.startup);
    startupMode.value = startupSettings.mode || "start-page";
    startupHomepage.value = startupSettings.homepageURL || "about:newtab";
    startupStartPage.value = startupSettings.startPageURL || "about:newtab";
    startupPages.value = (startupSettings.startupURLs || []).join("\n");
    lazyRestoreTabs.checked = startupSettings.lazyRestoreTabs !== false;
    newTabPageMode.value = startupSettings.newTabPageMode || (settings.newTabPageURL === "about:blank" ? "blank" : settings.newTabPageURL === "about:newtab" ? "dashboard" : "specific");
    specificNewTabPageURL.value = startupSettings.specificNewTabPageURL || (newTabPageMode.value === "specific" ? settings.newTabPageURL || "" : "");
    updateStartupVisibility();
}

startupMode.addEventListener("change", () => {
    startupSettings.mode = startupMode.value;
    updateStartupVisibility();
    saveStartupSettings();
});

for (const [control, key] of [[startupHomepage, "homepageURL"], [startupStartPage, "startPageURL"]]) {
    control.addEventListener("change", () => {
        control.classList.remove("error");
        if (control.value.length > 4096 || !containsValidURL(control)) { control.classList.add("error"); return; }
        startupSettings[key] = control.value;
        saveStartupSettings();
    });
}

startupPages.addEventListener("change", () => {
    startupPagesError.classList.add("hidden");
    const urls = startupPages.value.split(/\r?\n/).map(value => value.trim()).filter(Boolean);
    if (urls.length > 32 || urls.some(value => { try { return value.length > 4096 || !new URL(value); } catch { return true; } })) {
        startupPagesError.textContent = uiText("Enter up to 32 valid URLs, one per line.");
        startupPagesError.classList.remove("hidden");
        return;
    }
    startupSettings.startupURLs = urls;
    saveStartupSettings();
});

lazyRestoreTabs.addEventListener("change", () => {
    startupSettings.lazyRestoreTabs = lazyRestoreTabs.checked;
    saveStartupSettings();
});

newTabPageMode.addEventListener("change", () => {
    startupSettings.newTabPageMode = newTabPageMode.value;
    updateStartupVisibility();
    saveStartupSettings();
});

specificNewTabPageURL.addEventListener("change", () => {
    specificNewTabPageURL.classList.remove("error");
    if (specificNewTabPageURL.value.length > 4096 || !containsValidURL(specificNewTabPageURL)) { specificNewTabPageURL.classList.add("error"); return; }
    startupSettings.specificNewTabPageURL = specificNewTabPageURL.value;
    saveStartupSettings();
});

document.querySelector("#browser-import").addEventListener("click", event => {
    if (event.isTrusted) ladybird.sendMessage("importBrowserData", {});
});

document.addEventListener("WebUIMessage", event => {
    if (event.detail.name === "loadFeatures")
        document.querySelector("#browser-import-row").classList.toggle("hidden", !event.detail.data?.browserImport);
    if (event.detail.name === "loadSettings") loadSettings(event.detail.data);
});
