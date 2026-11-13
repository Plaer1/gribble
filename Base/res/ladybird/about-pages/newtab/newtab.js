/*
 * Copyright (c) 2026-present, the Ladybird developers.
 * SPDX-License-Identifier: BSD-2-Clause
 */

const widgetNames = new Map([
    ["favorites", "Favorites"],
    ["resources", "Browser resources"],
    ["clock", "Clock"],
    ["notes", "Notes"],
    ["blocking", "Content blocking"],
    ["stacks", "Open stacks"],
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
let dashboardLocalSearchRequestId = null;

const MAX_NOTES_UTF8_BYTES = 16 * 1024;
const MAX_DASHBOARD_REVISION = "18446744073709551615";

const widgetGrid = document.querySelector("#widget-grid");
const favoritesStrip = document.querySelector("#favorites-strip");
const folderSelect = document.querySelector("#favorites-folder");
const folderStackButton = document.querySelector("#open-favorites-folder-stack");
const folderBackgroundButton = document.querySelector("#open-favorites-folder-background");
const folderActionStatus = document.querySelector("#favorite-folder-action-status");
const status = document.querySelector("#dashboard-status");
const dashboardSearch = document.querySelector("#dashboard-search");
const dashboardSearchInput = document.querySelector("#dashboard-search-query");
const dashboardSearchStatus = document.querySelector("#dashboard-search-status");
const dashboardLocalSearchResults = document.querySelector("#dashboard-local-search-results");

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
        setStatus("Dashboard revision limit reached. Reload this page before saving again.");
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
        setStatus("Notes exceed the 16 KiB UTF-8 save limit. Your draft is kept here; shorten it to save.");
    else
        setStatus("Saved");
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
    const url = safeFavoriteURL(item.url);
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

function renderFavorites(container) {
    container.replaceChildren();
    const rendered = favorites.map(createFavorite).filter(Boolean);
    if (!rendered.length) {
        const empty = document.createElement("p");
        empty.className = "empty-state";
        empty.textContent = "No favorites in this folder yet.";
        container.append(empty);
        return;
    }
    container.append(...rendered);
}

function renderFolderPicker() {
    folderSelect.replaceChildren();
    const root = document.createElement("option");
    root.value = "";
    root.textContent = "Bookmarks bar";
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
        missing.textContent = "Unavailable selected folder";
        missing.disabled = true;
        folderSelect.append(missing);
    }
    folderSelect.value = selectedID;
    folderSelect.disabled = false;
    folderSelect.closest(".folder-picker").hidden = false;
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
        folderActionStatus.textContent = "This dashboard has reached its folder-action limit. Reload the page before trying again.";
        return;
    }
    const requestId = ++bookmarkFolderRequestId;
    pendingBookmarkFolderRequestId = requestId;
    updateFolderStackActions();
    folderActionStatus.textContent = mode === "foreground" ? "Opening the bookmark folder as a stack…" : "Adding the bookmark folder stack in the background…";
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
    if (!Number.isFinite(value) || value < 0) return "Unavailable";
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
    heading.textContent = "Recent resource trend";
    trend.append(heading);

    const metrics = [
        { key: "cpuPercent", name: "CPU", color: "currentColor", format: value => `${value.toFixed(1)}%` },
        { key: "memoryBytes", name: "Process memory", color: "Highlight", format: formatBytes },
    ];
    for (const metric of metrics) {
        const values = resourceSamples.filter(sample => Number.isFinite(sample[metric.key]));
        const latest = resourceSamples.at(-1)?.[metric.key];
        const row = document.createElement("figure");
        row.className = "resource-trend-metric";
        const label = document.createElement("figcaption");
        label.textContent = metric.name;
        const latestText = Number.isFinite(latest) ? metric.format(latest) : "Unavailable";
        let rangeText = "No valid samples in retained history.";
        if (values.length > 0) {
            const minimum = Math.min(...values.map(sample => sample[metric.key]));
            const maximum = Math.max(...values.map(sample => sample[metric.key]));
            const start = new Date(values[0].receivedAt).toLocaleString();
            const end = new Date(values.at(-1).receivedAt).toLocaleString();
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
            const gapText = gaps > 0 ? ` ${gaps} gap${gaps === 1 ? "" : "s"} shown without connecting the samples.` : "";
            rangeText = `Range ${metric.format(minimum)} to ${metric.format(maximum)} across ${values.length} valid samples, ${start}–${end}.${gapText}`;
        }
        const summary = document.createElement("p");
        summary.className = "resource-trend-summary";
        summary.textContent = `Latest: ${latestText}. ${rangeText}`;
        row.setAttribute("aria-label", `${metric.name}. Latest: ${latestText}. ${rangeText}`);
        row.append(label, makeResourceSparkline(resourceSamples, metric.key, metric.color), summary);
        trend.append(row);
    }
    if (resourceSamples.length === 0) {
        const empty = document.createElement("p");
        empty.className = "muted";
        empty.textContent = "No resource samples yet.";
        trend.append(empty);
    }
    content.append(trend);
}

function appendStats(content) {
    const note = document.createElement("p");
    note.className = "muted";
    const cadence = enabledWidget("resources") ? " Resource usage refreshes every 5 seconds while this dashboard is visible." : "";
    note.textContent = `${stats?.label || "Waiting for browser statistics…"}${cadence}`;
    content.append(note);
    if (!stats) {
        appendResourceTrend(content);
        return;
    }
    const list = document.createElement("dl");
    list.className = "stat-list";
    const count = value => (Number.isInteger(value) ? String(value) : "Not available");
    const entries = [
        ["CPU", validResourceMetric(stats.cpuPercent) ? `${stats.cpuPercent.toFixed(1)}%` : "Unavailable"],
        ["Process memory", formatBytes(stats.memoryBytes)],
        ["Live views", Number.isInteger(stats.liveViewCount) ? String(stats.liveViewCount) : "Unavailable"],
        ["Logical tabs", count(stats.logicalTabCount)],
        ["Dormant tabs", count(stats.dormantTabCount)],
        ["Loading tabs", count(stats.loadingTabCount)],
        ["Live tabs", count(stats.liveTabCount)],
        ["Hibernating tabs", count(stats.hibernatingTabCount)],
        ["Hibernated tabs", count(stats.hibernatedTabCount)],
        ["Failed tabs", count(stats.failedTabCount)],
        ["Stacks", count(stats.stackCount)],
        ["Materialized tab hosts", count(stats.materializedHostCount)],
        ["Pending host loads", count(stats.pendingHostCount)],
    ];
    for (const [name, value] of entries) {
        const term = document.createElement("dt");
        term.textContent = name;
        const data = document.createElement("dd");
        data.textContent = value;
        list.append(term, data);
    }
    content.append(list);
    appendResourceTrend(content);
}

function appendBlocking(content) {
    if (!stats) {
        content.textContent = "Loading content-blocking settings…";
        return;
    }
    const summary = document.createElement("dl");
    summary.className = "stat-list";
    const state = document.createElement("dt");
    state.textContent = "Filtering";
    const enabled = document.createElement("dd");
    enabled.textContent = stats.contentBlockingEnabled ? "Enabled" : "Disabled";
    const listCount = document.createElement("dt");
    listCount.textContent = "Enabled subscriptions";
    const count = document.createElement("dd");
    count.textContent = String(stats.enabledSubscriptionCount ?? 0);
    const blockedCount = document.createElement("dt");
    blockedCount.textContent = "Reported blocked decisions";
    const reportedCount = document.createElement("dd");
    reportedCount.textContent = typeof stats.reportedBlockedDecisionCount === "string" ? stats.reportedBlockedDecisionCount : "Not available";
    summary.append(state, enabled, listCount, count, blockedCount, reportedCount);
    content.append(summary);
    const reportingNote = document.createElement("p");
    reportingNote.className = "blocking-count-note";
    reportingNote.textContent = "This session since reset; page reports may lag or be lost if a process exits.";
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
        unavailable.textContent = "Stack summaries are unavailable for this tab.";
        content.append(unavailable);
        return;
    }

    const summaries = Array.isArray(stats.stackSummaries) ? stats.stackSummaries : [];
    if (summaries.length === 0) {
        const empty = document.createElement("p");
        empty.className = "muted";
        empty.textContent = stats.stackSummariesTruncated ? "Stack list is too large to summarize safely." : "No stacks in this window.";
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
        title.textContent = summary.title || "Untitled stack";
        const counts = document.createElement("span");
        counts.textContent = `${summary.directChildCount} direct items · ${summary.descendantCount} descendants`;
        const open = document.createElement("button");
        open.type = "button";
        open.className = "stack-open-button";
        open.textContent = "Open last active tab";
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
            setStatus("Opening the last active tab in this stack…");
            open.disabled = true;
        });
        item.append(title, counts, open);
        list.append(item);
    }
    content.append(list);
    if (stats.stackSummariesTruncated) {
        const more = document.createElement("p");
        more.className = "muted";
        more.textContent = "Stack summary is truncated to a bounded list.";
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
    time.textContent = new Intl.DateTimeFormat(undefined, { hour: "numeric", minute: "2-digit" }).format(now);
    const date = document.createElement("div");
    date.className = "clock-date";
    date.id = "clock-date";
    date.textContent = new Intl.DateTimeFormat(undefined, { weekday: "long", month: "long", day: "numeric" }).format(now);
    content.append(time, date);
}

function updateClock() {
    const time = document.querySelector("#clock-value");
    const date = document.querySelector("#clock-date");
    if (!time || !date) return;
    const now = new Date();
    time.textContent = new Intl.DateTimeFormat(undefined, { hour: "numeric", minute: "2-digit" }).format(now);
    date.textContent = new Intl.DateTimeFormat(undefined, { weekday: "long", month: "long", day: "numeric" }).format(now);
}

function appendNotes(content) {
    const textarea = document.createElement("textarea");
    textarea.value = settings.notes;
    textarea.setAttribute("aria-label", "Dashboard notes");
    textarea.placeholder = "Write a note saved only in this profile or private session…";
    textarea.addEventListener("input", () => {
        settings.notes = textarea.value;
        notesOverBudget = new TextEncoder().encode(textarea.value).length > MAX_NOTES_UTF8_BYTES;
        if (notesOverBudget) {
            setStatus("Notes exceed the 16 KiB UTF-8 save limit. Your draft is kept here; shorten it to save.");
            return;
        }
        scheduleSave();
    });
    content.append(textarea);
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

    const up = document.createElement("button");
    up.type = "button";
    up.textContent = "↑";
    up.setAttribute("aria-label", `Move ${widgetNames.get(widget.kind)} up`);
    up.disabled = movableIndex === 0;
    up.addEventListener("click", () => moveWidget(index, -1));
    const down = document.createElement("button");
    down.type = "button";
    down.textContent = "↓";
    down.setAttribute("aria-label", `Move ${widgetNames.get(widget.kind)} down`);
    down.disabled = movableIndex === movableCount - 1;
    down.addEventListener("click", () => moveWidget(index, 1));
    const width = document.createElement("button");
    width.type = "button";
    width.textContent = widget.width === 2 ? "½" : "↔";
    width.setAttribute("aria-label", `Change ${widgetNames.get(widget.kind)} width`);
    width.addEventListener("click", () => {
        widget.width = widget.width === 2 ? 1 : 2;
        render();
        scheduleSave();
    });
    const hide = document.createElement("button");
    hide.type = "button";
    hide.textContent = "×";
    hide.setAttribute("aria-label", `Hide ${widgetNames.get(widget.kind)}`);
    hide.addEventListener("click", () => {
        widget.enabled = false;
        render();
        scheduleSave();
    });
    actions.append(up, down, width, hide);
    heading.append(title, actions);

    const content = document.createElement("div");
    content.className = "widget-content";
    appendWidgetContent(widget.kind, content);
    card.append(heading, content);
    return card;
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

function renderFavoriteViews() {
    favoritesStrip.replaceChildren();
    renderFavorites(favoritesStrip);
    const total = favoriteCount;
    document.querySelector("#favorites-summary").textContent = favoritesTruncated
        ? `Showing ${favorites.length} of ${total} saved sites${isPrivate ? " · bookmark data is read-only" : ""}`
        : `${total} saved sites${isPrivate ? " · bookmark data is read-only" : ""}`;
}

function render() {
    if (!settings) return;
    renderFolderPicker();
    renderVisibilityControls();
    renderFavoriteViews();

    widgetGrid.replaceChildren();
    const movable = settings.widgets.filter(widget => widget.kind !== "favorites");
    movable.forEach((widget, movableIndex) => {
        if (!widget.enabled) return;
        const index = settings.widgets.indexOf(widget);
        widgetGrid.append(renderWidget(widget, index, movableIndex, movable.length));
    });
    startTimers();
}

folderSelect.addEventListener("change", () => {
    setFolder(folderSelect.value);
    updateFolderStackActions();
});
folderStackButton.addEventListener("click", () => openSelectedBookmarkFolderAsStack("foreground"));
folderBackgroundButton.addEventListener("click", () => openSelectedBookmarkFolderAsStack("background"));
document.querySelector("#reset-dashboard").addEventListener("click", () => {
    if (settingsConflict) {
        setStatus("Dashboard settings changed in another tab. Reload to review before resetting.");
        return;
    }
    if (resetPending || !confirm("Restore the default dashboard layout and clear dashboard notes?"))
        return;
    const nextRevision = incrementDecimalString(compareDecimalStrings(editRevision, acknowledgedRevision) >= 0 ? editRevision : acknowledgedRevision);
    if (!nextRevision) {
        setStatus("Dashboard revision limit reached. Reload this page before resetting.");
        return;
    }
    resetPending = true;
    resetRevision = nextRevision;
    editRevision = resetRevision;
    updateFolderStackActions();
    document.querySelector("main").inert = true;
    setStatus("Restoring defaults…");
    ladybird.sendMessage("resetDashboard", { revision: resetRevision, expectedRevision: storeRevision });
});
document.addEventListener("visibilitychange", startTimers);
window.addEventListener("pagehide", () => {
    flushPendingSave();
    stopTimers();
    resourceSamples.length = 0;
    refreshResourceWidget();
});
window.addEventListener("pageshow", startTimers);
dashboardSearch.addEventListener("submit", event => {
    event.preventDefault();
    const query = dashboardSearchInput.value.trim();
    if (!query) {
        dashboardSearchStatus.textContent = "Enter a search query.";
        return;
    }
    dashboardSearchStatus.textContent = "Searching…";
    dashboardLocalSearchRequestId = null;
    dashboardLocalSearchResults.replaceChildren();
    dashboardLocalSearchResults.hidden = true;
    ladybird.sendMessage("searchDashboard", { query });
});

document.addEventListener("WebUILoaded", () => ladybird.sendMessage("loadDashboard"));
document.addEventListener("WebUIMessage", event => {
    const { name, data } = event.detail;
    if (name === "dashboardLoaded") {
        if (settings) {
            applyFavoriteUpdate(data);
            return;
        }
        settings = data.settings;
        favorites = Array.isArray(data.favorites) ? data.favorites : [];
        favoriteCount = Number.isInteger(data.favoriteCount) ? data.favoriteCount : favorites.length;
        favoritesTruncated = Boolean(data.favoritesTruncated);
        folders = Array.isArray(data.folders) ? data.folders : [];
        isPrivate = Boolean(data.private);
        dashboardSearch.hidden = !Boolean(data.searchFieldEnabled && data.searchFieldOnDashboard);
        storeRevision = isCanonicalUnsignedDecimalIdentifier(data.storeRevision) ? data.storeRevision : "0";
        render();
        if (data.favoritesError)
            setStatus(data.favoritesError);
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
        dashboardSearchStatus.textContent = hasVisibleResults ? "Local results — nothing was sent to a search service." : "No matching local results.";
    } else if (name === "dashboardSearchResult") {
        dashboardLocalSearchRequestId = null;
        dashboardLocalSearchResults.replaceChildren();
        dashboardLocalSearchResults.hidden = true;
        dashboardSearchStatus.textContent = data?.success ? "" : (data?.message || "Unable to start the search.");
    } else if (name === "dashboardStats") {
        stats = data;
        recordResourceSample(data);
        refreshStatsWidgets();
    } else if (name === "dashboardStackActivationResult") {
        if (data?.requestId !== pendingStackActivationRequestId) return;
        pendingStackActivationRequestId = null;
        setStatus(data.success ? "Opened the stack's last active tab" : (data.message || "Unable to open this stack"));
        requestStats();
    } else if (name === "dashboardBookmarkStackResult") {
        if (data?.requestId !== pendingBookmarkFolderRequestId) return;
        pendingBookmarkFolderRequestId = null;
        updateFolderStackActions();
        folderActionStatus.textContent = data.success
            ? "Bookmark folder opened as a stack."
            : (data.message || "Unable to open this bookmark folder as a stack.");
        if (data.success)
            requestStats();
    } else if (name === "dashboardSaved") {
        acknowledgeSave(data?.revision, data?.storeRevision);
    } else if (name === "dashboardFavorites") {
        applyFavoriteUpdate(data);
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
        setStatus("Default dashboard restored");
    } else if (name === "dashboardError") {
        const revision = data?.revision;
        const message = typeof data === "string" ? data : data?.message || "Unable to update dashboard settings";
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
