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
let statsTimer = null;
let clockTimer = null;
let saveTimer = null;
let editRevision = 0;
let acknowledgedRevision = 0;
let inFlightRevision = null;
let saveQueued = false;
let resetPending = false;
let resetRevision = null;
let notesOverBudget = false;

const MAX_NOTES_UTF8_BYTES = 16 * 1024;

const widgetGrid = document.querySelector("#widget-grid");
const favoritesStrip = document.querySelector("#favorites-strip");
const folderSelect = document.querySelector("#favorites-folder");
const status = document.querySelector("#dashboard-status");

function setStatus(message) {
    status.textContent = message;
}

function enabledWidget(kind) {
    return settings?.widgets.some(widget => widget.kind === kind && widget.enabled) ?? false;
}

function scheduleSave() {
    if (!settings || resetPending || notesOverBudget) return;
    editRevision = Math.max(editRevision, acknowledgedRevision) + 1;
    saveQueued = true;
    clearTimeout(saveTimer);
    saveTimer = setTimeout(sendQueuedSave, 150);
}

function sendQueuedSave() {
    if (resetPending || notesOverBudget || inFlightRevision !== null || !saveQueued) return;
    saveQueued = false;
    inFlightRevision = editRevision;
    ladybird.sendMessage("saveDashboard", {
        revision: inFlightRevision,
        settings: JSON.parse(JSON.stringify(settings)),
    });
}

function acknowledgeSave(revision) {
    if (!Number.isSafeInteger(revision) || revision < acknowledgedRevision || revision <= 0) return;
    acknowledgedRevision = revision;
    if (inFlightRevision === revision)
        inFlightRevision = null;
    if (editRevision > revision || saveQueued) {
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
    if (!settings || resetPending || notesOverBudget || editRevision <= acknowledgedRevision || editRevision === inFlightRevision)
        return;
    saveQueued = false;
    inFlightRevision = editRevision;
    ladybird.sendMessage("saveDashboard", {
        revision: inFlightRevision,
        settings: JSON.parse(JSON.stringify(settings)),
    });
}

function applyFavoriteUpdate(data) {
    if (data.revision !== undefined) {
        if (data.revision !== editRevision || inFlightRevision !== null || saveQueued)
            return;
    } else if (editRevision > acknowledgedRevision || inFlightRevision !== null || saveQueued) {
        return;
    }
    favorites = Array.isArray(data.favorites) ? data.favorites : [];
    favoriteCount = Number.isInteger(data.favoriteCount) ? data.favoriteCount : favorites.length;
    favoritesTruncated = Boolean(data.favoritesTruncated);
    if (Array.isArray(data.folders)) {
        folders = data.folders;
        if (document.activeElement !== folderSelect)
            renderFolderPicker();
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
    if (isPrivate) {
        const empty = document.createElement("p");
        empty.className = "empty-state";
        empty.textContent = "Favorites from your regular profile are hidden in private browsing.";
        container.append(empty);
        return;
    }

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
    folderSelect.disabled = isPrivate;
    folderSelect.closest(".folder-picker").hidden = isPrivate;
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

function appendStats(content) {
    const note = document.createElement("p");
    note.className = "muted";
    note.textContent = stats?.label || "Waiting for browser statistics…";
    content.append(note);
    if (!stats) return;
    const list = document.createElement("dl");
    list.className = "stat-list";
    const count = value => (Number.isInteger(value) ? String(value) : "Not available");
    const entries = [
        ["CPU", Number.isFinite(stats.cpuPercent) ? `${stats.cpuPercent.toFixed(1)}%` : "Unavailable"],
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
    blockedCount.textContent = "Blocked requests";
    const unavailable = document.createElement("dd");
    unavailable.textContent = stats.blockedRequestCount == null ? "Not available" : String(stats.blockedRequestCount);
    summary.append(state, enabled, listCount, count, blockedCount, unavailable);
    content.append(summary);
}

function refreshStatsWidgets() {
    const resources = document.querySelector('[data-widget="resources"] .widget-content');
    if (resources) {
        resources.replaceChildren();
        appendStats(resources);
    }
    const blocking = document.querySelector('[data-widget="blocking"] .widget-content');
    if (blocking) {
        blocking.replaceChildren();
        appendBlocking(blocking);
    }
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
        const message = document.createElement("p");
        message.className = "muted";
        message.textContent = "Open-stack data is not available yet.";
        content.append(message);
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
    if (document.visibilityState === "visible" && (enabledWidget("resources") || enabledWidget("blocking")))
        ladybird.sendMessage("getDashboardStats");
}

function startTimers() {
    stopTimers();
    if (document.visibilityState !== "visible") return;
    if (enabledWidget("resources") || enabledWidget("blocking")) {
        requestStats();
        statsTimer = setInterval(requestStats, 1000);
    }
    if (enabledWidget("clock")) {
        updateClock();
        clockTimer = setInterval(updateClock, 1000);
    }
}

function renderFavoriteViews() {
    favoritesStrip.replaceChildren();
    renderFavorites(favoritesStrip);
    const total = isPrivate ? 0 : favoriteCount;
    document.querySelector("#favorites-summary").textContent = isPrivate
        ? "Regular-profile favorites are omitted in private browsing."
        : favoritesTruncated
            ? `Showing ${favorites.length} of ${total} saved sites`
            : `${total} saved sites`;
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

folderSelect.addEventListener("change", () => setFolder(folderSelect.value));
document.querySelector("#reset-dashboard").addEventListener("click", () => {
    if (resetPending || !confirm("Restore the default dashboard layout and clear dashboard notes?"))
        return;
    resetPending = true;
    resetRevision = Math.max(editRevision, acknowledgedRevision) + 1;
    editRevision = resetRevision;
    document.querySelector("main").inert = true;
    setStatus("Restoring defaults…");
    ladybird.sendMessage("resetDashboard", { revision: resetRevision });
});
document.addEventListener("visibilitychange", startTimers);
window.addEventListener("pagehide", () => {
    flushPendingSave();
    stopTimers();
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
        render();
        if (data.favoritesError)
            setStatus(data.favoritesError);
    } else if (name === "dashboardStats") {
        stats = data;
        refreshStatsWidgets();
    } else if (name === "dashboardSaved") {
        acknowledgeSave(data?.revision);
    } else if (name === "dashboardFavorites") {
        applyFavoriteUpdate(data);
    } else if (name === "dashboardReset") {
        if (!resetPending || data?.revision !== resetRevision) return;
        clearTimeout(saveTimer);
        saveQueued = false;
        inFlightRevision = null;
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
        if (resetPending && (typeof data === "string" || revision === resetRevision)) {
            resetPending = false;
            resetRevision = null;
            document.querySelector("main").inert = false;
            if (saveQueued && inFlightRevision === null && !notesOverBudget)
                sendQueuedSave();
        } else if (revision === inFlightRevision) {
            inFlightRevision = null;
            if (editRevision > revision || saveQueued) {
                sendQueuedSave();
                return;
            }
        }
        setStatus(message);
    }
});
