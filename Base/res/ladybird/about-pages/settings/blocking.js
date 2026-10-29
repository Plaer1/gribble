const contentBlockerLists = document.querySelector("#content-blocker-lists");
const languageLists = document.querySelector("#language-content-blocker-lists");
const updateLists = document.querySelector("#update-content-blocker-lists");
const addFilterList = document.querySelector("#add-filter-list");
const addFilterListForm = document.querySelector("#add-filter-list-form");
const subscriptionUrl = document.querySelector("#custom-content-blocker-subscription-url");
const addSubscription = document.querySelector("#add-content-blocker-subscription");
const subscriptionStatus = document.querySelector("#custom-content-blocker-subscription-status");
const localListPicker = document.querySelector("#local-content-blocker-list-picker");
const importLocalList = document.querySelector("#import-local-content-blocker-list");
const localListStatus = document.querySelector("#local-content-blocker-list-status");
const disabledSitesSection = document.querySelector("#content-blocker-disabled-sites-section");
const disabledSites = document.querySelector("#content-blocker-disabled-sites");
const customFilters = document.querySelector("#custom-content-blocker-filters");
const saveCustomFilters = document.querySelector("#save-custom-content-blocker-filters");
const customFiltersStatus = document.querySelector("#custom-content-blocker-filters-status");
const enableContentBlocking = document.querySelector("#enable-content-blocking");
const dynamicRules = document.querySelector("#dynamic-content-blocking-rules");
const saveDynamicRules = document.querySelector("#save-dynamic-content-blocking-rules");
const dynamicRulesStatus = document.querySelector("#dynamic-content-blocking-rules-status");
const requestLogEnabled = document.querySelector("#content-blocking-log-enabled");
const requestLogStatus = document.querySelector("#content-blocking-log-status");
const requestLogSummary = document.querySelector("#content-blocking-log-summary");
const requestLogEntries = document.querySelector("#content-blocking-log-entries");
const refreshRequestLog = document.querySelector("#refresh-content-blocking-log");
const clearRequestLog = document.querySelector("#clear-content-blocking-log");
const loadMoreRequestLog = document.querySelector("#load-more-content-blocking-log");

const maximumCustomFilterSize = 4 * 1024 * 1024;
const maximumDynamicRulesSize = 1024 * 1024;

let updateTimer;
let savedCustomFilters = "";
let savedDynamicRules = "";
let nextDynamicRulesRequestId = 1;
let nextRequestLogRequestId = 1;
let requestLogCursor = null;
let activeRequestLogRequest = null;

function loadRequestLog(reset = true) {
    const requestId = nextRequestLogRequestId++;
    const cursor = reset ? null : requestLogCursor;
    activeRequestLogRequest = { requestId, reset };
    ladybird.sendMessage("loadContentBlockingLog", { requestId, cursor, limit: 100 });
}

function createRequestLogRow(entry) {
    const row = document.createElement("div");
    row.className = "description";
    const summary = document.createElement("div");
    summary.textContent = `${entry.action} · ${entry.type} · ${entry.destination}`;
    row.append(summary);
    const details = document.createElement("div");
    details.textContent = [
        entry.source ? `From ${entry.source}` : "",
        entry.filter ? `Filter ${entry.filter}` : "",
        entry.tabId ? `Tab ${entry.tabId}` : "",
        `Policy generation ${entry.generation}`,
    ].filter(Boolean).join(" · ");
    row.append(details);
    return row;
}

function createListRow(list, removable = false) {
    const row = document.querySelector("#filter-list-row").content.firstElementChild.cloneNode(true);
    const toggle = row.querySelector("input");
    const label = row.querySelector("label");
    const labelText = row.querySelector(".label");
    const details = row.querySelector(".description");

    const id = `content-blocker-list-${list.identifier}`;
    const name = list.name ?? list.url;

    toggle.id = id;
    label.htmlFor = id;
    labelText.textContent = name;

    // A list added by the user has no description of its own, so it is described by where it comes from.
    details.textContent = list.description || (list.url ? new URL(list.url).host : "Local file");
    if (list.catalogSources?.length) {
        details.textContent += ` · Sources: ${list.catalogSources.join(", ")}`;
    }
    if (list.lastUpdateError) {
        details.textContent += ` · Update failed: ${list.lastUpdateError}`;
    }

    toggle.checked = list.enabled;
    toggle.addEventListener("change", () => {
        ladybird.sendMessage("setContentBlockerListEnabled", { identifier: list.identifier, enabled: toggle.checked });
    });

    const remove = row.querySelector("button");
    if (removable) {
        remove.setAttribute("aria-label", `Remove ${name}`);
        remove.addEventListener("click", () => ladybird.sendMessage("removeContentBlockerList", list.identifier));
    } else {
        remove.remove();
    }

    return row;
}

function createDisabledSiteRow(site) {
    const row = document.createElement("div");

    const tile = document.createElement("span");
    tile.className = "letter-tile";
    tile.setAttribute("aria-hidden", "true");
    tile.textContent = site.charAt(0).toUpperCase();

    const name = document.createElement("span");
    name.className = "item-name";
    name.textContent = site;

    const turnBackOn = document.createElement("button");
    turnBackOn.className = "link-button";
    turnBackOn.textContent = "Turn back on";
    turnBackOn.setAttribute("aria-label", `Turn content blocking back on for ${site}`);
    turnBackOn.addEventListener("click", () => {
        ladybird.sendMessage("setContentBlockerEnabledForSite", { site, enabled: true });
    });

    row.append(tile, name, turnBackOn);
    return row;
}

function loadSettings(settings) {
    if (Object.hasOwn(settings, "contentBlockers")) {
        const contentBlockers = settings.contentBlockers;
        enableContentBlocking.checked = contentBlockers.enabled;

        if (customFilters.value === savedCustomFilters) {
            customFilters.value = contentBlockers.customFilters;
        }

        savedCustomFilters = contentBlockers.customFilters;

        if (dynamicRules.value === savedDynamicRules) {
            dynamicRules.value = contentBlockers.dynamicRules ?? "";
        }
        savedDynamicRules = contentBlockers.dynamicRules ?? "";

        const sites = [...(contentBlockers.disabledSites ?? [])].sort();
        disabledSites.replaceChildren(...sites.map(createDisabledSiteRow));
        disabledSitesSection.hidden = sites.length === 0;
    }

    if (Object.hasOwn(settings, "contentBlockerLists")) {
        contentBlockerLists.replaceChildren();
        languageLists.replaceChildren();

        for (const list of settings.contentBlockerLists) {
            const container = list.builtIn && list.languageSpecific ? languageLists : contentBlockerLists;
            container.append(createListRow(list, !list.builtIn));
        }
    }

    if (Object.hasOwn(settings, "contentBlockerListUpdateInProgress")) {
        updateLists.disabled = settings.contentBlockerListUpdateInProgress;
        updateLists.innerText = settings.contentBlockerListUpdateInProgress ? "Updating…" : "Update enabled lists";

        clearInterval(updateTimer);
        if (settings.contentBlockerListUpdateInProgress) {
            updateTimer = setInterval(() => ladybird.sendMessage("refreshSettings"), 1000);
        }
    }

    if (Object.hasOwn(settings, "contentBlockers")) {
        requestLogEnabled.checked = settings.contentBlockers.requestLogEnabled === true;
        loadRequestLog(true);
    }
}

addFilterList.addEventListener("click", () => {
    addFilterListForm.hidden = !addFilterListForm.hidden;
    addFilterList.setAttribute("aria-expanded", String(!addFilterListForm.hidden));
    if (!addFilterListForm.hidden) subscriptionUrl.focus();
});

enableContentBlocking.addEventListener("change", () => {
    ladybird.sendMessage("setContentBlockerEnabled", enableContentBlocking.checked);
});

addSubscription.addEventListener("click", () => {
    if (!subscriptionUrl.reportValidity() || subscriptionUrl.value.length === 0) {
        return;
    }
    const url = new URL(subscriptionUrl.value);
    if (url.protocol !== "http:" && url.protocol !== "https:") {
        subscriptionStatus.innerText = "Enter an HTTP or HTTPS URL.";
        return;
    }
    ladybird.sendMessage("addCustomContentBlockerSubscription", subscriptionUrl.value);
    subscriptionUrl.value = "";
});

updateLists.addEventListener("click", () => {
    ladybird.sendMessage("updateContentBlockerLists");
});

importLocalList.addEventListener("click", () => localListPicker.click());
localListPicker.addEventListener("change", async () => {
    const file = localListPicker.files[0];
    if (!file) {
        return;
    }
    if (file.size > 64 * 1024 * 1024) {
        localListStatus.innerText = "The selected list is larger than 64 MiB.";
        localListPicker.value = "";
        return;
    }
    const data = {
        name: file.name,
        contents: await file.text(),
    };
    // IPC's JSON serializer uses six-byte escapes for carriage returns and form feeds.
    const serialized = JSON.stringify(data, (_, value) =>
        typeof value === "string" ? value.replace(/[\r\f]/g, "\0") : value
    );
    // Leave room for the IPC message headers and method name.
    const maximumPayloadSize = 64 * 1024 * 1024 - 1024;
    if (
        serialized.length > maximumPayloadSize ||
        new TextEncoder().encode(serialized).byteLength > maximumPayloadSize
    ) {
        localListStatus.innerText = "The encoded list is too large to import.";
        localListPicker.value = "";
        return;
    }
    ladybird.sendMessage("importLocalContentBlockerList", data);
    localListPicker.value = "";
});

saveCustomFilters.addEventListener("click", () => {
    if (new TextEncoder().encode(customFilters.value).byteLength > maximumCustomFilterSize) {
        customFiltersStatus.innerText = "Custom filters must be 4 MiB or smaller.";
        customFilters.focus();
        return;
    }
    ladybird.sendMessage("setCustomContentBlockerFilters", customFilters.value);
    customFiltersStatus.innerText = "Saved";
});

saveDynamicRules.addEventListener("click", () => {
    if (new TextEncoder().encode(dynamicRules.value).byteLength > maximumDynamicRulesSize) {
        dynamicRulesStatus.innerText = "Dynamic rules must be 1 MiB or smaller.";
        dynamicRules.focus();
        return;
    }
    dynamicRulesStatus.innerText = "Validating…";
    ladybird.sendMessage("setDynamicContentBlockingRules", { requestId: nextDynamicRulesRequestId++, rules: dynamicRules.value });
});

requestLogEnabled.addEventListener("change", () => {
    const requestId = nextRequestLogRequestId++;
    requestLogStatus.textContent = "Updating…";
    ladybird.sendMessage("setContentBlockingLogEnabled", { requestId, enabled: requestLogEnabled.checked });
});

refreshRequestLog.addEventListener("click", () => loadRequestLog(true));
loadMoreRequestLog.addEventListener("click", () => loadRequestLog(false));
clearRequestLog.addEventListener("click", () => {
    const requestId = nextRequestLogRequestId++;
    requestLogStatus.textContent = "Clearing…";
    ladybird.sendMessage("clearContentBlockingLog", { requestId });
});

document.addEventListener("WebUIMessage", event => {
    if (event.detail.name === "loadSettings") {
        loadSettings(event.detail.data);
    } else if (event.detail.name === "contentBlockerResult") {
        const result = event.detail.data;
        const status = result.operation === "subscription" ? subscriptionStatus : localListStatus;
        status.innerText = result.message;
    } else if (event.detail.name === "dynamicContentBlockingRulesResult") {
        const result = event.detail.data;
        dynamicRulesStatus.innerText = result.message;
        if (result.success) {
            savedDynamicRules = result.rules;
        }
    } else if (event.detail.name === "contentBlockingLogPage") {
        const result = event.detail.data;
        if (!activeRequestLogRequest || result.requestId !== activeRequestLogRequest.requestId) return;
        if (!result.success) {
            requestLogStatus.textContent = result.message || "Unable to load request log.";
            return;
        }
        if (activeRequestLogRequest.reset) requestLogEntries.replaceChildren();
        for (const entry of result.entries ?? []) requestLogEntries.append(createRequestLogRow(entry));
        while (requestLogEntries.children.length > 300) requestLogEntries.firstElementChild.remove();
        requestLogCursor = result.nextCursor ?? null;
        loadMoreRequestLog.hidden = !result.hasMore;
        requestLogSummary.textContent = `${result.entryCount ?? requestLogEntries.children.length} retained entries · ${result.dropped ?? 0} events omitted by transport limits${result.hasGap ? " · older entries were evicted" : ""}`;
        requestLogStatus.textContent = result.enabled ? "Recording is on for this browsing session." : "Recording is off.";
        activeRequestLogRequest = null;
    } else if (event.detail.name === "contentBlockingLogResult") {
        const result = event.detail.data;
        requestLogStatus.textContent = result.message || (result.success ? "Request log updated." : "Unable to update request log.");
        if (!result.success) return;
        if (Object.hasOwn(result, "enabled")) requestLogEnabled.checked = result.enabled;
        loadRequestLog(true);
    }
});
