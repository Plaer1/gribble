import { createWeatherWidget } from "./weather.js";

/*
 * Copyright (c) 2026-present, the Ladybird developers.
 * SPDX-License-Identifier: BSD-2-Clause
 */

const widgetNames = new Map([
    ["favorites", uiText("Favorites")],
    ["resources", uiText("Browser resources")],
    ["clock", uiText("Clock")],
    ["notes", uiText("Notes")],
    ["blocking", uiText("Content blocking")],
    ["stacks", uiText("Open stacks")],
    ["weather", uiText("Weather")],
]);

let settings;
let favorites = [];
let favoriteCount = 0;
let favoritesTruncated = false;
let folders = [];
let isPrivate = false;
let stats = null;
const MAX_RESOURCE_SAMPLES = 120;
const MAX_RESOURCE_GAP_MS = 12500;
const STATS_POLL_INTERVAL_MS = 5000;
const resourceSamples = [];
let statsTimer = null;
let clockTimer = null;
let saveTimer = null;
let editRevision = "0";
let acknowledgedRevision = "0";
let storeRevision = "0";
let inFlightRevision = null;
let saveQueued = false;
let settingsConflict = false;
let resetPending = false;
let resetRevision = null;
let notesOverBudget = false;
let stackActivationRequestId = 0;
let pendingStackActivationRequestId = null;
let bookmarkFolderRequestId = 0;
let pendingBookmarkFolderRequestId = null;
let editingFavoriteId = null;
let dashboardLocalSearchRequestId = null;
let mostVisitedScope = null;
let mostVisitedLoading = false;
let mostVisitedRequested = false;
let pointerDrag = null;
let weatherWidget = null;
let weatherObserver = null;
let widgetPackingObserver = null;
let widgetPackingFrame = null;
let weatherInViewport = false;
let weatherPageVisible = document.visibilityState === "visible";

const MAX_NOTES_UTF8_BYTES = 16 * 1024;
const MAX_DASHBOARD_REVISION = "18446744073709551615";

const widgetGrid = document.querySelector("#widget-grid");
const favoritesStrip = document.querySelector("#favorites-strip");
const folderSelect = document.querySelector("#favorites-folder");
const folderStackButton = document.querySelector("#open-favorites-folder-stack");
const folderBackgroundButton = document.querySelector("#open-favorites-folder-background");
const folderActionStatus = document.querySelector("#favorite-folder-action-status");
const favoritesCustomize = document.querySelector("#favorites-customize");
const mostVisitedSection = document.querySelector("#most-visited-section");
const mostVisitedList = document.querySelector("#most-visited-list");
const mostVisitedStatus = document.querySelector("#most-visited-status");
const status = document.querySelector("#dashboard-status");
const dashboardSearch = document.querySelector("#dashboard-search");
const dashboardSearchInput = document.querySelector("#dashboard-search-query");
const dashboardSearchStatus = document.querySelector("#dashboard-search-status");
const dashboardLocalSearchResults = document.querySelector("#dashboard-local-search-results");
const NEW_TAB_BACKGROUND_FALLBACK_ATTRIBUTE = "data-ladybird-newtab-background-fallback";

function updateNewTabBackgroundFallback(value) {
    const root = document.documentElement;
    if (value && typeof value === "object")
        root.setAttribute(NEW_TAB_BACKGROUND_FALLBACK_ATTRIBUTE, JSON.stringify(value));
    else
        root.removeAttribute(NEW_TAB_BACKGROUND_FALLBACK_ATTRIBUTE);
}

function setStatus(message) {
    status.textContent = message;
}

function enabledWidget(kind) {
    return settings?.widgets.some(widget => widget.kind === kind && widget.enabled) ?? false;
}

function validResourceMetric(value) {
    return Number.isFinite(value) && value >= 0;
}

function scheduleSave() {
    if (!settings || resetPending || notesOverBudget || settingsConflict) return;
    const nextRevision = incrementDecimalString(compareDecimalStrings(editRevision, acknowledgedRevision) >= 0 ? editRevision : acknowledgedRevision);
    if (!nextRevision) {
        setStatus(uiText("Dashboard revision limit reached. Reload this page before saving again."));
        return;
    }
    editRevision = nextRevision;
    saveQueued = true;
    clearTimeout(saveTimer);
    saveTimer = setTimeout(sendQueuedSave, 150);
}

function sendQueuedSave() {
    if (resetPending || notesOverBudget || settingsConflict || inFlightRevision !== null || !saveQueued) return;
    saveQueued = false;
    inFlightRevision = editRevision;
    ladybird.sendMessage("saveDashboard", {
        revision: inFlightRevision,
        expectedRevision: storeRevision,
        settings: JSON.parse(JSON.stringify(settings)),
    });
}

function acknowledgeSave(revision, nextStoreRevision) {
    if (!isCanonicalUnsignedDecimalIdentifier(revision) || compareDecimalStrings(revision, acknowledgedRevision) < 0 || revision === "0") return;
    if (!isCanonicalUnsignedDecimalIdentifier(nextStoreRevision) || compareDecimalStrings(nextStoreRevision, storeRevision) <= 0) return;
    acknowledgedRevision = revision;
    storeRevision = nextStoreRevision;
    if (inFlightRevision !== null && compareDecimalStrings(inFlightRevision, revision) === 0)
        inFlightRevision = null;
    if (compareDecimalStrings(editRevision, revision) > 0 || saveQueued) {
        sendQueuedSave();
        return;
    }
    if (notesOverBudget)
        setStatus(uiText("Notes exceed the 16 KiB UTF-8 save limit. Your draft is kept here; shorten it to save."));
    else
        setStatus(uiText("Saved"));
}

function flushPendingSave() {
    clearTimeout(saveTimer);
    if (!settings || resetPending || notesOverBudget || settingsConflict || compareDecimalStrings(editRevision, acknowledgedRevision) <= 0 || editRevision === inFlightRevision)
        return;
    saveQueued = false;
    inFlightRevision = editRevision;
    ladybird.sendMessage("saveDashboard", {
        revision: inFlightRevision,
        expectedRevision: storeRevision,
        settings: JSON.parse(JSON.stringify(settings)),
    });
}

function applyFavoriteUpdate(data) {
    if (data.revision !== undefined) {
        if (data.revision !== editRevision || inFlightRevision !== null || saveQueued)
            return;
    } else if (compareDecimalStrings(editRevision, acknowledgedRevision) > 0 || inFlightRevision !== null || saveQueued) {
        return;
    }
    favorites = Array.isArray(data.favorites) ? data.favorites : [];
    favoriteCount = Number.isInteger(data.favoriteCount) ? data.favoriteCount : favorites.length;
    favoritesTruncated = Boolean(data.favoritesTruncated);
    if (Array.isArray(data.folders)) {
        folders = data.folders;
        if (document.activeElement !== folderSelect)
            renderFolderPicker();
        else
            updateFolderStackActions();
    }
    if (data.favoritesError)
        setStatus(data.favoritesError);
    renderFavoriteViews();
}

function setFolder(value) {
    settings.favoritesFolderId = value || null;
    scheduleSave();
}

function safeFavoriteURL(value) {
    try {
        const url = new URL(value);
        return ["http:", "https:", "file:"].includes(url.protocol) ? url.href : null;
    } catch {
        return null;
    }
}

function createFavorite(item) {
    const url = settings?.favoritesSource === "bookmarks" ? safeFavoriteURL(item.url) : safeIndependentFavoriteURL(item.url);
    if (!url) return null;
    const link = document.createElement("a");
    link.className = "favorite-card";
    link.href = url;
    link.title = item.title;
    link.setAttribute("aria-label", item.title);

    if (typeof item.icon === "string" && item.icon.startsWith("data:image/png;base64,")) {
        const icon = document.createElement("img");
        icon.alt = "";
        icon.src = item.icon;
        link.append(icon);
    } else {
        const icon = document.createElement("span");
        icon.className = "favorite-icon";
        icon.setAttribute("aria-hidden", "true");
        icon.textContent = (item.title || "?").trim().slice(0, 1).toUpperCase() || "?";
        link.append(icon);
    }

    const title = document.createElement("span");
    title.textContent = item.title;
    link.append(title);
    return link;
}

function safeIndependentFavoriteURL(value) {
    try {
        const url = new URL(value);
        return ["http:", "https:", "about:"].includes(url.protocol) && !url.username && !url.password ? url.href : null;
    } catch {
        return null;
    }
}

function renderFavoriteManager() {
    const source = settings?.favoritesSource === "bookmarks" ? "bookmarks" : "favorites";
    const isBookmarkSource = source === "bookmarks";
    document.querySelector("#favorites-source").value = source;

    document.querySelector("#favorite-quick-add").hidden = isBookmarkSource;
    document.querySelector("#independent-favorites-editor").hidden = isBookmarkSource;
    document.querySelector("#bookmark-favorites-controls").hidden = !isBookmarkSource;
    if (isBookmarkSource) return;
    const list = document.querySelector("#favorite-manage-list");
    list.replaceChildren();
    const entries = Array.isArray(settings.favorites) ? settings.favorites : [];
    entries.forEach((item, index) => {
        const row = document.createElement("li");
        const summary = document.createElement("span");
        summary.textContent = `${item.title} — ${item.url}`;
        const edit = document.createElement("button");
        edit.type = "button"; edit.textContent = uiText("Edit");
        edit.addEventListener("click", () => {
            editingFavoriteId = item.id;
            document.querySelector("#favorite-title").value = item.title;
            document.querySelector("#favorite-url").value = item.url;
            document.querySelector("#favorite-save").textContent = uiText("Save changes");
            document.querySelector("#favorite-cancel").hidden = false;
            document.querySelector("#favorite-title").focus();
        });
        const move = (label, offset) => {
            const button = document.createElement("button"); button.type = "button"; button.textContent = label;
            button.disabled = (offset < 0 && index === 0) || (offset > 0 && index === entries.length - 1);
            button.addEventListener("click", () => {
                const target = index + offset; if (target < 0 || target >= entries.length) return;
                [entries[index], entries[target]] = [entries[target], entries[index]];
                settings.favorites = entries; render(); scheduleSave();
            });
            row.append(button);
        };
        const remove = document.createElement("button"); remove.type = "button"; remove.textContent = uiText("Remove");
        remove.addEventListener("click", () => {
            settings.favorites = entries.filter(entry => entry.id !== item.id);
            if (editingFavoriteId === item.id) resetFavoriteEditor();
            render(); scheduleSave();
        });
        row.append(summary, edit); move(uiText("Move up"), -1); move(uiText("Move down"), 1); row.append(remove); list.append(row);
    });
}

function resetFavoriteEditor() {
    editingFavoriteId = null;
    document.querySelector("#favorite-editor-form").reset();
    document.querySelector("#favorite-save").textContent = uiText("Add favorite");
    document.querySelector("#favorite-cancel").hidden = true;
}

function makeFavoriteId() {
    const existing = new Set((settings?.favorites || []).map(item => item.id));
    for (let attempt = 0; attempt < 8; ++attempt) {
        const bytes = new Uint8Array(12);
        if (globalThis.crypto?.getRandomValues) crypto.getRandomValues(bytes);
        else for (let index = 0; index < bytes.length; ++index) bytes[index] = Math.floor(Math.random() * 256);
        const id = `fav-${[...bytes].map(value => value.toString(16).padStart(2, "0")).join("")}`;
        if (!existing.has(id)) return id;
    }
    return null;
}

function renderFavorites(container) {
    container.replaceChildren();
    const rendered = favorites.map(createFavorite).filter(Boolean);
    if (!rendered.length) {
        const empty = document.createElement("p");
        empty.className = "empty-state";
        empty.textContent = settings?.favoritesSource === "bookmarks" ? uiText("No bookmarks in this folder yet.") : uiText("Add a favorite to keep a site close by.");
        container.append(empty);
        return;
    }
    container.append(...rendered);
}

function renderFolderPicker() {
    folderSelect.replaceChildren();
    const root = document.createElement("option");
    root.value = "";
    root.textContent = uiText("Bookmarks bar");
    folderSelect.append(root);
    for (const folder of folders) {
        const option = document.createElement("option");
        option.value = folder.id;
        option.textContent = folder.title;
        folderSelect.append(option);
    }
    const selectedID = settings.favoritesFolderId || "";
    if (selectedID && !folders.some(folder => folder.id === selectedID)) {
        const missing = document.createElement("option");
        missing.value = selectedID;
        missing.textContent = uiText("Unavailable selected folder");
        missing.disabled = true;
        folderSelect.append(missing);
    }
    folderSelect.value = selectedID;
    folderSelect.disabled = false;
    updateFolderStackActions();
}

function updateFolderStackActions() {
    const selected = folderSelect.value;
    const available = typeof selected === "string" && selected.length > 0 && folders.some(folder => folder.id === selected);
    document.querySelector("#favorite-folder-actions").hidden = false;
    const disabled = !settings || settingsConflict || resetPending || !available || pendingBookmarkFolderRequestId !== null;
    folderStackButton.disabled = disabled;
    folderBackgroundButton.disabled = disabled;
}

updateFolderStackActions();

function openSelectedBookmarkFolderAsStack(mode) {
    const folderId = folderSelect.value;
    if (!settings || settingsConflict || resetPending || pendingBookmarkFolderRequestId !== null || !folderId || !folders.some(folder => folder.id === folderId))
        return;
    if (bookmarkFolderRequestId >= Number.MAX_SAFE_INTEGER) {
        folderActionStatus.textContent = uiText("This dashboard has reached its folder-action limit. Reload the page before trying again.");
        return;
    }
    const requestId = ++bookmarkFolderRequestId;
    pendingBookmarkFolderRequestId = requestId;
    updateFolderStackActions();
    folderActionStatus.textContent = mode === "foreground" ? uiText("Opening the bookmark folder as a stack…") : uiText("Adding the bookmark folder stack in the background…");
    ladybird.sendMessage("openDashboardBookmarkFolderAsStack", { requestId, folderId, mode });
}

function renderVisibilityControls() {
    const parent = document.querySelector("#widget-visibility");
    parent.replaceChildren();
    for (const widget of settings.widgets) {
        if (widget.kind === "favorites")
            continue;
        const label = document.createElement("label");
        label.className = "widget-toggle";
        const checkbox = document.createElement("input");
        checkbox.type = "checkbox";
        checkbox.checked = widget.enabled;
        checkbox.addEventListener("change", () => {
            widget.enabled = checkbox.checked;
            render();
            scheduleSave();
        });
        const text = document.createElement("span");
        text.textContent = widgetNames.get(widget.kind);
        label.append(checkbox, text);
        parent.append(label);
    }
}

function formatBytes(value) {
    if (!Number.isFinite(value) || value < 0) return uiText("Unavailable");
    const units = ["B", "KiB", "MiB", "GiB"];
    let amount = value;
    let unit = 0;
    while (amount >= 1024 && unit < units.length - 1) {
        amount /= 1024;
        unit++;
    }
    return `${amount.toFixed(unit === 0 ? 0 : 1)} ${units[unit]}`;
}

function recordResourceSample(data) {
    if (document.visibilityState !== "visible" || !enabledWidget("resources")) return;
    resourceSamples.push({
        receivedAt: Date.now(),
        elapsedMs: performance.now(),
        cpuPercent: validResourceMetric(data?.cpuPercent) ? data.cpuPercent : null,
        memoryBytes: validResourceMetric(data?.memoryBytes) ? data.memoryBytes : null,
    });
    if (resourceSamples.length > MAX_RESOURCE_SAMPLES)
        resourceSamples.splice(0, resourceSamples.length - MAX_RESOURCE_SAMPLES);
}

function makeResourceSparkline(samples, key, color) {
    const namespace = "http://www.w3.org/2000/svg";
    const width = 600;
    const height = 72;
    const inset = 5;
    const values = samples.map(sample => sample[key]).filter(Number.isFinite);
    const svg = document.createElementNS(namespace, "svg");
    svg.classList.add("resource-sparkline");
    svg.setAttribute("viewBox", `0 0 ${width} ${height}`);
    svg.setAttribute("preserveAspectRatio", "none");
    svg.setAttribute("aria-hidden", "true");

    if (values.length === 0)
        return svg;

    const minimum = Math.min(...values);
    const maximum = Math.max(...values);
    const firstTime = samples[0]?.elapsedMs ?? 0;
    const lastTime = samples.at(-1)?.elapsedMs ?? firstTime;
    const timeSpan = Math.max(1, lastTime - firstTime);
    const yFor = value => maximum === minimum
        ? height / 2
        : inset + (maximum - value) / (maximum - minimum) * (height - inset * 2);

    let segment = [];
    let previousTime = null;
    const appendSegment = () => {
        if (segment.length === 1) {
            const point = segment[0];
            const circle = document.createElementNS(namespace, "circle");
            circle.setAttribute("cx", String(point.x));
            circle.setAttribute("cy", String(point.y));
            circle.setAttribute("r", "3");
            circle.setAttribute("fill", color);
            svg.append(circle);
        } else if (segment.length > 1) {
            const line = document.createElementNS(namespace, "polyline");
            line.setAttribute("points", segment.map(point => `${point.x},${point.y}`).join(" "));
            line.setAttribute("fill", "none");
            line.setAttribute("stroke", color);
            line.setAttribute("stroke-width", "2");
            line.setAttribute("vector-effect", "non-scaling-stroke");
            svg.append(line);
        }
        segment = [];
    };

    for (const sample of samples) {
        const value = sample[key];
        if (!Number.isFinite(value) || (previousTime !== null && sample.elapsedMs - previousTime > MAX_RESOURCE_GAP_MS))
            appendSegment();
        if (Number.isFinite(value)) {
            const x = ((sample.elapsedMs - firstTime) / timeSpan) * width;
            segment.push({ x, y: yFor(value) });
            previousTime = sample.elapsedMs;
        } else {
            previousTime = null;
        }
    }
    appendSegment();
    return svg;
}

function appendResourceTrend(content) {
    const trend = document.createElement("section");
    trend.className = "resource-trend";
    trend.dataset.resourceSampleCount = String(resourceSamples.length);
    const heading = document.createElement("h4");
    heading.textContent = uiText("Recent resource trend");
    trend.append(heading);

    const metrics = [
        { key: "cpuPercent", name: "CPU", color: "currentColor", format: value => `${value.toFixed(1)}%` },
        { key: "memoryBytes", name: uiText("Process memory (not total GPU usage)"), color: "Highlight", format: formatBytes },
    ];
    for (const metric of metrics) {
        const values = resourceSamples.filter(sample => Number.isFinite(sample[metric.key]));
        const latest = resourceSamples.at(-1)?.[metric.key];
        const row = document.createElement("figure");
        row.className = "resource-trend-metric";
        const label = document.createElement("figcaption");
        label.textContent = metric.name;
        const latestText = Number.isFinite(latest) ? metric.format(latest) : uiText("Unavailable");
        let rangeText = uiText("No valid samples in retained history.");
        if (values.length > 0) {
            const minimum = Math.min(...values.map(sample => sample[metric.key]));
            const maximum = Math.max(...values.map(sample => sample[metric.key]));
            const start = new Date(values[0].receivedAt).toLocaleString(uiText.locale);
            const end = new Date(values.at(-1).receivedAt).toLocaleString(uiText.locale);
            let gaps = 0;
            let previous = null;
            for (const sample of resourceSamples) {
                if (!Number.isFinite(sample[metric.key])) {
                    if (previous !== null) gaps++;
                    previous = null;
                    continue;
                }
                if (previous !== null && sample.elapsedMs - previous.elapsedMs > MAX_RESOURCE_GAP_MS)
                    gaps++;
                previous = sample;
            }
            const gapText = gaps === 1 ? uiText(" 1 gap shown without connecting the samples.")
                : gaps > 0 ? uiText` ${gaps} gaps shown without connecting the samples.` : "";
            rangeText = uiText`Range ${metric.format(minimum)} to ${metric.format(maximum)} across ${values.length} valid samples, ${start}–${end}.${gapText}`;
        }
        const summary = document.createElement("p");
        summary.className = "resource-trend-summary";
        summary.textContent = uiText`Latest: ${latestText}. ${rangeText}`;
        row.setAttribute("aria-label", uiText`${metric.name}. Latest: ${latestText}. ${rangeText}`);
        row.append(label, makeResourceSparkline(resourceSamples, metric.key, metric.color), summary);
        trend.append(row);
    }
    if (resourceSamples.length === 0) {
        const empty = document.createElement("p");
        empty.className = "muted";
        empty.textContent = uiText("No resource samples yet.");
        trend.append(empty);
    }
    content.append(trend);
}

function appendStats(content) {
    const note = document.createElement("p");
    note.className = "muted";
    const cadence = enabledWidget("resources") ? uiText(" Resource usage refreshes every 5 seconds while this dashboard is visible.") : "";
    note.textContent = `${stats?.label || uiText("Waiting for browser statistics…")}${cadence}`;
    content.append(note);
    if (!stats) {
        appendResourceTrend(content);
        return;
    }
    const list = document.createElement("dl");
    list.className = "stat-list";
    const count = value => (Number.isInteger(value) ? String(value) : uiText("Not available"));
    const entries = [
        ["CPU", validResourceMetric(stats.cpuPercent) ? `${stats.cpuPercent.toFixed(1)}%` : uiText("Unavailable")],
        [uiText("Process memory (not total GPU usage)"), formatBytes(stats.memoryBytes)],
        [uiText("Process PSS"), stats.pssAvailable ? uiText`${formatBytes(stats.pssBytes)} (${stats.pssComplete ? uiText("complete") : uiText("partial")}, ${count(stats.pssProcessCount)} processes)` : uiText("Unavailable (unsupported, restricted, or budget-limited)")],
        [uiText("DRM VRAM estimate"), stats.vramAvailable ? uiText`${formatBytes(stats.vramBytes)} (${stats.vramComplete ? uiText("complete") : uiText("partial")}, ${count(stats.vramClientCount)} clients)` : uiText("Unavailable (DRM stats unsupported or restricted)")],
        [uiText("DRM GTT estimate"), stats.gttAvailable ? uiText`${formatBytes(stats.gttBytes)} (${stats.gttComplete ? uiText("complete") : uiText("partial")}, ${count(stats.gttClientCount)} clients)` : uiText("Unavailable (DRM stats unsupported or restricted)")],
        [uiText("Host available RAM"), formatBytes(stats.hostAvailableBytes)],
        [uiText("Host free swap"), formatBytes(stats.swapFreeBytes)],
        [uiText("Host memory PSI some avg10"), Number.isFinite(stats.psiMemorySomeAvg10) ? `${stats.psiMemorySomeAvg10.toFixed(2)}%` : uiText("Unavailable")],
        [uiText("Host memory PSI full avg10"), Number.isFinite(stats.psiMemoryFullAvg10) ? `${stats.psiMemoryFullAvg10.toFixed(2)}%` : uiText("Unavailable")],
        [uiText("Live views"), Number.isInteger(stats.liveViewCount) ? String(stats.liveViewCount) : uiText("Unavailable")],
        [uiText("Logical tabs"), count(stats.logicalTabCount)],
        [uiText("Dormant tabs"), count(stats.dormantTabCount)],
        [uiText("Loading tabs"), count(stats.loadingTabCount)],
        [uiText("Live tabs"), count(stats.liveTabCount)],
        [uiText("Hibernating tabs"), count(stats.hibernatingTabCount)],
        [uiText("Hibernated tabs"), count(stats.hibernatedTabCount)],
        [uiText("Failed tabs"), count(stats.failedTabCount)],
        [uiText("Stacks"), count(stats.stackCount)],
        [uiText("Materialized tab hosts"), count(stats.materializedHostCount)],
        [uiText("Pending host loads"), count(stats.pendingHostCount)],
    ];
    for (const [name, value] of entries) {
        const term = document.createElement("dt");
        term.textContent = name;
        const data = document.createElement("dd");
        data.textContent = value;
        list.append(term, data);
    }
    content.append(list);
    const caveat = document.createElement("p");
    caveat.className = "muted memory-diagnostics-caveat";
    caveat.textContent = uiText("Process memory and PSS do not capture all GPU allocations. VRAM and GTT are separate DRM client estimates; shared or imported resources can overlap and are not added to RAM. Samples cover only owned browser processes, and inaccessible entries make coverage partial.");
    content.append(caveat);
    appendResourceTrend(content);
}

function appendBlocking(content) {
    if (!stats) {
        content.textContent = uiText("Loading content-blocking settings…");
        return;
    }
    const summary = document.createElement("dl");
    summary.className = "stat-list";
    const state = document.createElement("dt");
    state.textContent = uiText("Filtering");
    const enabled = document.createElement("dd");
    enabled.textContent = stats.contentBlockingEnabled ? uiText("Enabled") : uiText("Disabled");
    const listCount = document.createElement("dt");
    listCount.textContent = uiText("Enabled subscriptions");
    const count = document.createElement("dd");
    count.textContent = String(stats.enabledSubscriptionCount ?? 0);
    const blockedCount = document.createElement("dt");
    blockedCount.textContent = uiText("Reported blocked decisions");
    const reportedCount = document.createElement("dd");
    reportedCount.textContent = typeof stats.reportedBlockedDecisionCount === "string" ? stats.reportedBlockedDecisionCount : uiText("Not available");
    summary.append(state, enabled, listCount, count, blockedCount, reportedCount);
    content.append(summary);
    const reportingNote = document.createElement("p");
    reportingNote.className = "blocking-count-note";
    reportingNote.textContent = uiText("This session since reset; page reports may lag or be lost if a process exits.");
    content.append(reportingNote);
}

function refreshStatsWidgets() {
    refreshResourceWidget();
    const blocking = document.querySelector('[data-widget="blocking"] .widget-content');
    if (blocking) {
        blocking.replaceChildren();
        appendBlocking(blocking);
    }
    const stacks = document.querySelector('[data-widget="stacks"] .widget-content');
    if (stacks) {
        stacks.replaceChildren();
        appendStacks(stacks);
    }
}

function refreshResourceWidget() {
    const resources = document.querySelector('[data-widget="resources"] .widget-content');
    if (!resources) return;
    resources.replaceChildren();
    appendStats(resources);
}

function appendStacks(content) {
    if (!stats?.stackSummariesAvailable) {
        const unavailable = document.createElement("p");
        unavailable.className = "muted";
        unavailable.textContent = uiText("Stack summaries are unavailable for this tab.");
        content.append(unavailable);
        return;
    }

    const summaries = Array.isArray(stats.stackSummaries) ? stats.stackSummaries : [];
    if (summaries.length === 0) {
        const empty = document.createElement("p");
        empty.className = "muted";
        empty.textContent = stats.stackSummariesTruncated ? uiText("Stack list is too large to summarize safely.") : uiText("No stacks in this window.");
        content.append(empty);
        return;
    }

    const list = document.createElement("ul");
    list.className = "stack-summary-list";
    for (const summary of summaries) {
        if (!isCanonicalPositiveDecimalIdentifier(summary.id) || !isCanonicalPositiveDecimalIdentifier(summary.windowId)
            || typeof summary.title !== "string" || !Number.isInteger(summary.depth)
            || !Number.isInteger(summary.directChildCount) || !Number.isInteger(summary.descendantCount))
            continue;
        const item = document.createElement("li");
        item.style.setProperty("--stack-depth", String(Math.max(0, Math.min(summary.depth, 64))));
        const title = document.createElement("strong");
        title.textContent = summary.title || uiText("Untitled stack");
        const counts = document.createElement("span");
        counts.textContent = uiText`${summary.directChildCount} direct items · ${summary.descendantCount} descendants`;
        const open = document.createElement("button");
        open.type = "button";
        open.className = "stack-open-button";
        open.textContent = uiText("Open last active tab");
        open.disabled = pendingStackActivationRequestId !== null || !isCanonicalUnsignedDecimalIdentifier(stats.modelRevision);
        open.addEventListener("click", () => {
            if (pendingStackActivationRequestId !== null || !isCanonicalUnsignedDecimalIdentifier(stats?.modelRevision)) return;
            stackActivationRequestId = stackActivationRequestId >= Number.MAX_SAFE_INTEGER ? 1 : stackActivationRequestId + 1;
            pendingStackActivationRequestId = stackActivationRequestId;
            ladybird.sendMessage("activateDashboardStack", {
                requestId: pendingStackActivationRequestId,
                stackId: summary.id,
                windowId: summary.windowId,
                modelRevision: stats.modelRevision,
            });
            setStatus(uiText("Opening the last active tab in this stack…"));
            open.disabled = true;
        });
        item.append(title, counts, open);
        list.append(item);
    }
    content.append(list);
    if (stats.stackSummariesTruncated) {
        const more = document.createElement("p");
        more.className = "muted";
        more.textContent = uiText("Stack summary is truncated to a bounded list.");
        content.append(more);
    }
}

function isCanonicalPositiveDecimalIdentifier(value) {
    return typeof value === "string" && value.length <= 19 && /^[1-9][0-9]*$/.test(value);
}

function isCanonicalUnsignedDecimalIdentifier(value) {
    return typeof value === "string" && value.length <= 20 && /^(0|[1-9][0-9]*)$/.test(value);
}

function compareDecimalStrings(left, right) {
    if (left.length !== right.length) return left.length < right.length ? -1 : 1;
    return left === right ? 0 : (left < right ? -1 : 1);
}

function incrementDecimalString(value) {
    const digits = value.split("");
    for (let index = digits.length - 1; index >= 0; --index) {
        if (digits[index] !== "9") {
            digits[index] = String(Number(digits[index]) + 1);
            const result = digits.join("");
            return isCanonicalUnsignedDecimalIdentifier(result) && compareDecimalStrings(result, MAX_DASHBOARD_REVISION) <= 0 ? result : null;
        }
        digits[index] = "0";
    }
    const result = `1${digits.join("")}`;
    return isCanonicalUnsignedDecimalIdentifier(result) && compareDecimalStrings(result, MAX_DASHBOARD_REVISION) <= 0 ? result : null;
}

function appendClock(content) {
    const now = new Date();
    const time = document.createElement("div");
    time.className = "clock-value";
    time.id = "clock-value";
    time.textContent = new Intl.DateTimeFormat(uiText.locale, { hour: "numeric", minute: "2-digit" }).format(now);
    const date = document.createElement("div");
    date.className = "clock-date";
    date.id = "clock-date";
    date.textContent = new Intl.DateTimeFormat(uiText.locale, { weekday: "long", month: "long", day: "numeric" }).format(now);
    content.append(time, date);
}

function updateClock() {
    const time = document.querySelector("#clock-value");
    const date = document.querySelector("#clock-date");
    if (!time || !date) return;
    const now = new Date();
    time.textContent = new Intl.DateTimeFormat(uiText.locale, { hour: "numeric", minute: "2-digit" }).format(now);
    date.textContent = new Intl.DateTimeFormat(uiText.locale, { weekday: "long", month: "long", day: "numeric" }).format(now);
}

function appendNotes(content) {
    const textarea = document.createElement("textarea");
    textarea.value = settings.notes;
    textarea.setAttribute("aria-label", uiText("Dashboard notes"));
    textarea.placeholder = uiText("Write a note saved only in this profile or private session…");
    textarea.addEventListener("input", () => {
        settings.notes = textarea.value;
        notesOverBudget = new TextEncoder().encode(textarea.value).length > MAX_NOTES_UTF8_BYTES;
        if (notesOverBudget) {
            setStatus(uiText("Notes exceed the 16 KiB UTF-8 save limit. Your draft is kept here; shorten it to save."));
            return;
        }
        scheduleSave();
    });
    content.append(textarea);
}

function updateWeatherActivity() {
    const active = weatherPageVisible && weatherInViewport && enabledWidget("weather");
    weatherWidget?.setVisible(active);
    weatherWidget?.setEnabled(active);
}

function appendWeather(content) {
    weatherObserver?.disconnect();
    weatherWidget?.dispose();
    const root = document.createElement("div");
    root.className = "weather-widget-root";
    content.append(root);
    weatherWidget = createWeatherWidget({
        root,
        preferences: settings.weather,
        enabled: false,
        onPreferencesChange: preferences => {
            if (!settings || settingsConflict || resetPending) return;
            settings.weather = preferences;
            scheduleSave();
        },
    });
    weatherInViewport = false;
    weatherWidget.setVisible(false);
    weatherWidget.setEnabled(false);
    if (typeof IntersectionObserver === "function") {
        weatherObserver = new IntersectionObserver(entries => {
            weatherInViewport = entries.some(entry => entry.isIntersecting);
            updateWeatherActivity();
        }, { threshold: 0.01 });
        weatherObserver.observe(root);
    } else {
        const bounds = root.getBoundingClientRect();
        weatherInViewport = bounds.bottom > 0 && bounds.top < window.innerHeight;
        updateWeatherActivity();
    }
}

function appendWidgetContent(kind, content) {
    if (kind === "favorites") {
        content.classList.add("favorites-strip");
        renderFavorites(content);
    } else if (kind === "resources") {
        appendStats(content);
    } else if (kind === "blocking") {
        appendBlocking(content);
    } else if (kind === "clock") {
        appendClock(content);
    } else if (kind === "notes") {
        appendNotes(content);
    } else if (kind === "stacks") {
        appendStacks(content);
    } else if (kind === "weather") {
        appendWeather(content);
    }
}

function moveWidget(index, offset) {
    const ordered = settings.widgets.map((widget, position) => ({ widget, position })).filter(entry => entry.widget.kind !== "favorites");
    const movableIndex = ordered.findIndex(entry => entry.position === index);
    const next = movableIndex + offset;
    if (movableIndex < 0 || next < 0 || next >= ordered.length) return;
    const firstPosition = ordered[movableIndex].position;
    const secondPosition = ordered[next].position;
    [settings.widgets[firstPosition], settings.widgets[secondPosition]] = [settings.widgets[secondPosition], settings.widgets[firstPosition]];
    render();
    scheduleSave();
}

function renderWidget(widget, index, movableIndex, movableCount) {
    const card = document.createElement("article");
    card.className = `widget width-${widget.width}`;
    card.dataset.widget = widget.kind;
    const heading = document.createElement("div");
    heading.className = "widget-heading";
    const title = document.createElement("h3");
    title.textContent = widgetNames.get(widget.kind);
    const actions = document.createElement("div");
    actions.className = "widget-actions";

    const drag = document.createElement("button");
    drag.type = "button";
    drag.className = "widget-drag-handle";
    drag.setAttribute("aria-label", uiText`Drag ${widgetNames.get(widget.kind)} to reorder`);
    drag.title = uiText("Drag to reorder");
    drag.innerHTML = '<svg viewBox="0 0 16 16" aria-hidden="true"><path d="M3 4h10M3 8h10M3 12h10" /></svg>';
    bindWidgetPointerDrag(drag, card, widget.kind);

    const menu = document.createElement("details");
    menu.className = "widget-menu";
    const menuSummary = document.createElement("summary");
    menuSummary.setAttribute("aria-label", uiText`More options for ${widgetNames.get(widget.kind)}`);
    menuSummary.title = uiText`More options for ${widgetNames.get(widget.kind)}`;
    menuSummary.innerHTML = '<svg viewBox="0 0 18 18" aria-hidden="true"><circle cx="3" cy="9" r="1.4"/><circle cx="9" cy="9" r="1.4"/><circle cx="15" cy="9" r="1.4"/></svg>';
    const menuItems = document.createElement("div");
    menuItems.className = "widget-menu-items";
    menuItems.setAttribute("aria-label", uiText`${widgetNames.get(widget.kind)} options`);
    const addMenuAction = (label, disabled, callback) => {
        const button = document.createElement("button");
        button.type = "button";
        button.textContent = label;
        button.disabled = disabled;
        button.addEventListener("click", () => {
            menu.open = false;
            callback();
        });
        menuItems.append(button);
    };
    addMenuAction(uiText("Move up"), movableIndex === 0, () => moveWidget(index, -1));
    addMenuAction(uiText("Move down"), movableIndex === movableCount - 1, () => moveWidget(index, 1));
    addMenuAction(widget.width === 2 ? uiText("Make half width") : uiText("Make full width"), false, () => {
        widget.width = widget.width === 2 ? 1 : 2;
        render();
        scheduleSave();
    });
    addMenuAction(uiText("Hide widget"), false, () => {
        widget.enabled = false;
        render();
        scheduleSave();
    });
    menu.append(menuSummary, menuItems);
    actions.append(drag, menu);
    heading.append(title, actions);

    const content = document.createElement("div");
    content.className = "widget-content";
    appendWidgetContent(widget.kind, content);
    card.append(heading, content);
    return card;
}

function clearWidgetDropTargets() {
    for (const card of widgetGrid.querySelectorAll("[data-drop-position]"))
        card.removeAttribute("data-drop-position");
}

function moveWidgetTo(sourceKind, targetKind, after) {
    if (!settings || sourceKind === "favorites" || sourceKind === targetKind) return;
    const source = settings.widgets.findIndex(widget => widget.kind === sourceKind);
    if (source < 0) return;
    const [widget] = settings.widgets.splice(source, 1);
    const target = settings.widgets.findIndex(item => item.kind === targetKind);
    if (target < 0) { settings.widgets.splice(source, 0, widget); return; }
    settings.widgets.splice(target + (after ? 1 : 0), 0, widget);
    render();
    scheduleSave();
}

function findDropTarget(clientX, clientY, sourceCard) {
    for (const card of widgetGrid.querySelectorAll(".widget[data-widget]")) {
        if (card === sourceCard) continue;
        const bounds = card.getBoundingClientRect();
        if (clientX < bounds.left || clientX > bounds.right || clientY < bounds.top || clientY > bounds.bottom) continue;
        const after = Math.abs(clientY - (bounds.top + bounds.height / 2)) < bounds.height * 0.12
            ? clientX >= bounds.left + bounds.width / 2
            : clientY >= bounds.top + bounds.height / 2;
        return { card, after };
    }
    return null;
}

function finishWidgetPointerDrag(event, commit) {
    if (!pointerDrag || event.pointerId !== pointerDrag.pointerId) return;
    const drag = pointerDrag;
    pointerDrag = null;
    drag.card.classList.remove("is-dragging");
    const releaseTarget = commit ? findDropTarget(event.clientX, event.clientY, drag.card) : null;
    const target = releaseTarget || (commit ? drag.target : null);
    const targetKind = target?.card.dataset.widget;
    const after = target?.after === true;
    clearWidgetDropTargets();
    if (drag.handle.hasPointerCapture(event.pointerId)) {
        try { drag.handle.releasePointerCapture(event.pointerId); } catch { }
    }
    if (commit && targetKind)
        moveWidgetTo(drag.sourceKind, targetKind, after);
}

function cancelWidgetPointerDrag() {
    if (!pointerDrag) return;
    const drag = pointerDrag;
    pointerDrag = null;
    drag.card.classList.remove("is-dragging");
    clearWidgetDropTargets();
    if (drag.handle.hasPointerCapture(drag.pointerId)) {
        try { drag.handle.releasePointerCapture(drag.pointerId); } catch { }
    }
}

function bindWidgetPointerDrag(handle, card, sourceKind) {
    handle.addEventListener("pointerdown", event => {
        if (event.button !== 0 || pointerDrag) return;
        event.preventDefault();
        pointerDrag = { pointerId: event.pointerId, handle, card, sourceKind, target: null };
        try {
            handle.setPointerCapture(event.pointerId);
        } catch {
            pointerDrag = null;
            return;
        }
        card.classList.add("is-dragging");
    });
    handle.addEventListener("pointermove", event => {
        if (!pointerDrag || event.pointerId !== pointerDrag.pointerId) return;
        clearWidgetDropTargets();
        pointerDrag.target = findDropTarget(event.clientX, event.clientY, card);
        if (pointerDrag.target)
            pointerDrag.target.card.dataset.dropPosition = pointerDrag.target.after ? "after" : "before";
    });
    handle.addEventListener("pointerup", event => finishWidgetPointerDrag(event, true));
    handle.addEventListener("pointercancel", event => finishWidgetPointerDrag(event, false));
    handle.addEventListener("lostpointercapture", event => finishWidgetPointerDrag(event, false));
}

function stopTimers() {
    clearInterval(statsTimer);
    clearInterval(clockTimer);
    statsTimer = null;
    clockTimer = null;
}

function requestStats() {
    if (document.visibilityState === "visible" && (enabledWidget("resources") || enabledWidget("blocking") || enabledWidget("stacks")))
        ladybird.sendMessage("getDashboardStats", { includeResourceStats: enabledWidget("resources"), includeStackSummaries: enabledWidget("stacks") });
}

function startTimers() {
    stopTimers();
    if (document.visibilityState !== "visible") {
        resourceSamples.length = 0;
        refreshResourceWidget();
        return;
    }
    if (!enabledWidget("resources"))
        resourceSamples.length = 0;
    if (enabledWidget("resources") || enabledWidget("blocking") || enabledWidget("stacks")) {
        requestStats();
        statsTimer = setInterval(requestStats, STATS_POLL_INTERVAL_MS);
    }
    if (enabledWidget("clock")) {
        updateClock();
        clockTimer = setInterval(updateClock, 1000);
    }
}

function requestMostVisited() {
    if (!mostVisitedRequested || !settings || editRevision !== acknowledgedRevision || mostVisitedLoading || typeof globalThis.ladybird?.sendMessage !== "function") return;
    const scope = settings.favoritesSource === "bookmarks" ? `bookmarks:${settings.favoritesFolderId ?? ""}` : "favorites";
    if (mostVisitedScope === scope) return;
    mostVisitedScope = scope;
    mostVisitedLoading = true;
    mostVisitedSection.hidden = false;
    mostVisitedList.replaceChildren();
    mostVisitedStatus.textContent = uiText("Loading most visited…");
    ladybird.sendMessage("getMostVisited", {});
}

function addMostVisitedFavorite(item, url) {
    if (!settings) return;
    if (settingsConflict || resetPending) return;
    if (settings.favoritesSource === "bookmarks") {
        mostVisitedStatus.textContent = uiText("Switch “Show” to “My favorites” to add from here.");
        return;
    }
    if (!safeIndependentFavoriteURL(url)) {
        mostVisitedStatus.textContent = uiText("Ctrl/Cmd-click to open this page.");
        return;
    }
    const entries = Array.isArray(settings.favorites) ? settings.favorites : [];
    if (entries.some(entry => safeIndependentFavoriteURL(entry.url)?.split("#", 1)[0] === url)) {
        mostVisitedStatus.textContent = uiText("Already in your favorites.");
        return;
    }
    if (entries.length >= 512) {
        mostVisitedStatus.textContent = uiText("The favorites list is full.");
        return;
    }
    const id = makeFavoriteId();
    if (!id) {
        mostVisitedStatus.textContent = uiText("Unable to create a unique favorite. Try again.");
        return;
    }
    entries.push({ id, title: item.title || url, url });
    settings.favorites = entries;
    render();
    scheduleSave();
    mostVisitedStatus.textContent = uiText("Added to your favorites.");
}

function renderMostVisited(entries) {
    mostVisitedLoading = false;
    mostVisitedSection.hidden = false;
    mostVisitedList.replaceChildren();
    const rows = Array.isArray(entries) ? entries.slice(0, 10) : [];
    if (!rows.length) {
        mostVisitedStatus.textContent = uiText("No recent visits outside your favorites yet.");
        return;
    }
    for (const item of rows) {
        if (typeof item?.url !== "string" || typeof item?.title !== "string") continue;
        const url = safeIndependentFavoriteURL(item.url) || safeFavoriteURL(item.url);
        if (!url) continue;
        const row = document.createElement("li");
        const link = document.createElement("a");
        link.href = url;
        link.textContent = item.title || url;
        link.title = url;
        link.setAttribute("aria-label", item.title || url);
        link.addEventListener("click", event => {
            if (event.defaultPrevented || event.button !== 0 || event.metaKey || event.ctrlKey || event.shiftKey || event.altKey)
                return;
            event.preventDefault();
            addMostVisitedFavorite(item, url);
        });
        row.append(link);
        mostVisitedList.append(row);
    }
    mostVisitedStatus.textContent = mostVisitedList.childElementCount
        ? uiText("Click to add to your favorites. Ctrl/Cmd-click opens the page.")
        : uiText("No recent visits outside your favorites yet.");
}

function renderFavoriteViews() {
    const fromBookmarks = settings?.favoritesSource === "bookmarks";
    if (!fromBookmarks) {
        favorites = Array.isArray(settings?.favorites) ? settings.favorites : [];
        favoriteCount = favorites.length;
        favoritesTruncated = false;
    }
    favoritesStrip.replaceChildren();
    renderFavorites(favoritesStrip);
    const total = favoriteCount;
    const label = fromBookmarks
        ? (total === 1 ? uiText("favorite from bookmarks") : uiText("favorites from bookmarks"))
        : (total === 1 ? uiText("favorite") : uiText("favorites"));
    document.querySelector("#favorites-summary").textContent = favoritesTruncated
        ? uiText`Showing ${favorites.length} of ${total} ${label}${isPrivate ? uiText(" · bookmark data is read-only") : ""}`
        : `${total} ${label}${isPrivate && fromBookmarks ? uiText(" · bookmark data is read-only") : ""}`;
}

function packWidgetRows() {
    widgetPackingFrame = null;
    const style = getComputedStyle(widgetGrid);
    const rowHeight = Number.parseFloat(style.gridAutoRows);
    const rowGap = Number.parseFloat(style.rowGap);
    if (!Number.isFinite(rowHeight) || rowHeight <= 0 || !Number.isFinite(rowGap)) return;

    for (const card of widgetGrid.querySelectorAll(":scope > .widget")) {
        const height = card.getBoundingClientRect().height;
        if (!Number.isFinite(height) || height <= 0) continue;
        const span = Math.max(1, Math.ceil((height + rowGap) / (rowHeight + rowGap)));
        const value = `span ${span}`;
        if (card.style.gridRowEnd !== value)
            card.style.gridRowEnd = value;
    }
}

function scheduleWidgetPacking() {
    if (widgetPackingFrame !== null || !widgetGrid.isConnected) return;
    widgetPackingFrame = requestAnimationFrame(packWidgetRows);
}

function observeWidgetPacking() {
    widgetPackingObserver?.disconnect();
    widgetPackingObserver = null;
    if (typeof ResizeObserver === "function") {
        widgetPackingObserver = new ResizeObserver(scheduleWidgetPacking);
        for (const card of widgetGrid.querySelectorAll(":scope > .widget"))
            widgetPackingObserver.observe(card);
    }
    scheduleWidgetPacking();
}

function render() {
    if (!settings) return;
    weatherObserver?.disconnect();
    weatherObserver = null;
    widgetPackingObserver?.disconnect();
    widgetPackingObserver = null;
    if (widgetPackingFrame !== null) {
        cancelAnimationFrame(widgetPackingFrame);
        widgetPackingFrame = null;
    }
    weatherInViewport = false;
    weatherWidget?.dispose();
    weatherWidget = null;
    renderFolderPicker();
    renderFavoriteManager();
    renderVisibilityControls();
    renderFavoriteViews();
    widgetGrid.replaceChildren();
    const movable = settings.widgets.filter(widget => widget.kind !== "favorites");
    movable.forEach((widget, movableIndex) => {
        if (!widget.enabled) return;
        const index = settings.widgets.indexOf(widget);
        widgetGrid.append(renderWidget(widget, index, movableIndex, movable.length));
    });
    observeWidgetPacking();
    startTimers();
}

document.querySelector("#favorites-source").addEventListener("change", () => {
    if (!settings || settingsConflict || resetPending) return;
    settings.favoritesSource = document.querySelector("#favorites-source").value;
    render();
    scheduleSave();
});
document.querySelector("#favorite-editor-form").addEventListener("submit", event => {
    event.preventDefault();
    if (!settings || settingsConflict || resetPending || settings.favoritesSource === "bookmarks") return;
    const title = document.querySelector("#favorite-title").value.trim();
    const url = safeIndependentFavoriteURL(document.querySelector("#favorite-url").value.trim());
    const encoder = new TextEncoder();
    if (!title || encoder.encode(title).length > 256 || !url || encoder.encode(url).length > 4096) {
        setStatus(uiText("Enter a name and a valid HTTP, HTTPS, or about address within the size limits.")); return;
    }
    const entries = Array.isArray(settings.favorites) ? [...settings.favorites] : [];
    if (editingFavoriteId) {
        const index = entries.findIndex(item => item.id === editingFavoriteId);
        if (index < 0) { resetFavoriteEditor(); setStatus(uiText("That favorite is no longer available.")); return; }
        entries[index] = { ...entries[index], title, url };
    } else {
        if (entries.length >= 512) { setStatus(uiText("The favorites list is full.")); return; }
        const id = makeFavoriteId();
        if (!id) { setStatus(uiText("Unable to create a unique favorite. Try again.")); return; }
        entries.push({ id, title, url });
    }
    settings.favorites = entries; resetFavoriteEditor(); render(); scheduleSave();
});
document.querySelector("#favorite-cancel").addEventListener("click", resetFavoriteEditor);
document.querySelector("#favorite-quick-add").addEventListener("click", () => {
    document.querySelector("#favorites-customize").open = true;
    document.querySelector("#favorite-title").focus();
});
folderSelect.addEventListener("change", () => {
    setFolder(folderSelect.value);
    updateFolderStackActions();
});
favoritesCustomize.querySelector("summary").addEventListener("click", () => {
    if (!favoritesCustomize.open) {
        mostVisitedRequested = true;
        requestMostVisited();
    }
});
folderStackButton.addEventListener("click", () => openSelectedBookmarkFolderAsStack("foreground"));
folderBackgroundButton.addEventListener("click", () => openSelectedBookmarkFolderAsStack("background"));
document.querySelector("#reset-dashboard").addEventListener("click", () => {
    if (settingsConflict) {
        setStatus(uiText("Dashboard settings changed in another tab. Reload to review before resetting."));
        return;
    }
    if (resetPending || !confirm(uiText("Restore the default dashboard layout and clear dashboard notes?")))
        return;
    const nextRevision = incrementDecimalString(compareDecimalStrings(editRevision, acknowledgedRevision) >= 0 ? editRevision : acknowledgedRevision);
    if (!nextRevision) {
        setStatus(uiText("Dashboard revision limit reached. Reload this page before resetting."));
        return;
    }
    resetPending = true;
    resetRevision = nextRevision;
    editRevision = resetRevision;
    updateFolderStackActions();
    document.querySelector("main").inert = true;
    setStatus(uiText("Restoring defaults…"));
    ladybird.sendMessage("resetDashboard", { revision: resetRevision, expectedRevision: storeRevision });
});
document.addEventListener("visibilitychange", () => {
    startTimers();
    weatherPageVisible = document.visibilityState === "visible";
    updateWeatherActivity();
});
window.addEventListener("blur", cancelWidgetPointerDrag);
window.addEventListener("resize", scheduleWidgetPacking, { passive: true });
document.addEventListener("keydown", event => {
    if (event.key === "Escape" && pointerDrag) {
        event.preventDefault();
        cancelWidgetPointerDrag();
    }
});
window.addEventListener("pagehide", () => {
    cancelWidgetPointerDrag();
    flushPendingSave();
    stopTimers();
    weatherPageVisible = false;
    weatherWidget?.setVisible(false);
    weatherWidget?.setEnabled(false);
    weatherObserver?.disconnect();
    weatherObserver = null;
    widgetPackingObserver?.disconnect();
    widgetPackingObserver = null;
    if (widgetPackingFrame !== null) {
        cancelAnimationFrame(widgetPackingFrame);
        widgetPackingFrame = null;
    }
    weatherWidget?.setVisible(false);
    weatherWidget?.dispose();
    weatherWidget = null;
    resourceSamples.length = 0;
    refreshResourceWidget();
});
window.addEventListener("pageshow", () => {
    startTimers();
    if (settings) render();
});
dashboardSearch.addEventListener("submit", event => {
    event.preventDefault();
    const query = dashboardSearchInput.value.trim();
    if (!query) {
        dashboardSearchStatus.textContent = uiText("Enter a search query.");
        return;
    }
    dashboardSearchStatus.textContent = uiText("Searching…");
    dashboardLocalSearchRequestId = null;
    dashboardLocalSearchResults.replaceChildren();
    dashboardLocalSearchResults.hidden = true;
    ladybird.sendMessage("searchDashboard", { query });
});

document.addEventListener("WebUIMessage", event => {
    const { name, data } = event.detail;
    if (name === "dashboardLoaded") {
        if (settings) {
            applyFavoriteUpdate(data);
            return;
        }
        settings = data.settings;
        updateNewTabBackgroundFallback(data.newTabBackgroundFallback);
        favorites = Array.isArray(data.favorites) ? data.favorites : [];
        favoriteCount = Number.isInteger(data.favoriteCount) ? data.favoriteCount : favorites.length;
        favoritesTruncated = Boolean(data.favoritesTruncated);
        folders = Array.isArray(data.folders) ? data.folders : [];
        isPrivate = Boolean(data.private);
        dashboardSearch.hidden = !Boolean(data.searchFieldEnabled && data.searchFieldOnDashboard);
        storeRevision = isCanonicalUnsignedDecimalIdentifier(data.storeRevision) ? data.storeRevision : "0";
        render();
        if (favoritesCustomize.open) requestMostVisited();
        if (data.favoritesError)
            setStatus(data.favoritesError);
    } else if (name === "dashboardBackgroundChanged") {
        updateNewTabBackgroundFallback(data?.fallback);
    } else if (name === "dashboardLocalSearchResults") {
        if (!isCanonicalUnsignedDecimalIdentifier(data?.requestId)) return;
        dashboardLocalSearchRequestId = data.requestId;
        dashboardLocalSearchResults.replaceChildren();
        const rows = Array.isArray(data.results) ? data.results.slice(0, 8) : [];
        for (const row of rows) {
            if (typeof row?.title !== "string" || typeof row?.url !== "string" || !Number.isInteger(row.index) || row.index < 0 || row.index >= 8) continue;
            const button = document.createElement("button");
            button.type = "button";
            button.setAttribute("role", "listitem");
            const title = document.createElement("span");
            title.textContent = row.title;
            const address = document.createElement("small");
            address.textContent = row.url;
            button.append(title, address);
            button.addEventListener("click", () => {
                if (dashboardLocalSearchRequestId !== data.requestId) return;
                ladybird.sendMessage("activateDashboardLocalSearchResult", { requestId: data.requestId, index: row.index });
            });
            dashboardLocalSearchResults.appendChild(button);
        }
        const hasVisibleResults = dashboardLocalSearchResults.childElementCount > 0;
        dashboardLocalSearchResults.hidden = !hasVisibleResults;
        dashboardSearchStatus.textContent = hasVisibleResults ? uiText("Local results — nothing was sent to a search service.") : uiText("No matching local results.");
    } else if (name === "dashboardSearchResult") {
        dashboardLocalSearchRequestId = null;
        dashboardLocalSearchResults.replaceChildren();
        dashboardLocalSearchResults.hidden = true;
        dashboardSearchStatus.textContent = data?.success ? "" : (data?.message || uiText("Unable to start the search."));
    } else if (name === "dashboardStats") {
        stats = data;
        recordResourceSample(data);
        refreshStatsWidgets();
    } else if (name === "dashboardStackActivationResult") {
        if (data?.requestId !== pendingStackActivationRequestId) return;
        pendingStackActivationRequestId = null;
        setStatus(data.success ? uiText("Opened the stack's last active tab") : (data.message || uiText("Unable to open this stack")));
        requestStats();
    } else if (name === "dashboardBookmarkStackResult") {
        if (data?.requestId !== pendingBookmarkFolderRequestId) return;
        pendingBookmarkFolderRequestId = null;
        updateFolderStackActions();
        folderActionStatus.textContent = data.success
            ? uiText("Bookmark folder opened as a stack.")
            : (data.message || uiText("Unable to open this bookmark folder as a stack."));
        if (data.success)
            requestStats();
    } else if (name === "dashboardSaved") {
        acknowledgeSave(data?.revision, data?.storeRevision);
        if (favoritesCustomize.open) requestMostVisited();
    } else if (name === "dashboardFavorites") {
        applyFavoriteUpdate(data);
    } else if (name === "dashboardMostVisited") {
        renderMostVisited(data?.mostVisited);
        if (typeof data?.message === "string" && data.message)
            mostVisitedStatus.textContent = data.message;
        if (favoritesCustomize.open) requestMostVisited();
    } else if (name === "dashboardUrlOpened") {
        if (data?.success)
            mostVisitedStatus.textContent = uiText("Opened in a background tab.");
        else if (typeof data?.message === "string" && data.message)
            mostVisitedStatus.textContent = data.message;
    } else if (name === "dashboardReset") {
        if (!resetPending || data?.revision !== resetRevision) return;
        clearTimeout(saveTimer);
        saveQueued = false;
        inFlightRevision = null;
        storeRevision = data.storeRevision;
        acknowledgedRevision = data.revision;
        editRevision = data.revision;
        resetRevision = null;
        resetPending = false;
        notesOverBudget = false;
        settings = data.settings;
        favorites = Array.isArray(data.favorites) ? data.favorites : [];
        favoriteCount = Number.isInteger(data.favoriteCount) ? data.favoriteCount : favorites.length;
        favoritesTruncated = Boolean(data.favoritesTruncated);
        folders = Array.isArray(data.folders) ? data.folders : [];
        isPrivate = Boolean(data.private);
        document.querySelector("main").inert = false;
        render();
        setStatus(uiText("Default dashboard restored"));
    } else if (name === "dashboardError") {
        const revision = data?.revision;
        const message = typeof data === "string" ? data : data?.message || uiText("Unable to update dashboard settings");
        if (isCanonicalUnsignedDecimalIdentifier(data?.storeRevision))
            storeRevision = data.storeRevision;
        if (data?.conflict === true) {
            clearTimeout(saveTimer);
            saveQueued = false;
            inFlightRevision = null;
            settingsConflict = true;
            if (resetPending) {
                resetPending = false;
                resetRevision = null;
                document.querySelector("main").inert = false;
            }
            updateFolderStackActions();
            setStatus(message);
            return;
        }
        if (resetPending && (typeof data === "string" || revision === resetRevision)) {
            resetPending = false;
            resetRevision = null;
            document.querySelector("main").inert = false;
            updateFolderStackActions();
            if (saveQueued && inFlightRevision === null && !notesOverBudget)
                sendQueuedSave();
        } else if (revision === inFlightRevision) {
            inFlightRevision = null;
            if (isCanonicalUnsignedDecimalIdentifier(revision) && compareDecimalStrings(editRevision, revision) > 0 || saveQueued) {
                sendQueuedSave();
                return;
            }
        }
        setStatus(message);
    }
});

let dashboardRequested = false;
function initializeDashboard() {
    if (dashboardRequested || typeof globalThis.ladybird?.sendMessage !== "function")
        return;
    dashboardRequested = true;
    document.removeEventListener("WebUILoaded", initializeDashboard);
    ladybird.sendMessage("loadDashboard");
}

document.addEventListener("WebUILoaded", initializeDashboard);
initializeDashboard();
