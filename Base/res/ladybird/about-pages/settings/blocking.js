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
const socialEmbedToggles = [...document.querySelectorAll("[data-tag]")];
const socialEmbedStatus = document.querySelector("#content-blocker-social-embed-status");
const dynamicRules = document.querySelector("#dynamic-content-blocking-rules");
const saveDynamicRules = document.querySelector("#save-dynamic-content-blocking-rules");
const dynamicRulesStatus = document.querySelector("#dynamic-content-blocking-rules-status");
const temporaryDynamicRules = document.querySelector("#temporary-dynamic-content-blocking-rules");
const requestLogEnabled = document.querySelector("#content-blocking-log-enabled");
const proceduralCosmeticStatus = document.querySelector("#content-blocking-procedural-status");
const requestLogStatus = document.querySelector("#content-blocking-log-status");
const requestLogSummary = document.querySelector("#content-blocking-log-summary");
const requestLogEntries = document.querySelector("#content-blocking-log-entries");
const refreshRequestLog = document.querySelector("#refresh-content-blocking-log");
const clearRequestLog = document.querySelector("#clear-content-blocking-log");
const loadMoreRequestLog = document.querySelector("#load-more-content-blocking-log");

const maximumCustomFilterSize = 4 * 1024 * 1024;
const maximumDynamicRulesSize = 1024 * 1024;
let requestLogPageSize = 100;

// Group the existing native-backed controls into focused views without duplicating any settings state.
function buildBlockingSettingsViews() {
    const root = document.querySelector("#tab-blocking");
    if (!root || root.dataset.viewsBuilt === "true") return;
    root.dataset.viewsBuilt = "true";

    const specs = [
        ["overview", "Overview", "Global protection and compatibility choices."],
        ["exceptions", "Site exceptions", "Sites where blocking is turned off."],
        ["lists", "Filter lists", "Choose and update trusted filter lists."],
        ["filters", "My filters", "Your saved Adblock-compatible rules."],
        ["advanced", "Dynamic rules", "Advanced rules and session-only exceptions."],
        ["log", "Request log", "Optional, session-only decision history."],
    ];
    const nav = document.createElement("nav");
    nav.className = "blocking-settings-nav";
    nav.setAttribute("aria-label", "Content blocking sections");
    nav.setAttribute("role", "tablist");
    const panels = new Map();
    const buttons = new Map();
    for (const [id, title, description] of specs) {
        const button = document.createElement("button");
        button.type = "button";
        button.id = `blocking-tab-${id}`;
        button.setAttribute("role", "tab");
        button.setAttribute("aria-controls", `blocking-panel-${id}`);
        button.setAttribute("aria-selected", "false");
        button.tabIndex = -1;
        button.textContent = title;
        nav.append(button);
        const panel = document.createElement("section");
        panel.id = `blocking-panel-${id}`;
        panel.className = "blocking-panel";
        panel.setAttribute("role", "tabpanel");
        panel.setAttribute("aria-labelledby", button.id);
        panel.hidden = true;
        const heading = document.createElement("h2");
        heading.textContent = title;
        const intro = document.createElement("p");
        intro.className = "blocking-panel-intro description";
        intro.textContent = description;
        panel.append(heading, intro);
        panels.set(id, panel);
        buttons.set(id, button);
        button.addEventListener("click", () => activateBlockingPanel(id));
        button.addEventListener("keydown", event => {
            const index = specs.findIndex(spec => spec[0] === id);
            let next = null;
            if (event.key === "ArrowRight" || event.key === "ArrowDown") next = (index + 1) % specs.length;
            if (event.key === "ArrowLeft" || event.key === "ArrowUp") next = (index + specs.length - 1) % specs.length;
            if (event.key === "Home") next = 0;
            if (event.key === "End") next = specs.length - 1;
            if (next !== null) { event.preventDefault(); const nextId = specs[next][0]; activateBlockingPanel(nextId); buttons.get(nextId).focus(); }
        });
    }

    const directCards = [...root.querySelectorAll(":scope > .card")];
    if (directCards[0]) panels.get("overview").append(directCards[0]);
    if (directCards[1]) panels.get("overview").append(directCards[1]);

    const exceptions = root.querySelector("#content-blocker-disabled-sites-section");
    const emptyExceptions = document.createElement("p");
    emptyExceptions.className = "blocking-empty-state";
    emptyExceptions.id = "content-blocker-no-disabled-sites";
    emptyExceptions.textContent = "No site exceptions. Blocking follows the global setting on every site.";
    panels.get("exceptions").append(emptyExceptions);
    if (exceptions) panels.get("exceptions").append(exceptions);

    const lists = root.querySelector(":scope > .list-section");
    const languageLists = [...root.querySelectorAll(":scope > details")].find(node => node.querySelector("summary")?.textContent.includes("language-specific"));
    const template = root.querySelector(":scope > template#filter-list-row");
    if (template) panels.get("lists").append(template);
    if (lists) panels.get("lists").append(lists);
    if (languageLists) panels.get("lists").append(languageLists);

    const customHeading = [...root.querySelectorAll(":scope > h3")].find(node => node.textContent.trim() === "Custom filters");
    if (customHeading) {
        const customCard = customHeading.nextElementSibling;
        panels.get("filters").append(customHeading);
        if (customCard) panels.get("filters").append(customCard);
    }
    const dynamicRules = [...root.querySelectorAll(":scope > details")].find(node => node.querySelector("summary")?.textContent.includes("Advanced dynamic rules"));
    if (dynamicRules) panels.get("advanced").append(dynamicRules);
    const requestLog = root.querySelector(":scope > #content-blocking-log-panel");
    if (requestLog) panels.get("log").append(requestLog);

    const logTools = document.createElement("div");
    logTools.className = "blocking-list-tools";
    const logSearchLabel = document.createElement("label");
    logSearchLabel.textContent = "Search loaded entries";
    const logSearch = document.createElement("input");
    logSearch.id = "blocking-log-search";
    logSearch.type = "search";
    logSearch.autocomplete = "off";
    logSearchLabel.append(logSearch);
    const pageSizeLabel = document.createElement("label");
    pageSizeLabel.textContent = "Rows per page";
    const pageSize = document.createElement("select");
    pageSize.id = "blocking-log-page-size";
    for (const size of [25, 50, 100]) {
        const option = document.createElement("option");
        option.value = String(size);
        option.textContent = String(size);
        if (size === requestLogPageSize) option.selected = true;
        pageSize.append(option);
    }
    pageSizeLabel.append(pageSize);
    logTools.append(logSearchLabel, pageSizeLabel);
    requestLogSummary.before(logTools);
    const filterLogEntries = () => {
        const query = logSearch.value.trim().toLocaleLowerCase();
        for (const row of requestLogEntries.children)
            row.hidden = !row.dataset.logSearch?.includes(query);
    };
    logSearch.addEventListener("input", filterLogEntries);
    pageSize.addEventListener("change", () => {
        requestLogPageSize = Number(pageSize.value);
        loadRequestLog(true);
    });
    window.filterContentBlockingLogEntries = filterLogEntries;

    const content = document.createElement("div");
    content.className = "blocking-settings-content";
    for (const [id] of specs) content.append(panels.get(id));
    root.prepend(nav);
    root.append(content);
    activateBlockingPanel("overview");
}

function activateBlockingPanel(id) {
    for (const button of document.querySelectorAll("#tab-blocking .blocking-settings-nav [role=tab]")) {
        const active = button.id === `blocking-tab-${id}`;
        button.setAttribute("aria-selected", String(active));
        button.tabIndex = active ? 0 : -1;
        document.getElementById(button.getAttribute("aria-controls")).hidden = !active;
    }
    if (id === "log") document.querySelector("#content-blocking-log-panel").open = true;
    if (id === "advanced") [...document.querySelectorAll("#tab-blocking details")].find(node => node.querySelector("summary")?.textContent.includes("Advanced dynamic rules")).open = true;
}

function addBlockingListTools() {
    const listHeading = document.querySelector("#tab-blocking .list-heading");
    const listRoot = document.querySelector("#content-blocker-lists");
    if (!listHeading || !listRoot || document.querySelector("#blocking-list-search")) return;
    const tools = document.createElement("div");
    tools.className = "blocking-list-tools";
    const searchLabel = document.createElement("label");
    searchLabel.textContent = "Find a filter list";
    const search = document.createElement("input");
    search.id = "blocking-list-search";
    search.type = "search";
    search.autocomplete = "off";
    searchLabel.append(search);
    const categoryLabel = document.createElement("label");
    categoryLabel.textContent = "Show";
    const category = document.createElement("select");
    category.id = "blocking-list-category";
    for (const [value, label] of [["all", "All lists"], ["enabled", "Enabled"], ["added", "Added by you"]]) {
        const option = document.createElement("option"); option.value = value; option.textContent = label; category.append(option);
    }
    categoryLabel.append(category);
    tools.append(searchLabel, categoryLabel);
    listHeading.after(tools);
    const apply = () => {
        const query = search.value.trim().toLocaleLowerCase();
        for (const row of [...listRoot.children, ...document.querySelector("#language-content-blocker-lists").children]) {
            const matchText = row.dataset.filterSearch?.includes(query) ?? true;
            const matchCategory = category.value === "all" || (category.value === "enabled" && row.dataset.enabled === "true") || (category.value === "added" && row.dataset.added === "true");
            row.hidden = !matchText || !matchCategory;
        }
    };
    search.addEventListener("input", apply);
    category.addEventListener("change", apply);
    window.filterBlockingListRows = apply;
}

buildBlockingSettingsViews();
addBlockingListTools();


let updateTimer;
let savedCustomFilters = "";
let savedDynamicRules = "";
let nextCustomFiltersRequestId = 1;
let pendingCustomFiltersRequest = null;
let nextDynamicRulesRequestId = 1;
let nextRequestLogRequestId = 1;
let nextLogRuleRequestId = 1;
let requestLogCursor = null;
let activeRequestLogRequest = null;
let requestLogCanCreateDynamicRule = false;
let requestLogCanCreatePermanentDynamicRule = false;
const pendingLogRulePreviews = new Map();

function loadRequestLog(reset = true) {
    const requestId = nextRequestLogRequestId++;
    const cursor = reset ? null : requestLogCursor;
    activeRequestLogRequest = { requestId, reset };
    ladybird.sendMessage("loadContentBlockingLog", { requestId, cursor, limit: requestLogPageSize });
}

function createRequestLogRow(entry) {
    const row = document.createElement("div");
    row.className = "description content-blocking-log-entry";
    row.dataset.logSearch = [entry.action, entry.type, entry.source ?? "", entry.destination, entry.filter ?? ""].join(" ").toLocaleLowerCase();
    if (typeof entry.actionHandle === "string")
        row.dataset.actionHandle = entry.actionHandle;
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

    const controls = document.createElement("div");
    controls.className = "inline-container";
    const action = document.createElement("select");
    action.setAttribute("aria-label", "Dynamic action for this request");
    for (const [value, label] of [["block", "Block"], ["allow", "Allow"], ["noop", "Noop"]]) {
        const option = document.createElement("option");
        option.value = value;
        option.textContent = label;
        action.append(option);
    }
    const review = document.createElement("button");
    review.type = "button";
    review.className = "secondary-button";
    review.textContent = "Create rule…";
    const lifetime = document.createElement("select");
    lifetime.setAttribute("aria-label", "Dynamic rule lifetime");
    for (const [value, label] of [["temporary", "This session"], ["permanent", "Profile"]]) {
        const option = document.createElement("option");
        option.value = value;
        option.textContent = label;
        if (value === "permanent" && !requestLogCanCreatePermanentDynamicRule) option.disabled = true;
        lifetime.append(option);
    }
    lifetime.value = requestLogCanCreatePermanentDynamicRule ? "permanent" : "temporary";
    review.disabled = !requestLogCanCreateDynamicRule || typeof entry.actionHandle !== "string";
    lifetime.disabled = !requestLogCanCreateDynamicRule;
    const status = document.createElement("span");
    status.className = "description";
    status.setAttribute("role", "status");
    review.addEventListener("click", () => {
        if (dynamicRules.value !== savedDynamicRules) {
            status.textContent = "Save or discard the unsaved dynamic-rules draft before creating a rule.";
            return;
        }
        const requestId = nextLogRuleRequestId++;
        pendingLogRulePreviews.set(requestId, { entryHandle: entry.actionHandle, action: action.value, lifetime: lifetime.value, status, row });
        status.textContent = "Checking this retained log entry…";
        ladybird.sendMessage("previewDynamicRuleFromContentBlockingLog", { requestId, entryHandle: entry.actionHandle });
    });
    controls.append(action, lifetime, review);
    row.append(controls, status);
    return row;
}

function dynamicRuleHostPairSummary(sourceHost, destinationHost, action) {
    const actionMeaning = action === "noop" ? "defer to static filters and less-specific dynamic rules" : action === "allow" ? "allow requests unless a more-specific dynamic rule overrides them" : "block requests unless a more-specific dynamic rule overrides them";
    return `${action.toUpperCase()} (${actionMeaning}) for requests from ${sourceHost} and its subdomains (where applicable) to ${destinationHost} and its subdomains (where applicable), on any port and for any resource type. An existing rule for this same host-pair cell will be replaced. Continue?`;
}

function renderTemporaryDynamicRules(rules) {
    temporaryDynamicRules.replaceChildren();
    for (const rule of rules ?? []) {
        const row = document.createElement("div");
        row.className = "description content-blocking-log-entry";
        row.dataset.temporaryHandle = rule.handle;
        const label = document.createElement("span");
        label.textContent = `${rule.action.toUpperCase()} ${rule.sourceHost} → ${rule.destinationHost} (${rule.type})`;
        const revert = document.createElement("button");
        revert.type = "button";
        revert.className = "secondary-button";
        revert.textContent = "Revert";
        revert.addEventListener("click", () => {
            const requestId = nextLogRuleRequestId++;
            revert.disabled = true;
            ladybird.sendMessage("revertTemporaryDynamicRule", { requestId, temporaryHandle: rule.handle });
        });
        row.append(label, revert);
        temporaryDynamicRules.append(row);
    }
}

function contentBlockingLogStatus(enabled, policySyncState) {
    if (!enabled) return "Recording is off.";
    if (policySyncState === "current") return "Recording is on for this browsing session.";
    if (policySyncState === "updating") return "Recording is on; filter policy is still syncing.";
    if (policySyncState === "degraded") {
        return "Some active views could not apply the latest filter policy. Filtering continues with the last accepted rules; new changes or filter attribution may be incomplete.";
    }
    return "Recording is on; filter policy status is unavailable.";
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
        if (list.lastUpdatedAt) details.textContent += " · The last good copy remains active.";
    }
    if (Number.isFinite(list.lastUpdatedAt) && list.lastUpdatedAt > 0) {
        const updated = new Date(list.lastUpdatedAt);
        details.textContent += ` · Last successful update: ${new Intl.DateTimeFormat(undefined, { dateStyle: "medium" }).format(updated)}`;
    }
    if (list.enabled && list.url && !list.lastUpdatedAt) {
        details.textContent += " · Selected; filtering starts after the first successful download.";
    }
    if (list.compatibilityWarning) {
        details.textContent += ` · Compatibility: ${list.compatibilityWarning}`;
    }

    row.dataset.added = String(removable);
    row.dataset.enabled = String(list.enabled);
    row.dataset.filterSearch = `${name} ${list.url ?? ""}`.toLocaleLowerCase();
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
        const enabledSocialTags = new Set(contentBlockers.socialEmbedTags ?? []);
        for (const toggle of socialEmbedToggles) {
            toggle.checked = enabledSocialTags.has(toggle.dataset.tag);
        }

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
        document.querySelector("#content-blocker-no-disabled-sites").hidden = sites.length !== 0;
    }

    if (Object.hasOwn(settings, "contentBlockerLists")) {
        contentBlockerLists.replaceChildren();
        languageLists.replaceChildren();

        for (const list of settings.contentBlockerLists) {
            const container = list.builtIn && list.languageSpecific ? languageLists : contentBlockerLists;
            container.append(createListRow(list, !list.builtIn));
        }
        window.filterBlockingListRows?.();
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
        switch (settings.contentBlockers.proceduralCosmeticsStatus) {
            case "updating":
                proceduralCosmeticStatus.textContent = "Checking procedural cosmetic status for the current rule snapshot…";
                break;
            case "available":
                proceduralCosmeticStatus.textContent = "Procedural cosmetic filtering is available for the acknowledged combined rules.";
                break;
            case "unavailable":
                proceduralCosmeticStatus.textContent = "Procedural cosmetic filtering is unavailable for the acknowledged combined rules because a safety limit was exceeded. Standard CSS and network filtering remain active.";
                break;
            default:
                proceduralCosmeticStatus.textContent = "Procedural cosmetic status is unknown until the current rule snapshot is acknowledged.";
                break;
        }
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

for (const toggle of socialEmbedToggles) {
    toggle.addEventListener("change", () => {
        socialEmbedStatus.textContent = "Saving profile-wide setting…";
        toggle.disabled = true;
        ladybird.sendMessage("setContentBlockerSocialEmbedTag", { tag: toggle.dataset.tag, enabled: toggle.checked });
    });
}

addSubscription.addEventListener("click", () => {
    subscriptionUrl.value = ensureURLHasScheme(subscriptionUrl.value);
    if (!subscriptionUrl.reportValidity() || subscriptionUrl.value.length === 0) {
        return;
    }
    const url = new URL(subscriptionUrl.value);
    if (url.protocol !== "http:" && url.protocol !== "https:") {
        subscriptionStatus.innerText = "Enter an HTTP or HTTPS URL.";
        return;
    }
    subscriptionStatus.textContent = "Adding list…";
    ladybird.sendMessage("addCustomContentBlockerSubscription", subscriptionUrl.value);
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
    if (nextCustomFiltersRequestId > Number.MAX_SAFE_INTEGER) {
        customFiltersStatus.textContent = "Unable to issue an update request. Reload this settings page and try again.";
        return;
    }
    const requestId = nextCustomFiltersRequestId++;
    pendingCustomFiltersRequest = { requestId, filters: customFilters.value };
    saveCustomFilters.disabled = true;
    customFiltersStatus.textContent = "Updating filters…";
    ladybird.sendMessage("setCustomContentBlockerFilters", {
        requestId,
        filters: pendingCustomFiltersRequest.filters,
    });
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
        if (result.operation === "subscription" && result.message === "Subscription added.") subscriptionUrl.value = "";
    } else if (event.detail.name === "customContentBlockerFiltersResult") {
        const result = event.detail.data;
        if (!pendingCustomFiltersRequest || result.requestId !== pendingCustomFiltersRequest.requestId) return;
        const pending = pendingCustomFiltersRequest;
        pendingCustomFiltersRequest = null;
        saveCustomFilters.disabled = false;
        if (result.success) {
            savedCustomFilters = pending.filters;
            customFiltersStatus.textContent = result.message || "Filters updated; reload pages to apply.";
        } else {
            customFiltersStatus.textContent = result.message || "Unable to update custom filters.";
        }
    } else if (event.detail.name === "contentBlockerSocialEmbedTagResult") {
        const result = event.detail.data;
        socialEmbedStatus.textContent = result.message;
        for (const toggle of socialEmbedToggles) toggle.disabled = false;
        if (!result.accepted) ladybird.sendMessage("refreshSettings");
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
        // createRequestLogRow snapshots this capability when it creates the action button.
        // Set it before rendering the first page, otherwise those buttons remain disabled.
        requestLogCanCreateDynamicRule = result.canCreateDynamicRule === true;
        requestLogCanCreatePermanentDynamicRule = result.canCreatePermanentDynamicRule === true;
        if (activeRequestLogRequest.reset) requestLogEntries.replaceChildren();
        for (const entry of result.entries ?? []) requestLogEntries.append(createRequestLogRow(entry));
        while (requestLogEntries.children.length > 300) requestLogEntries.firstElementChild.remove();
        window.filterContentBlockingLogEntries?.();
        requestLogCursor = result.nextCursor ?? null;
        loadMoreRequestLog.hidden = !result.hasMore;
        requestLogSummary.textContent = `${result.entryCount ?? requestLogEntries.children.length} retained entries · ${result.dropped ?? 0} events omitted by transport limits${result.hasGap ? " · older entries were evicted" : ""}`;
        requestLogStatus.textContent = contentBlockingLogStatus(result.enabled, result.policySyncState);
        if (result.enabled && !requestLogCanCreatePermanentDynamicRule)
            requestLogStatus.textContent += " This private session can create temporary rules; profile-wide rules are unavailable here.";
        renderTemporaryDynamicRules(result.temporaryDynamicRules);
        activeRequestLogRequest = null;
    } else if (event.detail.name === "dynamicRuleFromLogPreview") {
        const result = event.detail.data;
        const pending = pendingLogRulePreviews.get(result.requestId);
        if (!pending) return;
        pendingLogRulePreviews.delete(result.requestId);
        if (!result.success) {
            pending.status.textContent = result.message || "Unable to prepare a rule from this log entry.";
            return;
        }
        const review = document.createElement("div");
        review.className = "description content-blocking-log-rule-review";
        const lifetimeDescription = pending.lifetime === "temporary"
            ? " This rule stays only in the current browsing session, applies to its tabs and workers, and disappears when that session ends."
            : " This rule is saved to the profile and affects normal and private windows.";
        review.textContent = dynamicRuleHostPairSummary(result.sourceHost, result.destinationHost, pending.action) + lifetimeDescription;
        const apply = document.createElement("button");
        apply.type = "button";
        apply.className = "secondary-button";
        apply.textContent = `${pending.lifetime === "temporary" ? "Apply session" : "Save profile"} ${pending.action.toUpperCase()} rule`;
        const cancel = document.createElement("button");
        cancel.type = "button";
        cancel.className = "link-button";
        cancel.textContent = "Cancel";
        apply.addEventListener("click", () => {
            if (dynamicRules.value !== savedDynamicRules) {
                pending.status.textContent = "Save or discard the unsaved dynamic-rules draft before creating a rule.";
                review.remove();
                apply.remove();
                cancel.remove();
                return;
            }
            const requestId = nextLogRuleRequestId++;
            pendingLogRulePreviews.set(requestId, { ...pending, status: pending.status, row: pending.row, stage: "apply" });
            pending.status.textContent = pending.lifetime === "temporary" ? "Applying the session rule…" : "Saving the profile rule…";
            ladybird.sendMessage("createDynamicRuleFromContentBlockingLog", {
                requestId,
                entryHandle: pending.entryHandle,
                action: pending.action,
                lifetime: pending.lifetime,
            });
            review.remove();
            apply.remove();
            cancel.remove();
        });
        cancel.addEventListener("click", () => {
            review.remove();
            apply.remove();
            cancel.remove();
            pending.status.textContent = "Rule creation canceled.";
        });
        pending.row.append(review, apply, cancel);
        pending.status.textContent = "Review the scope above before applying.";
    } else if (event.detail.name === "dynamicRuleFromLogResult") {
        const result = event.detail.data;
        const pending = pendingLogRulePreviews.get(result.requestId);
        if (!pending) return;
        pendingLogRulePreviews.delete(result.requestId);
        pending.status.textContent = result.message || (result.success ? "Rule saved." : "Unable to save the rule.");
        if (!result.success) return;
        if (result.lifetime === "temporary") {
            renderTemporaryDynamicRules(result.temporaryRules);
        } else if (dynamicRules.value === savedDynamicRules) {
            savedDynamicRules = result.rules;
            dynamicRules.value = result.rules;
        }
        dynamicRulesStatus.textContent = result.policySyncState === "current"
            ? (result.lifetime === "temporary" ? "Session rule applied; the invoking session has acknowledged the current policy." : "Profile rule saved; the invoking session has acknowledged the current policy.")
            : result.policySyncState === "degraded"
                ? (result.lifetime === "temporary" ? "Session rule applied; some views in this session still use their last accepted policy." : "Profile rule saved; some views in the invoking session still use their last accepted policy.")
                : (result.lifetime === "temporary" ? "Session rule applied; this session is still applying the policy." : "Profile rule saved; the invoking session is still applying the policy.");
        loadRequestLog(true);
    } else if (event.detail.name === "temporaryDynamicRuleResult") {
        const result = event.detail.data;
        if (!result.success) {
            dynamicRulesStatus.textContent = result.message || "Unable to revert the temporary rule.";
            loadRequestLog(true);
            return;
        }
        renderTemporaryDynamicRules(result.temporaryRules);
        dynamicRulesStatus.textContent = result.policySyncState === "current"
            ? "Temporary rule reverted; the permanent cell is active and acknowledged in this session."
            : result.policySyncState === "degraded"
                ? "Temporary rule reverted; some views still use their last accepted policy."
                : "Temporary rule reverted; this session is still applying the policy.";
    } else if (event.detail.name === "contentBlockingLogResult") {
        const result = event.detail.data;
        requestLogStatus.textContent = result.message || (result.success ? "Request log updated." : "Unable to update request log.");
        if (!result.success) return;
        if (Object.hasOwn(result, "enabled")) requestLogEnabled.checked = result.enabled;
        loadRequestLog(true);
    }
});
