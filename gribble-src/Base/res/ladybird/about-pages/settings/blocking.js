const contentBlockerLists = document.querySelector("#content-blocker-lists");
const languageLists = document.querySelector("#language-content-blocker-lists");
const languageListsSection = document.querySelector("#content-blocker-language-section");
const listSearch = document.querySelector("#blocking-list-search");
const listCategory = document.querySelector("#blocking-list-category");
const listSource = document.querySelector("#blocking-list-source");
const listCount = document.querySelector("#blocking-list-count");
const automaticListUpdates = document.querySelector("#blocking-auto-list-updates");
const automaticListUpdatesStatus = document.querySelector("#blocking-auto-list-updates-status");
const contentBlockerPreferences = [...document.querySelectorAll("[data-content-blocker-preference]")];
const contentBlockerPreferenceStatuses = [...document.querySelectorAll("[data-content-blocker-preference-status]")];
const useCosmeticFilters = document.querySelector("#blocker-use-cosmetic-filters");
const ignoreGenericCosmeticFilters = document.querySelector("#blocker-ignore-generic-cosmetic-filters");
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
const addSiteException = document.querySelector("#add-content-blocker-exception");
const siteExceptionHostname = document.querySelector("#content-blocker-exception-host");
const siteExceptionStatus = document.querySelector("#content-blocker-exception-status");
const exportSiteExceptions = document.querySelector("#export-content-blocker-exceptions");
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
        ["overview", uiText("Overview"), uiText("Global protection and compatibility choices.")],
        ["exceptions", uiText("Site exceptions"), uiText("Sites where blocking is turned off.")],
        ["lists", uiText("Filter lists"), uiText("Choose and update trusted filter lists.")],
        ["filters", uiText("My filters"), uiText("Your saved Adblock-compatible rules.")],
        ["advanced", uiText("Dynamic rules"), uiText("Advanced rules and session-only exceptions.")],
        ["log", uiText("Request log"), uiText("Optional, session-only decision history.")],
    ];
    const nav = document.createElement("nav");
    nav.className = "blocking-settings-nav";
    nav.setAttribute("aria-label", uiText("Content blocking sections"));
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
    panels.get("overview").append(root.querySelector("#content-blocker-protection-preferences"));

    const exceptions = root.querySelector("#content-blocker-disabled-sites-section");
    panels.get("exceptions").append(root.querySelector("#content-blocker-exception-controls"));
    const emptyExceptions = document.createElement("p");
    emptyExceptions.className = "blocking-empty-state";
    emptyExceptions.id = "content-blocker-no-disabled-sites";
    emptyExceptions.textContent = uiText("No site exceptions. Blocking follows the global setting on every site.");
    panels.get("exceptions").append(emptyExceptions);
    if (exceptions) panels.get("exceptions").append(exceptions);

    const lists = root.querySelector(":scope > .list-section");
    const template = root.querySelector(":scope > template#filter-list-row");
    if (template) panels.get("lists").append(template);
    if (lists) panels.get("lists").append(lists);
    panels.get("lists").append(languageListsSection);

    const customHeading = root.querySelector("#custom-filters-title");
    if (customHeading) {
        const customCard = customHeading.nextElementSibling;
        panels.get("filters").append(customHeading);
        if (customCard) panels.get("filters").append(customCard);
    }
    const dynamicRules = root.querySelector("#advanced-dynamic-rules");
    if (dynamicRules) panels.get("advanced").append(dynamicRules);
    const requestLog = root.querySelector(":scope > #content-blocking-log-panel");
    if (requestLog) panels.get("log").append(requestLog);

    const logTools = document.createElement("div");
    logTools.className = "blocking-list-tools";
    const logSearchLabel = document.createElement("label");
    logSearchLabel.textContent = uiText("Search loaded entries");
    const logSearch = document.createElement("input");
    logSearch.id = "blocking-log-search";
    logSearch.type = "search";
    logSearch.autocomplete = "off";
    logSearchLabel.append(logSearch);
    const pageSizeLabel = document.createElement("label");
    pageSizeLabel.textContent = uiText("Rows per page");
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
    if (id === "advanced") document.querySelector("#advanced-dynamic-rules").open = true;
}

function sourcesForList(list) {
    if (list.catalogSources?.length) return list.catalogSources;
    return [list.builtIn ? "Ladybird" : list.url ? uiText("Custom subscription") : uiText("Local file")];
}

function updateListSourceOptions(lists) {
    const selected = listSource.value;
    const sources = [...new Set(lists.flatMap(sourcesForList))].sort((a, b) => a.localeCompare(b));
    listSource.replaceChildren(new Option(uiText("All sources"), ""), ...sources.map(source => new Option(source, source)));
    listSource.value = sources.includes(selected) ? selected : "";
}

function filterBlockingListRows(openLanguageMatches = false) {
    const query = listSearch.value.trim().toLocaleLowerCase();
    const generalRows = [...contentBlockerLists.children];
    const languageRows = [...languageLists.children];
    const matches = row => {
        const enabled = row.dataset.enabled === "true";
        const added = row.dataset.added === "true";
        const matchesCategory = listCategory.value === "all" ||
            (listCategory.value === "enabled" && enabled) ||
            (listCategory.value === "disabled" && !enabled) ||
            (listCategory.value === "added" && added);
        const matchesSource = !listSource.value || JSON.parse(row.dataset.sources).includes(listSource.value);
        row.hidden = !(matchesCategory && matchesSource && row.dataset.filterSearch.includes(query));
        return !row.hidden;
    };
    const generalCount = generalRows.filter(matches).length;
    const languageCount = languageRows.filter(matches).length;
    const count = generalCount + languageCount;
    const description = count ? (count === 1 ? uiText("1 filter list shown.") : uiText`${count} filter lists shown.`) : uiText("No filter lists match.");
    if (listCount.textContent !== description) listCount.textContent = description;
    contentBlockerLists.hidden = generalCount === 0;
    languageListsSection.hidden = languageCount === 0;
    if (openLanguageMatches && languageCount && (query || listSource.value || listCategory.value !== "all"))
        languageListsSection.open = true;
}

buildBlockingSettingsViews();
listSearch.addEventListener("input", () => filterBlockingListRows(true));
listCategory.addEventListener("change", () => filterBlockingListRows(true));
listSource.addEventListener("change", () => filterBlockingListRows(true));

let updateTimer;
let listUpdateInProgress = false;
const blockingPanel = updateLists.closest(".tab-panel");

function syncUpdatePolling(refreshOnResume = false) {
    if (!listUpdateInProgress || document.hidden || blockingPanel.hidden) {
        clearInterval(updateTimer);
        updateTimer = undefined;
        return;
    }
    if (updateTimer !== undefined) return;
    const refresh = () => ladybird.sendMessage("refreshSettings");
    updateTimer = setInterval(refresh, 1000);
    if (refreshOnResume) refresh();
}

document.addEventListener("visibilitychange", () => syncUpdatePolling(true));
new MutationObserver(() => syncUpdatePolling(true)).observe(blockingPanel, { attributeFilter: ["hidden"] });

let savedSiteExceptions = [];
let pendingSiteException = null;
let pendingContentBlockerPreferenceStatus = null;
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
        entry.source ? uiText`From ${entry.source}` : "",
        entry.filter ? uiText`Filter ${entry.filter}` : "",
        entry.tabId ? uiText`Tab ${entry.tabId}` : "",
        uiText`Policy generation ${entry.generation}`,
    ].filter(Boolean).join(" · ");
    row.append(details);

    const controls = document.createElement("div");
    controls.className = "inline-container";
    const action = document.createElement("select");
    action.setAttribute("aria-label", uiText("Dynamic action for this request"));
    for (const [value, label] of [["block", uiText("Block")], ["allow", uiText("Allow")], ["noop", uiText("Noop")]]) {
        const option = document.createElement("option");
        option.value = value;
        option.textContent = label;
        action.append(option);
    }
    const review = document.createElement("button");
    review.type = "button";
    review.className = "secondary-button";
    review.textContent = uiText("Create rule…");
    const lifetime = document.createElement("select");
    lifetime.setAttribute("aria-label", uiText("Dynamic rule lifetime"));
    for (const [value, label] of [["temporary", uiText("This session")], ["permanent", uiText("Profile")]]) {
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
            status.textContent = uiText("Save or discard the unsaved dynamic-rules draft before creating a rule.");
            return;
        }
        const requestId = nextLogRuleRequestId++;
        pendingLogRulePreviews.set(requestId, { entryHandle: entry.actionHandle, action: action.value, lifetime: lifetime.value, status, row });
        status.textContent = uiText("Checking this retained log entry…");
        ladybird.sendMessage("previewDynamicRuleFromContentBlockingLog", { requestId, entryHandle: entry.actionHandle });
    });
    controls.append(action, lifetime, review);
    row.append(controls, status);
    return row;
}

function dynamicRuleHostPairSummary(sourceHost, destinationHost, action) {
    const actionMeaning = action === "noop" ? uiText("defer to static filters and less-specific dynamic rules") : action === "allow" ? uiText("allow requests unless a more-specific dynamic rule overrides them") : uiText("block requests unless a more-specific dynamic rule overrides them");
    return uiText`${action.toUpperCase()} (${actionMeaning}) for requests from ${sourceHost} and its subdomains (where applicable) to ${destinationHost} and its subdomains (where applicable), on any port and for any resource type. An existing rule for this same host-pair cell will be replaced. Continue?`;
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
        revert.textContent = uiText("Revert");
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
    if (!enabled) return uiText("Recording is off.");
    if (policySyncState === "current") return uiText("Recording is on for this browsing session.");
    if (policySyncState === "updating") return uiText("Recording is on; filter policy is still syncing.");
    if (policySyncState === "degraded") {
        return uiText("Some active views could not apply the latest filter policy. Filtering continues with the last accepted rules; new changes or filter attribution may be incomplete.");
    }
    return uiText("Recording is on; filter policy status is unavailable.");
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

    let sourceUrl;
    if (list.url) {
        const url = new URL(list.url);
        if ((url.protocol === "https:" || url.protocol === "http:") && !url.username && !url.password)
            sourceUrl = url;
    }
    const sources = sourcesForList(list);
    const status = [list.description || sourceUrl?.host, sources.join(", ")];
    if (list.lastUpdateError) {
        status.push(uiText`Update failed: ${list.lastUpdateError}`);
        if (list.enabled && list.lastUpdatedAt) status.push(uiText("Using the last successful download."));
    }
    if (sourceUrl && Number.isFinite(list.lastUpdatedAt) && list.lastUpdatedAt > 0) {
        const updated = new Date(list.lastUpdatedAt);
        status.push(uiText`Updated ${new Intl.DateTimeFormat(uiText.locale, { dateStyle: "medium" }).format(updated)}`);
    }
    if (list.enabled && sourceUrl && !list.lastUpdatedAt)
        status.push(uiText("Waiting for the first successful download."));
    if (list.compatibilityWarning)
        status.push(uiText`Compatibility: ${list.compatibilityWarning}`);
    details.textContent = status.filter(Boolean).join(" · ");

    row.dataset.sources = JSON.stringify(sources);
    row.dataset.added = String(removable);
    row.dataset.enabled = String(list.enabled);
    row.dataset.filterSearch = [name, sourceUrl?.href, list.description, ...sources].filter(Boolean).join(" ").toLocaleLowerCase();
    toggle.checked = list.enabled;
    toggle.addEventListener("change", () => {
        ladybird.sendMessage("setContentBlockerListEnabled", { identifier: list.identifier, enabled: toggle.checked });
    });

    const actions = row.querySelector(".filter-list-actions");
    const source = actions.querySelector("a");
    const refresh = actions.querySelector("[data-list-refresh]");
    if (sourceUrl) {
        source.href = sourceUrl.href;
        source.hidden = false;
        source.setAttribute("aria-label", uiText`Open the filter source for ${name} in a new tab`);
        refresh.hidden = !list.enabled;
        refresh.disabled = listUpdateInProgress;
        refresh.setAttribute("aria-label", uiText`Refresh ${name}`);
        refresh.addEventListener("click", () => {
            ladybird.sendMessage("updateContentBlockerLists", { identifier: list.identifier });
        });
    }

    const remove = actions.querySelector("[data-list-remove]");
    if (removable) {
        remove.hidden = false;
        remove.setAttribute("aria-label", uiText`Remove ${name}`);
        remove.addEventListener("click", () => ladybird.sendMessage("removeContentBlockerList", list.identifier));
    }

    actions.hidden = !sourceUrl && !removable;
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
    turnBackOn.textContent = uiText("Turn back on");
    turnBackOn.setAttribute("aria-label", uiText`Turn content blocking back on for ${site}`);
    turnBackOn.addEventListener("click", () => {
        ladybird.sendMessage("setContentBlockerEnabledForSite", { site, enabled: true });
    });

    row.append(tile, name, turnBackOn);
    return row;
}

function updateContentBlockerPreferenceAvailability() {
    for (const toggle of contentBlockerPreferences) {
        toggle.disabled = !!pendingContentBlockerPreferenceStatus || (toggle === ignoreGenericCosmeticFilters && !useCosmeticFilters.checked);
    }
}

function loadSettings(settings) {
    if (Object.hasOwn(settings, "backgroundNetworking")) {
        const networking = settings.backgroundNetworking;
        automaticListUpdates.checked = networking.features.contentBlockerSubscriptionUpdates;
        automaticListUpdates.disabled = !networking.enabled;
        automaticListUpdatesStatus.textContent = networking.enabled ? "" : uiText("Automatic updates are paused in Background services.");
    }

    if (Object.hasOwn(settings, "contentBlockerListUpdateInProgress")) {
        listUpdateInProgress = settings.contentBlockerListUpdateInProgress;
    }

    if (Object.hasOwn(settings, "contentBlockers")) {
        const contentBlockers = settings.contentBlockers;
        enableContentBlocking.checked = contentBlockers.enabled;
        for (const toggle of contentBlockerPreferences) {
            const value = contentBlockers[toggle.dataset.contentBlockerPreference];
            toggle.closest("[data-content-blocker-preference-row]").hidden = typeof value !== "boolean";
            toggle.checked = value === true;
        }
        updateContentBlockerPreferenceAvailability();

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

        savedSiteExceptions = [...(contentBlockers.disabledSites ?? [])].sort();
        disabledSites.replaceChildren(...savedSiteExceptions.map(createDisabledSiteRow));
        disabledSitesSection.hidden = savedSiteExceptions.length === 0;
        document.querySelector("#content-blocker-no-disabled-sites").hidden = savedSiteExceptions.length !== 0;
        exportSiteExceptions.disabled = savedSiteExceptions.length === 0;
        if (pendingSiteException && savedSiteExceptions.includes(pendingSiteException)) {
            siteExceptionStatus.textContent = uiText`Added ${pendingSiteException} to trusted hostnames.`;
            if (siteExceptionHostname.value.trim() === pendingSiteException) siteExceptionHostname.value = "";
            pendingSiteException = null;
        }
    }

    if (Object.hasOwn(settings, "contentBlockerLists")) {
        const active = document.activeElement;
        const focusedListToggle = active?.id?.startsWith("content-blocker-list-") ? active.id : null;
        contentBlockerLists.replaceChildren();
        languageLists.replaceChildren();
        updateListSourceOptions(settings.contentBlockerLists);

        for (const list of settings.contentBlockerLists) {
            const container = list.builtIn && list.languageSpecific ? languageLists : contentBlockerLists;
            container.append(createListRow(list, !list.builtIn));
        }
        filterBlockingListRows();
        if (focusedListToggle) document.getElementById(focusedListToggle)?.focus({ preventScroll: true });
    }

    if (Object.hasOwn(settings, "contentBlockerListUpdateInProgress")) {
        updateLists.disabled = listUpdateInProgress;
        for (const refresh of document.querySelectorAll("[data-list-refresh]")) refresh.disabled = listUpdateInProgress;
        updateLists.innerText = settings.contentBlockerListUpdateInProgress ? uiText("Updating…") : uiText("Update enabled lists");

        syncUpdatePolling();
    }

    if (Object.hasOwn(settings, "contentBlockers")) {
        requestLogEnabled.checked = settings.contentBlockers.requestLogEnabled === true;
        switch (settings.contentBlockers.proceduralCosmeticsStatus) {
            case "updating":
                proceduralCosmeticStatus.textContent = uiText("Checking procedural cosmetic status for the current rule snapshot…");
                break;
            case "available":
                proceduralCosmeticStatus.textContent = uiText("Procedural cosmetic filtering is available for the acknowledged combined rules.");
                break;
            case "unavailable":
                proceduralCosmeticStatus.textContent = uiText("Procedural cosmetic filtering is unavailable for the acknowledged combined rules because a safety limit was exceeded. Standard CSS and network filtering remain active.");
                break;
            default:
                proceduralCosmeticStatus.textContent = uiText("Procedural cosmetic status is unknown until the current rule snapshot is acknowledged.");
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

automaticListUpdates.addEventListener("change", () => {
    ladybird.sendMessage("setFilterListUpdatesEnabled", automaticListUpdates.checked);
});

for (const toggle of contentBlockerPreferences) {
    toggle.addEventListener("change", () => {
        if (pendingContentBlockerPreferenceStatus) return;
        for (const status of contentBlockerPreferenceStatuses) status.textContent = "";
        pendingContentBlockerPreferenceStatus = toggle.closest(".blocking-panel").querySelector("[data-content-blocker-preference-status]");
        pendingContentBlockerPreferenceStatus.textContent = uiText("Saving settings…");
        updateContentBlockerPreferenceAvailability();
        ladybird.sendMessage("setContentBlockerPreferences", { [toggle.dataset.contentBlockerPreference]: toggle.checked });
    });
}

function downloadBlockingText(filename, contents) {
    const url = URL.createObjectURL(new Blob([contents], { type: "text/plain" }));
    const link = document.createElement("a");
    link.href = url;
    link.download = filename;
    document.body.append(link);
    link.click();
    link.remove();
    setTimeout(() => URL.revokeObjectURL(url), 0);
}

addSiteException.addEventListener("submit", event => {
    event.preventDefault();
    const input = siteExceptionHostname.value.trim();
    const invalidHost = /[\s/\\?#@*%\x00-\x1F\x7F]/.test(input) ||
        (input.includes(":") && !(input.startsWith("[") && input.endsWith("]")));
    let site;
    if (!invalidHost) {
        try {
            site = new URL(`https://${input}/`).hostname.replace(/\.$/, "");
        } catch {
            // Report the same validation message for invalid URL hostnames.
        }
    }
    if (!site) {
        siteExceptionStatus.textContent = uiText("Enter a hostname such as example.com.");
        return;
    }
    if (savedSiteExceptions.includes(site)) {
        siteExceptionStatus.textContent = uiText`${site} is already trusted.`;
        return;
    }
    pendingSiteException = site;
    siteExceptionHostname.value = site;
    siteExceptionStatus.textContent = uiText`Adding ${site}…`;
    ladybird.sendMessage("setContentBlockerEnabledForSite", { site, enabled: false });
});

exportSiteExceptions.addEventListener("click", () => {
    downloadBlockingText("gribble-trusted-hostnames.txt", savedSiteExceptions.join("\n") + "\n");
    siteExceptionStatus.textContent = uiText("Trusted hostnames export requested.");
});

function setupBlockingEditorFiles(suffix, editor, status, maximumSize, getSaved, filename) {
    const picker = document.getElementById(`pick-${suffix}`);
    document.getElementById(`import-${suffix}`).addEventListener("click", () => picker.click());
    document.getElementById(`export-${suffix}`).addEventListener("click", () => {
        downloadBlockingText(filename, getSaved());
        status.textContent = uiText("Export of saved text requested.");
    });
    document.getElementById(`revert-${suffix}`).addEventListener("click", () => {
        editor.value = getSaved();
        status.textContent = uiText("Reverted to the saved text.");
    });
    picker.addEventListener("change", async () => {
        const file = picker.files[0];
        picker.value = "";
        if (!file) return;
        if (file.size > maximumSize) {
            status.textContent = uiText`Choose a text file smaller than ${maximumSize / (1024 * 1024)} MiB.`;
            return;
        }
        try {
            const text = await file.text();
            if (new TextEncoder().encode(text).byteLength > maximumSize) {
                status.textContent = uiText("The decoded file is too large.");
                return;
            }
            if (editor.value !== getSaved() && !confirm(uiText("Replace the unsaved text in this editor?"))) return;
            editor.value = text;
            editor.focus();
            status.textContent = uiText("Imported to the editor. Save changes to apply.");
        } catch {
            status.textContent = uiText("Unable to read the selected file.");
        }
    });
}

setupBlockingEditorFiles("custom-content-blocker-filters", customFilters, customFiltersStatus,
    maximumCustomFilterSize, () => savedCustomFilters, "gribble-custom-filters.txt");
setupBlockingEditorFiles("dynamic-content-blocker-rules", dynamicRules, dynamicRulesStatus,
    maximumDynamicRulesSize, () => savedDynamicRules, "gribble-dynamic-rules.txt");

for (const toggle of socialEmbedToggles) {
    toggle.addEventListener("change", () => {
        socialEmbedStatus.textContent = uiText("Saving profile-wide setting…");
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
        subscriptionStatus.innerText = uiText("Enter an HTTP or HTTPS URL.");
        return;
    }
    subscriptionStatus.textContent = uiText("Adding list…");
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
        localListStatus.innerText = uiText("The selected list is larger than 64 MiB.");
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
        localListStatus.innerText = uiText("The encoded list is too large to import.");
        localListPicker.value = "";
        return;
    }
    ladybird.sendMessage("importLocalContentBlockerList", data);
    localListPicker.value = "";
});

saveCustomFilters.addEventListener("click", () => {
    if (new TextEncoder().encode(customFilters.value).byteLength > maximumCustomFilterSize) {
        customFiltersStatus.innerText = uiText("Custom filters must be 4 MiB or smaller.");
        customFilters.focus();
        return;
    }
    if (nextCustomFiltersRequestId > Number.MAX_SAFE_INTEGER) {
        customFiltersStatus.textContent = uiText("Unable to issue an update request. Reload this settings page and try again.");
        return;
    }
    const requestId = nextCustomFiltersRequestId++;
    pendingCustomFiltersRequest = { requestId, filters: customFilters.value };
    saveCustomFilters.disabled = true;
    customFiltersStatus.textContent = uiText("Updating filters…");
    ladybird.sendMessage("setCustomContentBlockerFilters", {
        requestId,
        filters: pendingCustomFiltersRequest.filters,
    });
});

saveDynamicRules.addEventListener("click", () => {
    if (new TextEncoder().encode(dynamicRules.value).byteLength > maximumDynamicRulesSize) {
        dynamicRulesStatus.innerText = uiText("Dynamic rules must be 1 MiB or smaller.");
        dynamicRules.focus();
        return;
    }
    dynamicRulesStatus.innerText = uiText("Validating…");
    ladybird.sendMessage("setDynamicContentBlockingRules", { requestId: nextDynamicRulesRequestId++, rules: dynamicRules.value });
});

requestLogEnabled.addEventListener("change", () => {
    const requestId = nextRequestLogRequestId++;
    requestLogStatus.textContent = uiText("Updating…");
    ladybird.sendMessage("setContentBlockingLogEnabled", { requestId, enabled: requestLogEnabled.checked });
});

refreshRequestLog.addEventListener("click", () => loadRequestLog(true));
loadMoreRequestLog.addEventListener("click", () => loadRequestLog(false));
clearRequestLog.addEventListener("click", () => {
    const requestId = nextRequestLogRequestId++;
    requestLogStatus.textContent = uiText("Clearing…");
    ladybird.sendMessage("clearContentBlockingLog", { requestId });
});

document.addEventListener("WebUIMessage", event => {
    if (event.detail.name === "loadSettings") {
        loadSettings(event.detail.data);
    } else if (event.detail.name === "contentBlockerPreferencesResult") {
        if (!pendingContentBlockerPreferenceStatus) return;
        const result = event.detail.data;
        pendingContentBlockerPreferenceStatus.textContent = uiText(result.message) ||
            (result.success ? uiText("Protection settings saved.") : uiText("Unable to save protection settings."));
        pendingContentBlockerPreferenceStatus = null;
        updateContentBlockerPreferenceAvailability();
    } else if (event.detail.name === "contentBlockerResult") {
        const result = event.detail.data;
        const status = result.operation === "subscription" ? subscriptionStatus : localListStatus;
        status.innerText = uiText(result.message);
        if (result.operation === "subscription" && result.message === "Subscription added.") subscriptionUrl.value = "";
    } else if (event.detail.name === "customContentBlockerFiltersResult") {
        const result = event.detail.data;
        if (!pendingCustomFiltersRequest || result.requestId !== pendingCustomFiltersRequest.requestId) return;
        const pending = pendingCustomFiltersRequest;
        pendingCustomFiltersRequest = null;
        saveCustomFilters.disabled = false;
        if (result.success) {
            savedCustomFilters = pending.filters;
            customFiltersStatus.textContent = uiText(result.message) || uiText("Filters updated; reload pages to apply.");
        } else {
            customFiltersStatus.textContent = uiText(result.message) || uiText("Unable to update custom filters.");
        }
    } else if (event.detail.name === "contentBlockerSocialEmbedTagResult") {
        const result = event.detail.data;
        socialEmbedStatus.textContent = uiText(result.message);
        for (const toggle of socialEmbedToggles) toggle.disabled = false;
        if (!result.accepted) ladybird.sendMessage("refreshSettings");
    } else if (event.detail.name === "dynamicContentBlockingRulesResult") {
        const result = event.detail.data;
        dynamicRulesStatus.innerText = uiText(result.message);
        if (result.success) {
            savedDynamicRules = result.rules;
        }
    } else if (event.detail.name === "contentBlockingLogPage") {
        const result = event.detail.data;
        if (!activeRequestLogRequest || result.requestId !== activeRequestLogRequest.requestId) return;
        if (!result.success) {
            requestLogStatus.textContent = uiText(result.message) || uiText("Unable to load request log.");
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
        requestLogSummary.textContent = uiText`${result.entryCount ?? requestLogEntries.children.length} retained entries · ${result.dropped ?? 0} events omitted by transport limits${result.hasGap ? uiText(" · older entries were evicted") : ""}`;
        requestLogStatus.textContent = contentBlockingLogStatus(result.enabled, result.policySyncState);
        if (result.enabled && !requestLogCanCreatePermanentDynamicRule)
            requestLogStatus.textContent += uiText(" This private session can create temporary rules; profile-wide rules are unavailable here.");
        renderTemporaryDynamicRules(result.temporaryDynamicRules);
        activeRequestLogRequest = null;
    } else if (event.detail.name === "dynamicRuleFromLogPreview") {
        const result = event.detail.data;
        const pending = pendingLogRulePreviews.get(result.requestId);
        if (!pending) return;
        pendingLogRulePreviews.delete(result.requestId);
        if (!result.success) {
            pending.status.textContent = uiText(result.message) || uiText("Unable to prepare a rule from this log entry.");
            return;
        }
        const review = document.createElement("div");
        review.className = "description content-blocking-log-rule-review";
        const lifetimeDescription = pending.lifetime === "temporary"
            ? uiText(" This rule stays only in the current browsing session, applies to its tabs and workers, and disappears when that session ends.")
            : uiText(" This rule is saved to the profile and affects normal and private windows.");
        review.textContent = dynamicRuleHostPairSummary(result.sourceHost, result.destinationHost, pending.action) + lifetimeDescription;
        const apply = document.createElement("button");
        apply.type = "button";
        apply.className = "secondary-button";
        apply.textContent = uiText`${pending.lifetime === "temporary" ? uiText("Apply session") : uiText("Save profile")} ${pending.action.toUpperCase()} rule`;
        const cancel = document.createElement("button");
        cancel.type = "button";
        cancel.className = "link-button";
        cancel.textContent = uiText("Cancel");
        apply.addEventListener("click", () => {
            if (dynamicRules.value !== savedDynamicRules) {
                pending.status.textContent = uiText("Save or discard the unsaved dynamic-rules draft before creating a rule.");
                review.remove();
                apply.remove();
                cancel.remove();
                return;
            }
            const requestId = nextLogRuleRequestId++;
            pendingLogRulePreviews.set(requestId, { ...pending, status: pending.status, row: pending.row, stage: "apply" });
            pending.status.textContent = pending.lifetime === "temporary" ? uiText("Applying the session rule…") : uiText("Saving the profile rule…");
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
            pending.status.textContent = uiText("Rule creation canceled.");
        });
        pending.row.append(review, apply, cancel);
        pending.status.textContent = uiText("Review the scope above before applying.");
    } else if (event.detail.name === "dynamicRuleFromLogResult") {
        const result = event.detail.data;
        const pending = pendingLogRulePreviews.get(result.requestId);
        if (!pending) return;
        pendingLogRulePreviews.delete(result.requestId);
        pending.status.textContent = uiText(result.message) || (result.success ? uiText("Rule saved.") : uiText("Unable to save the rule."));
        if (!result.success) return;
        if (result.lifetime === "temporary") {
            renderTemporaryDynamicRules(result.temporaryRules);
        } else if (dynamicRules.value === savedDynamicRules) {
            savedDynamicRules = result.rules;
            dynamicRules.value = result.rules;
        }
        dynamicRulesStatus.textContent = result.policySyncState === "current"
            ? (result.lifetime === "temporary" ? uiText("Session rule applied; the invoking session has acknowledged the current policy.") : uiText("Profile rule saved; the invoking session has acknowledged the current policy."))
            : result.policySyncState === "degraded"
                ? (result.lifetime === "temporary" ? uiText("Session rule applied; some views in this session still use their last accepted policy.") : uiText("Profile rule saved; some views in the invoking session still use their last accepted policy."))
                : (result.lifetime === "temporary" ? uiText("Session rule applied; this session is still applying the policy.") : uiText("Profile rule saved; the invoking session is still applying the policy."));
        loadRequestLog(true);
    } else if (event.detail.name === "temporaryDynamicRuleResult") {
        const result = event.detail.data;
        if (!result.success) {
            dynamicRulesStatus.textContent = uiText(result.message) || uiText("Unable to revert the temporary rule.");
            loadRequestLog(true);
            return;
        }
        renderTemporaryDynamicRules(result.temporaryRules);
        dynamicRulesStatus.textContent = result.policySyncState === "current"
            ? uiText("Temporary rule reverted; the permanent cell is active and acknowledged in this session.")
            : result.policySyncState === "degraded"
                ? uiText("Temporary rule reverted; some views still use their last accepted policy.")
                : uiText("Temporary rule reverted; this session is still applying the policy.");
    } else if (event.detail.name === "contentBlockingLogResult") {
        const result = event.detail.data;
        requestLogStatus.textContent = uiText(result.message) || (result.success ? uiText("Request log updated.") : uiText("Unable to update request log."));
        if (!result.success) return;
        if (Object.hasOwn(result, "enabled")) requestLogEnabled.checked = result.enabled;
        loadRequestLog(true);
    }
});
