/*
 * Copyright (c) 2026-present, Gribble contributors.
 * SPDX-License-Identifier: BSD-2-Clause
 */

import { createVisualizer } from "./visualizer.js";

const byId = id => document.getElementById(id);
const catalogKinds = {
    track: "Tracks",
    album: "Albums",
    artist: "Artists",
    playlist: "Playlists",
    mix: "Mixes",
};
const libraryKinds = ["track", "album", "artist", "playlist"];
const maximumQueueSize = 250;
const maximumResultCount = 500;
const libraryCacheLifetime = 60_000;
const railPageSize = 8;
const maximumRailItems = 96;
const playlistSources = ["ownedPlaylists", "playlist"];

let requestId = 0;
const pendingRequests = new Map();

function request(action, args = {}) {
    return new Promise((resolve, reject) => {
        const bridge = globalThis.ladybird;
        if (typeof bridge?.sendMessage !== "function") {
            reject(new Error("The Gribble music service is unavailable."));
            return;
        }
        const id = ++requestId;
        const timer = setTimeout(() => {
            pendingRequests.delete(id);
            reject(new Error("The music service did not respond."));
        }, 30_000);
        pendingRequests.set(id, { resolve, reject, timer });
        bridge.sendMessage("tidalRequest", { id, action, args });
    });
}

document.addEventListener("WebUIMessage", event => {
    const { name, data } = event.detail ?? {};
    if (name === "tidalAccount") {
        updateAccount(data);
    } else if (name === "tidalPlayback") {
        updatePlayback(data);
        visualizer.updatePlayback(data);
    } else if (name === "tidalVisualization") {
        visualizer.receive(data);
    } else if (name === "tidalResponse") {
        const pending = pendingRequests.get(data?.id);
        if (!pending)
            return;
        pendingRequests.delete(data.id);
        clearTimeout(pending.timer);
        if (data.ok) {
            pending.resolve(data.data ?? {});
        } else {
            const error = new Error(data.error?.message || "The music request could not be completed.");
            error.code = data.error?.code;
            pending.reject(error);
        }
    }
});

function setStatus(id, text, error = false) {
    const element = byId(id);
    if (element.textContent !== text)
        element.textContent = text;
    element.classList.toggle("error", error);
}

function textOf(value, limit = 256) {
    return typeof value === "string" ? value.slice(0, limit) : "";
}

function itemForDisplay(item) {
    if (!item || !Object.hasOwn(catalogKinds, item.kind))
        return null;
    if (typeof item.id !== "string" || !item.id || item.id.length > 128)
        return null;
    return {
        id: item.id, kind: item.kind,
        title: textOf(item.title) || "Untitled",
        subtitle: textOf(item.subtitle),
        artwork: safeArtwork(item.artwork),
        hasArtwork: item.hasArtwork === true,
        duration: Number.isFinite(item.durationSeconds) ? item.durationSeconds : null,
        albumTitle: textOf(item.albumTitle),
        addedAt: textOf(item.addedAt, 48),
        activityAt: textOf(item.activityAt, 48),
        activityType: textOf(item.activityType, 64),
        seen: typeof item.seen === "boolean" ? item.seen : null,
        itemCount: Number.isSafeInteger(item.itemCount) && item.itemCount >= 0 ? item.itemCount : null,
        trackArtistId: textOf(item.trackArtistId, 128),
        albumId: textOf(item.albumId, 128),
        entryId: textOf(item.entryId, 128),
        favorited: Boolean(item.favorited),
        canEdit: Boolean(item.canEdit),
    };
}

function safeArtwork(value) {
    if (typeof value !== "string" || value.length > 2048)
        return "";
    if (account.fixture && (value === "resource://ladybird/about-pages/tidal/fixture-cover-96.svg"
        || value === "resource://ladybird/about-pages/tidal/fixture-cover-640.svg"))
        return value;
    try {
        const url = new URL(value);
        if (url.origin === "https://resources.tidal.com" && !url.username && !url.password && /^\/images\//.test(url.pathname))
            return url.href;
    } catch {
        // Invalid metadata falls back to the standard cover.
    }
    return "";
}

function element(tag, className, text) {
    const node = document.createElement(tag);
    if (className)
        node.className = className;
    if (text)
        node.textContent = text;
    return node;
}

function button(text, callback, className, label) {
    const result = element("button", className, text);
    result.type = "button";
    if (label) {
        result.setAttribute("aria-label", label);
        result.title = label;
    }
    result.addEventListener("click", callback);
    return result;
}

function putCover(container, artwork) {
    if (!artwork) {
        container.textContent = "♫";
        container.style.removeProperty("--cover-ratio");
        return;
    }
    if (container.firstElementChild?.getAttribute("src") === artwork)
        return;
    const image = element("img");
    image.alt = "";
    image.loading = "lazy";
    image.referrerPolicy = "no-referrer";
    image.addEventListener("load", () => {
        if (container.firstElementChild === image && image.naturalWidth && image.naturalHeight)
            container.style.setProperty("--cover-ratio", `${image.naturalWidth} / ${image.naturalHeight}`);
    });
    image.addEventListener("error", () => {
        if (container.firstElementChild === image)
            container.textContent = "♫";
    });
    image.src = artwork;
    container.replaceChildren(image);
}

const account = {};
let view = { type: "home" };
let activeDetail = null;
let activeItems = [];
let nextCursor = null;
let retryCursor = null;
let viewRevision = 0;
let loading = false;
const backStack = [];
const favoriteStates = new Map();
const libraryPages = new Map();
const providerPages = new Map();
let providerSections = [];
let providerTabs = [];
let collectionRevision = 0;
let libraryLane = Promise.resolve();
let railRevision = 0;
let railLoading = false;
let homeAccessDenied = false;
let railRows = [];
let railFolderPath = [];
let railRetryAppend = null;
let railLimit = railPageSize;
let railCursor = null;

function readLibraryPage(source, cursor = null) {
    const now = Date.now();
    const cached = !cursor && libraryPages.get(source);
    if (cached && now - cached.started < libraryCacheLifetime)
        return cached.promise;
    const revision = collectionRevision;
    const promise = libraryLane.then(() => {
        if (revision !== collectionRevision)
            throw new Error("The account session changed.");
        if (source === "ownedPlaylists")
            return request(source, { cursor });
        return request("library", { kind: source, cursor });
    });
    libraryLane = promise.catch(() => {});
    if (!cursor) {
        libraryPages.set(source, { started: now, promise });
        promise.catch(() => {
            if (libraryPages.get(source)?.promise === promise)
                libraryPages.delete(source);
        });
    }
    return promise;
}

function displayItems(items) {
    return Array.isArray(items) ? items.slice(0, 100).map(itemForDisplay).filter(Boolean) : [];
}

function itemKey(item) {
    return `${item.kind}/${item.id}`;
}

function uniqueItems(items) {
    const byKey = new Map();
    for (const item of items) {
        const key = itemKey(item);
        const previous = byKey.get(key);
        if (!previous) {
            byKey.set(key, item);
        } else if ((!previous.addedAt && item.addedAt) || (!previous.artwork && item.artwork)) {
            byKey.set(key, { ...previous, addedAt: previous.addedAt || item.addedAt, artwork: previous.artwork || item.artwork, hasArtwork: previous.hasArtwork || item.hasArtwork });
        }
    }
    return Array.from(byKey.values());
}

async function playlistPage(cursors = null, stillCurrent = () => true) {
    const items = [];
    const next = {};
    let attempted = 0;
    let failures = 0;
    let failureMessage = "";
    for (const source of playlistSources) {
        if (!stillCurrent())
            break;
        const cursor = cursors?.[source];
        if (cursors && !cursor)
            continue;
        if (source === "ownedPlaylists" && account.capabilities?.ownedPlaylists === false)
            continue;
        if (source === "playlist" && account.capabilities?.library === false)
            continue;
        attempted++;
        try {
            const data = await readLibraryPage(source, cursor);
            items.push(...displayItems(data.items).filter(item => item.kind === "playlist"));
            if (typeof data.nextCursor === "string" && data.nextCursor && data.nextCursor !== cursor)
                next[source] = data.nextCursor;
        } catch (error) {
            failures++;
            failureMessage = textOf(error.message, 250);
            if (cursor)
                next[source] = cursor;
        }
    }
    return { items: uniqueItems(items), nextCursor: Object.keys(next).length ? next : null, failureMessage, unavailable: attempted > 0 && failures === attempted };
}

function playlistFolderRow(item) {
    if (item?.kind === "playlist")
        return itemForDisplay(item);
    if (item?.kind !== "folder")
        return null;
    const id = safeProviderSlug(item.id);
    const title = textOf(item.title, 250).trim();
    if (!id || id === "root" || !title || railFolderPath.length >= 16 || railFolderPath.some(folder => folder.id === id))
        return null;
    const itemCount = Number.isSafeInteger(item.itemCount) && item.itemCount >= 0 ? item.itemCount : null;
    return { kind: "folder", id, title, itemCount };
}

function openPlaylistFolder(folder) {
    railFolderPath.push(folder);
    const load = loadPlaylistRail();
    byId("rail-folder-up").focus();
    return load;
}

function renderPlaylistRail(message = "") {
    const currentFolder = railFolderPath.at(-1);
    byId("rail-folder-path").hidden = !currentFolder;
    byId("rail-folder-name").textContent = currentFolder?.title ?? "";
    const fragment = document.createDocumentFragment();
    for (const item of railRows.slice(0, railLimit)) {
        const row = element("li");
        const open = button("", () => item.kind === "folder" ? openPlaylistFolder(item)
            : navigate(itemDestination(item), { focus: true }), "playlist-rail-item", `Open ${item.kind} ${item.title}`);
        if (item.kind === "playlist")
            open.dataset.playlistId = item.id;
        else
            open.dataset.folderId = item.id;
        const cover = element("span", "cover rail-cover");
        cover.setAttribute("aria-hidden", "true");
        if (item.kind === "folder") {
            cover.classList.add("folder-cover");
        } else {
            putCover(cover, item.artwork);
        }
        const meta = element("span", "item-meta");
        meta.append(element("span", "item-name", item.title));
        if (item.itemCount !== null) {
            const count = `${item.itemCount} ${item.itemCount === 1 ? "item" : "items"}`;
            meta.append(element("span", "item-subtitle", count));
        }
        open.append(cover, meta);
        if (view.type === "detail" && view.kind === "playlist" && item.kind === "playlist" && view.id === item.id)
            open.setAttribute("aria-current", "page");
        row.append(open);
        fragment.append(row);
    }
    const list = byId("rail-playlist-items");
    list.replaceChildren(fragment);
    const status = byId("rail-playlist-status");
    status.textContent = message;
    status.hidden = !message;
    const more = byId("rail-playlists-more");
    more.hidden = railRetryAppend !== null || (railLimit >= railRows.length && !(railCursor && railRows.length < maximumRailItems));
    more.disabled = railLoading;
    byId("rail-folder-retry").hidden = railRetryAppend === null;
    list.setAttribute("aria-busy", railLoading ? "true" : "false");
    if (homeAccessDenied && view.type === "home")
        displayResults();
}

async function loadPlaylistRail(append = false) {
    if (!account.authenticated && !account.fixture)
        return;
    if (append && railRetryAppend === null && railLimit < railRows.length) {
        railLimit = Math.min(railLimit + railPageSize, maximumRailItems);
        renderPlaylistRail();
        return;
    }
    const revision = ++railRevision;
    const session = collectionRevision;
    if (!append) {
        railRows = [];
        railCursor = null;
        railLimit = railPageSize;
    }
    railLoading = true;
    railRetryAppend = null;
    renderPlaylistRail(append ? "Loading more…" : "Loading playlists and folders…");
    const folderId = railFolderPath.at(-1)?.id ?? "root";
    const args = { folderId, ...railCursor };
    try {
        const data = await request("playlistFolders", args);
        if (revision !== railRevision || session !== collectionRevision)
            return;
        const rows = Array.isArray(data.items) ? data.items.slice(0, 50).map(playlistFolderRow).filter(Boolean) : [];
        railRows = uniqueItems(railRows.concat(rows)).slice(0, maximumRailItems);
        const offset = data.nextOffset;
        const next = data.nextCursor;
        railCursor = typeof next === "string" && next && next.length <= 512 && next !== args.cursor
            && Number.isSafeInteger(offset) && offset > (args.offset ?? 0) && offset <= 1_000_000
            ? { cursor: next, offset } : null;
        if (append)
            railLimit = Math.min(railLimit + railPageSize, maximumRailItems);
        railLoading = false;
        renderPlaylistRail(railRows.length ? "" : folderId === "root" ? "No playlists or folders yet." : "This folder is empty.");
    } catch (error) {
        if (revision !== railRevision || session !== collectionRevision)
            return;
        railLoading = false;
        const denied = ["denied", "authRequired", "missingScope", "scopeRequired"].includes(error.code);
        railRetryAppend = denied ? null : append;
        if (denied)
            railCursor = null;
        const reason = textOf(error.message, 250).trim();
        const message = denied ? "TIDAL did not grant access to this playlist folder." : "Could not load this playlist folder.";
        renderPlaylistRail(`${message} ${reason}`.trim());
    }
}

function resetLibrary() {
    collectionRevision++;
    railRevision++;
    libraryLane = Promise.resolve();
    libraryPages.clear();
    providerPages.clear();
    providerSections = [];
    providerTabs = [];
    railRows = [];
    railFolderPath = [];
    railCursor = null;
    railLimit = railPageSize;
    railRetryAppend = null;
    railLoading = false;
    renderPlaylistRail();
}

function refreshPlaylists() {
    libraryPages.delete("ownedPlaylists");
    libraryPages.delete("playlist");
    loadPlaylistRail();
}

function toggleSettings(open) {
    byId("settings").hidden = !open;
    byId("show-settings").setAttribute("aria-expanded", open ? "true" : "false");
    if (open)
        byId("close-settings").focus();
    else
        byId("show-settings").focus();
}

byId("show-settings").addEventListener("click", () => toggleSettings(byId("settings").hidden));
byId("close-settings").addEventListener("click", () => toggleSettings(false));
byId("edit-app-id").addEventListener("click", () => {
    toggleSettings(true);
    byId("client-id").focus();
});

function updateAccount(state, reloadView = true) {
    if (!state)
        return;
    const wasAuthenticated = account.authenticated || account.fixture;
    Object.assign(account, state);
    visualizer.updateAccount(account);
    byId("show-analyzer").hidden = account.available === false;
    const available = Boolean(account.authenticated || account.fixture);
    const canSignIn = account.available === true && !available;
    const restoring = account.state === "restoring";
    const signingIn = account.state === "signingIn";
    const hasAppId = typeof account.clientId === "string" && account.clientId.length > 0;
    const canStartSignIn = canSignIn && hasAppId;
    const editAppId = byId("edit-app-id");
    editAppId.hidden = !canSignIn || signingIn;
    editAppId.disabled = restoring;
    editAppId.textContent = hasAppId ? "Change app ID" : "Set app ID";
    editAppId.classList.toggle("primary", !hasAppId);
    byId("sign-in-panel").hidden = !canSignIn;
    byId("disconnect").hidden = !account.authenticated || account.fixture;
    byId("settings-sign-in").hidden = !canStartSignIn;
    byId("sign-in").hidden = !canStartSignIn;
    byId("sign-in-title").textContent = restoring ? "Restoring your TIDAL sign-in" : "Connect your TIDAL account";
    byId("sign-in").disabled = !canSignIn || restoring || Boolean(account.busy);
    const actionLabel = account.canRetryRestore === true ? "Retry saved sign-in" :
        account.state === "error" ? "Try sign-in again" : "Sign in with TIDAL";
    byId("sign-in").textContent = restoring ? "Restoring…" : account.busy ? "Signing in…" : actionLabel;
    byId("settings-sign-in").textContent = restoring ? "Restoring…" : account.busy ? "Signing in…" : actionLabel;
    byId("settings-sign-in").disabled = !canSignIn || restoring || Boolean(account.busy);
    for (const id of ["sign-in-external", "settings-sign-in-external", "sign-in-code", "settings-sign-in-code"]) {
        byId(id).hidden = !canStartSignIn || signingIn;
        byId(id).disabled = Boolean(account.busy);
    }
    for (const id of ["cancel-sign-in", "settings-cancel-sign-in"])
        byId(id).hidden = !signingIn;
    const userCode = signingIn && account.deviceSignIn ? account.deviceUserCode : "";
    for (const id of ["device-code", "settings-device-code"]) {
        const instructions = byId(id);
        instructions.hidden = !userCode;
        instructions.querySelector("code").textContent = userCode || "";
        instructions.querySelector("a").href = userCode && account.deviceVerificationUrl
            ? account.deviceVerificationUrl : "https://link.tidal.com/";
    }
    byId("sign-in-panel").setAttribute("aria-busy", restoring || account.busy ? "true" : "false");
    byId("save-connection").disabled = account.available !== true || restoring || Boolean(account.busy);
    if (typeof state.clientId === "string" && document.activeElement !== byId("client-id"))
        byId("client-id").value = state.clientId;
    if (typeof state.redirectUri === "string" && document.activeElement !== byId("redirect-uri"))
        byId("redirect-uri").value = state.redirectUri;
    // The secret is write-only: never prefill it. Reflect storage state only.
    const secretStored = state.hasClientSecret === true;
    const secretProtected = state.clientSecretProtected === true;
    byId("client-secret").placeholder = secretStored ? "Stored — leave blank to keep" : "Optional — not stored";
    byId("clear-secret").hidden = !secretStored;
    byId("secret-storage-status").textContent = !secretStored ? "Not stored"
        : secretProtected ? "Stored — lightly obfuscated" : "Stored — plaintext";
    if (document.activeElement !== byId("protect-secret"))
        byId("protect-secret").checked = state.protectClientSecret !== false;

    let signInMessage = hasAppId ? "Sign in to search the catalog and use your library." : "Set your TIDAL app ID to sign in.";
    if (restoring)
        signInMessage = "Checking your saved session…";
    else if (signingIn && account.deviceSignIn)
        signInMessage = userCode ? "Waiting for you to link Gribble to TIDAL." : "Requesting a login code…";
    else if (signingIn)
        signInMessage = account.signInInDefaultBrowser ? "Complete sign-in in your default browser." : "Complete sign-in in the TIDAL tab.";
    const accountMessage = account.message || (account.fixture ? "Local music fixture" : available
        ? account.remembered ? "Connected to TIDAL. Sign-in is saved." : "Connected to TIDAL."
        : restoring || account.busy ? signInMessage : "TIDAL is disconnected.");
    const error = (account.state === "error" || account.state === "signedOut") && Boolean(account.message);
    setStatus("account-status", accountMessage, error);
    if (canSignIn)
        setStatus("sign-in-status", account.message || signInMessage, error);
    const accountNotice = account.authenticated && !account.fixture ? account.message ?? "" : "";
    byId("account-notice").hidden = !accountNotice;
    setStatus("account-notice", accountNotice);
    byId("retry-playback-context").disabled = account.accountContext === "loading";
    if (wasAuthenticated && !available) {
        resetLibrary();
        queue = [];
        favoriteStates.clear();
        upcomingShuffleKeys = [];
        requestedStart++;
        startingTrack = false;
        selectedKey = null;
        playback = { state: "idle" };
        setStatus("playback-status", "");
        renderQueue();
        renderPlayback();
        backStack.length = 0;
        navigate({ type: "home" }, { remember: false });
    } else if (!wasAuthenticated && available) {
        loadPlaylistRail();
        if (reloadView)
            loadView();
    }
}

byId("connection-form").addEventListener("submit", async event => {
    event.preventDefault();
    const args = {
        clientId: byId("client-id").value.trim(),
        clientSecret: byId("client-secret").value,
        clearSecret: false,
        protectSecret: byId("protect-secret").checked,
        redirectUri: byId("redirect-uri").value.trim(),
    };
    try {
        updateAccount(await request("configure", args));
        byId("client-secret").value = "";
        setStatus("account-status", "App settings saved. Sign in when ready.");
        (byId("settings-sign-in").hidden ? byId("sign-in") : byId("settings-sign-in")).focus();
    } catch (error) {
        setStatus("account-status", error.message, true);
    }
});
byId("clear-secret").addEventListener("click", async () => {
    const args = {
        clientId: byId("client-id").value.trim(),
        clientSecret: "",
        clearSecret: true,
        protectSecret: byId("protect-secret").checked,
        redirectUri: byId("redirect-uri").value.trim(),
    };
    try {
        updateAccount(await request("configure", args));
        byId("client-secret").value = "";
        setStatus("account-status", "Stored client secret removed.");
    } catch (error) {
        setStatus("account-status", error.message, true);
    }
});
byId("test-credentials").addEventListener("click", async () => {
    const button = byId("test-credentials");
    const out = byId("test-credentials-result");
    button.disabled = true;
    out.hidden = false;
    out.textContent = "Testing…";
    try {
        const result = await request("testCredentials");
        out.textContent = `HTTP ${result.status}\n\n${result.body || "(empty response)"}`;
    } catch (error) {
        out.textContent = `Could not run the test: ${error.message}`;
    } finally {
        button.disabled = false;
    }
});
// Paste/import helper: drop surrounding whitespace and stray quotes that
// often ride along when copying a value out of a developer console.
function sanitizePasted(field) {
    field.addEventListener("paste", () => {
        setTimeout(() => {
            field.value = field.value.trim().replace(/^["']+|["']+$/g, "");
        }, 0);
    });
}
sanitizePasted(byId("client-id"));
sanitizePasted(byId("client-secret"));
sanitizePasted(byId("redirect-uri"));
async function startSignIn(statusId, button, method = "gribble") {
    const retryRestore = method === "gribble" && account.canRetryRestore === true;
    const action = retryRestore ? "retryRestore" : method === "code" ? "signInWithCode" : "signIn";
    button.disabled = true;
    setStatus(statusId, retryRestore ? "Checking your saved session…" : method === "code" ? "Requesting a login code…" : "Opening TIDAL sign-in…");
    try {
        updateAccount(await request(action, { defaultBrowser: method === "external" }));
    } catch (error) {
        setStatus(statusId, error.message, true);
    } finally {
        button.disabled = Boolean(account.busy || account.state === "restoring" || account.authenticated || account.available !== true);
    }
}
byId("sign-in").addEventListener("click", () => startSignIn("sign-in-status", byId("sign-in")));
byId("settings-sign-in").addEventListener("click", () => startSignIn("account-status", byId("settings-sign-in")));
for (const [externalId, codeId, cancelId, statusId] of [
    ["sign-in-external", "sign-in-code", "cancel-sign-in", "sign-in-status"],
    ["settings-sign-in-external", "settings-sign-in-code", "settings-cancel-sign-in", "account-status"],
]) {
    const externalButton = byId(externalId);
    externalButton.addEventListener("click", () => startSignIn(statusId, externalButton, "external"));
    const codeButton = byId(codeId);
    codeButton.addEventListener("click", () => startSignIn(statusId, codeButton, "code"));
    byId(cancelId).addEventListener("click", async () => {
        try {
            updateAccount(await request("cancelSignIn"));
        } catch (error) {
            setStatus(statusId, error.message, true);
        }
    });
}
byId("disconnect").addEventListener("click", async () => {
    try {
        updateAccount(await request("disconnect"));
        byId("settings-sign-in").focus();
    } catch (error) {
        setStatus("account-status", error.message, true);
    }
});
function initialView() {
    const match = /^#(track|album|artist|playlist|mix)\/([A-Za-z0-9_-]{1,128})$/.exec(location.hash);
    return match ? { type: "detail", kind: match[1], id: match[2] } : { type: "home" };
}

function navigate(destination, { remember = true, focus = false } = {}) {
    if (remember)
        backStack.push({ view, scroll: window.scrollY });
    if (backStack.length > 100)
        backStack.shift();
    view = destination;
    if (destination.type === "library" || destination.type === "saved")
        byId("collection-nav").open = !window.matchMedia?.("(max-width: 49rem)").matches;
    byId("track-playlist-form").hidden = true;
    if (focus)
        byId("view-title").focus();
    return loadView();
}

function itemDestination(item) {
    return { type: "detail", kind: item.kind, id: item.id, summary: item };
}

function updateDetail() {
    const cover = byId("detail-cover");
    const kind = byId("view-kind");
    const subtitle = byId("view-subtitle");
    const actions = byId("detail-actions");
    const item = activeDetail;
    cover.hidden = kind.hidden = !item;
    subtitle.hidden = !item?.subtitle;
    subtitle.textContent = item?.subtitle ?? "";
    actions.replaceChildren();
    if (!item) {
        actions.hidden = true;
        return;
    }

    kind.textContent = item.kind;
    cover.disabled = !(item.hasArtwork || item.artwork);
    cover.setAttribute("aria-label", `View artwork for ${item.title}`);
    putCover(cover, item.artwork);
    const tracks = item.kind === "track" ? [item] : activeItems.filter(candidate => candidate.kind === "track");
    if (tracks.length) {
        const play = button("Play", () => playCollection(tracks), "primary", `Play ${item.title}`);
        play.disabled = account.capabilities?.playback === false;
        actions.append(play, button("Add to queue", () => addCollection(tracks)));
    }
    if (item.trackArtistId)
        actions.append(button("Artist", () => navigate({ type: "detail", kind: "artist", id: item.trackArtistId }, { focus: true })));
    if (item.albumId)
        actions.append(button("Album", () => navigate({ type: "detail", kind: "album", id: item.albumId }, { focus: true })));
    actions.hidden = !actions.childElementCount;
}

const savedSectionTitles = {
    track: "Saved tracks",
    album: "Saved albums",
    artist: "Saved artists",
    playlist: "All playlists",
};
const activityDateFormatter = new Intl.DateTimeFormat(undefined, { month: "short", day: "numeric", year: "numeric" });
const providerSectionNames = { home: "TIDAL Home", explore: "TIDAL Explore", feed: "TIDAL Feed" };

function setViewSource(label = "", note = "") {
    byId("view-provenance").hidden = !label;
    setStatus("view-source", label);
    setStatus("view-source-note", note);
}

function safeProviderSlug(value) {
    return typeof value === "string" && /^[A-Za-z0-9_-]{1,128}$/.test(value) ? value : "";
}

function providerSectionItems(data, type) {
    if (data.source !== "tidal" || !Array.isArray(data.sections))
        return [];
    return data.sections.slice(0, 20).flatMap((group, index) => {
        const title = textOf(group?.title, 100).trim();
        const items = displayItems(group?.items);
        const links = type === "explore" && Array.isArray(group?.links) ? group.links.slice(0, 30).flatMap(link => {
            const id = safeProviderSlug(link?.id);
            const title = textOf(link?.title, 100).trim();
            return id && title ? [{ id, title }] : [];
        }) : [];
        return title && (items.length || links.length) ? [{ id: textOf(group.id, 128) || `${title}/${index}`, title, items, links }] : [];
    });
}

function readProviderSection(destination, cursor) {
    const args = { section: destination.type };
    if (destination.flavor)
        args.flavor = destination.flavor;
    const category = destination.type === "explore" && safeProviderSlug(destination.page);
    if (category)
        args.page = category;
    if (cursor)
        args.cursor = cursor;
    const key = JSON.stringify(args);
    const now = Date.now();
    const cached = providerPages.get(key);
    if (cached && now - cached.started < libraryCacheLifetime)
        return { promise: cached.promise, cached: cached.complete };
    if (providerPages.size >= 12)
        providerPages.delete(providerPages.keys().next().value);
    const entry = { promise: request("section", args), started: now, complete: false };
    providerPages.set(key, entry);
    entry.promise.then(() => {
        entry.complete = true;
    }, () => {
        if (providerPages.get(key) === entry)
            providerPages.delete(key);
    });
    return { promise: entry.promise, cached: false };
}

function renderProviderTabs(destination, activeTab) {
    const tabs = byId("provider-tabs");
    tabs.replaceChildren();
    if (destination.type === "home") {
        const selected = safeProviderSlug(activeTab) || destination.flavor || "static";
        for (const { id, title } of providerTabs) {
            const tab = button(title, () => navigate({ type: "home", flavor: id, tabs: providerTabs }));
            if (id === selected)
                tab.setAttribute("aria-current", "page");
            tabs.append(tab);
        }
    }
    tabs.hidden = !tabs.childElementCount;
}

function mergeProviderSections(page, type) {
    const keyFor = type === "feed"
        ? item => `${itemKey(item)}/${item.activityAt}/${item.activityType}` : itemKey;
    let remaining = maximumResultCount - providerSections.reduce((total, group) => total + group.items.length + group.links.length, 0);
    for (const group of page) {
        if (!remaining)
            break;
        let destination = providerSections.find(existing => existing.id === group.id);
        if (!destination) {
            destination = { ...group, items: [], links: [] };
            providerSections.push(destination);
        }
        const seenItems = new Set(destination.items.map(keyFor));
        for (const item of group.items) {
            const key = keyFor(item);
            if (!remaining)
                break;
            if (seenItems.has(key))
                continue;
            seenItems.add(key);
            destination.items.push(item);
            remaining--;
        }
        const seenLinks = new Set(destination.links.map(link => link.id));
        for (const link of group.links) {
            if (!remaining)
                break;
            if (seenLinks.has(link.id))
                continue;
            seenLinks.add(link.id);
            destination.links.push(link);
            remaining--;
        }
    }
    return remaining > 0;
}

function collectionLink(item, style, label = item.title) {
    const open = button("", () => navigate(itemDestination(item), { focus: true }), style, label);
    const cover = element("span", "cover");
    cover.setAttribute("aria-hidden", "true");
    putCover(cover, item.artwork);
    const meta = element("span", "item-meta");
    meta.append(element("span", "item-name", item.title));
    meta.append(element("span", "item-subtitle", item.subtitle || catalogKinds[item.kind]));
    open.append(cover, meta);
    return open;
}

function shortcutItems(byKind) {
    const shortcuts = [];
    for (let index = 0; index < 6 && shortcuts.length < 6; index++) {
        for (const kind of ["playlist", "album", "track", "artist"]) {
            const candidate = byKind.get(kind)?.[index];
            if (candidate)
                shortcuts.push(candidate);
            if (shortcuts.length === 6)
                break;
        }
    }
    return shortcuts;
}

function renderMusicLanding(fragment) {
    const byKind = new Map(libraryKinds.map(kind => [kind, activeItems.filter(item => item.kind === kind)]));
    const shortcuts = shortcutItems(byKind);
    if (shortcuts.length) {
        const section = element("section", "music-section");
        const list = element("ul", "music-shortcuts");
        for (const item of shortcuts) {
            const row = element("li");
            row.append(collectionLink(item, "music-shortcut", `Open ${item.kind} ${item.title}`));
            list.append(row);
        }
        section.append(element("h2", "catalog-heading", "Quick access"), list);
        fragment.append(section);
    }
    for (const kind of ["album", "playlist", "artist", "track"]) {
        const items = byKind.get(kind);
        if (!items.length)
            continue;
        const section = element("section", "music-section");
        const header = element("div", "music-section-heading");
        header.append(element("h2", "", savedSectionTitles[kind]),
            button("View all", () => navigate({ type: "library", kind }, { focus: true }), "link-button", `View all ${catalogKinds[kind].toLowerCase()}`));
        section.append(header, kind === "track" ? makeTrackTable(items.slice(0, 8), savedSectionTitles[kind]) : makeShelf(items.slice(0, 8)));
        fragment.append(section);
    }
}

function activityTimestamp(value) {
    if (!/^\d{4}-\d{2}-\d{2}T\d{2}:\d{2}:\d{2}(?:\.\d+)?(?:Z|[+-]\d{2}:\d{2})$/.test(value))
        return null;
    const timestamp = Date.parse(value);
    return Number.isFinite(timestamp) ? timestamp : null;
}

function renderProviderSections(fragment) {
    for (const { title, items, links } of providerSections) {
        const section = element("section", "music-section");
        section.append(element("h2", "catalog-heading", title));
        if (view.type === "feed") {
            const list = element("ul", "activity-list");
            for (const item of items) {
                const row = element("li", "activity-row");
                row.append(collectionLink(item, "activity-item", `Open ${item.kind} ${item.title}`));
                const timestamp = activityTimestamp(item.activityAt);
                if (timestamp !== null || item.seen === false) {
                    const metadata = element("div", "activity-metadata");
                    if (item.seen === false)
                        metadata.append(element("span", "activity-unread", "New"));
                    if (timestamp !== null) {
                        const date = element("time", "activity-date", activityDateFormatter.format(timestamp));
                        date.dateTime = item.activityAt;
                        metadata.append(date);
                    }
                    row.append(metadata);
                }
                list.append(row);
            }
            section.append(list);
        } else if (items.length) {
            section.append(items.every(item => item.kind === "track") ? makeTrackTable(items, title) : makeShelf(items));
        }
        if (links.length) {
            const categories = element("ul", "explore-categories");
            for (const { id, title } of links) {
                const entry = element("li");
                entry.append(button(title, () => navigate({ type: "explore", page: id, title }, { focus: true })));
                categories.append(entry);
            }
            section.append(categories);
        }
        fragment.append(section);
    }
}

function displayResults() {
    const fragment = document.createDocumentFragment();
    if (view.type === "home" && homeAccessDenied) {
        const section = element("section", "catalog-group");
        section.append(button("Open saved library", () => navigate({ type: "saved" }, { focus: true })));
        const playlists = railRows.filter(item => item.kind === "playlist");
        if (playlists.length)
            section.append(element("h2", "catalog-heading", "Your playlists"), makeShelf(playlists.slice(0, 8)));
        fragment.append(section);
    } else if (view.type === "saved") {
        renderMusicLanding(fragment);
    } else if (Object.hasOwn(providerSectionNames, view.type)) {
        renderProviderSections(fragment);
    } else if (view.type === "search") {
        const collections = element("div", "artwork-groups");
        const tracks = activeItems.filter(item => item.kind === "track");
        function trackGroup() {
            const section = element("section", "catalog-group");
            section.append(element("h2", "catalog-heading", "Tracks"), makeTrackTable(tracks, "Tracks"));
            return section;
        }
        for (const [kind, title] of Object.entries(catalogKinds)) {
            if (kind === "track")
                continue;
            const items = activeItems.filter(item => item.kind === kind);
            if (items.length) {
                const section = element("section", "catalog-group");
                section.append(element("h2", "catalog-heading", title), makeShelf(items));
                collections.append(section);
            }
        }
        if (tracks.length)
            fragment.append(trackGroup());
        if (collections.childElementCount)
            fragment.append(collections);
    } else {
        const tracks = activeItems.filter(item => item.kind === "track");
        const collections = activeItems.filter(item => item.kind !== "track");
        if (tracks.length)
            fragment.append(makeTrackTable(tracks, "Tracks"));
        if (collections.length)
            fragment.append(makeShelf(collections));
    }
    byId("results").replaceChildren(fragment);
    updateDetail();
    updateTools();
}

function updateRail() {
    const nav = byId("library-categories");
    if (!nav.childElementCount) {
        const overview = button("Saved library", () => navigate({ type: "saved" }, { focus: true }));
        overview.dataset.kind = "saved";
        nav.append(overview);
        for (const kind of libraryKinds) {
            const item = button(catalogKinds[kind], () => navigate({ type: "library", kind }, { focus: true }));
            item.dataset.kind = kind;
            nav.append(item);
        }
    }
    for (const item of nav.children) {
        if ((view.type === "library" && view.kind === item.dataset.kind) || (view.type === "saved" && item.dataset.kind === "saved"))
            item.setAttribute("aria-current", "page");
        else
            item.removeAttribute("aria-current");
    }
    const selected = {
        home: view.type === "home",
        feed: view.type === "feed",
        explore: view.type === "explore",
        library: view.type === "library" || view.type === "saved",
        "all-playlists": view.type === "library" && view.kind === "playlist",
    };
    for (const [id, current] of Object.entries(selected)) {
        if (current)
            byId(id).setAttribute("aria-current", "page");
        else
            byId(id).removeAttribute("aria-current");
    }
    for (const item of byId("rail-playlist-items").querySelectorAll("button")) {
        if (view.type === "detail" && view.kind === "playlist" && view.id === item.dataset.playlistId)
            item.setAttribute("aria-current", "page");
        else
            item.removeAttribute("aria-current");
    }
}

function makeShelf(items) {
    const shelf = element("ul", "shelf");
    for (const item of items) {
        const row = element("li", "shelf-item");
        const card = element("div", "shelf-card");
        const cover = button("", () => item.hasArtwork || item.artwork
            ? openArtwork(item, cover)
            : navigate(itemDestination(item), { focus: true }), "cover shelf-cover",
            item.hasArtwork || item.artwork ? `View artwork for ${item.title}` : `Open ${item.title}`);
        cover.dataset.kind = item.kind;
        putCover(cover, item.artwork);
        card.append(cover, button(item.title, () => navigate(itemDestination(item), { focus: true }), "link-button item-name"));
        if (item.subtitle)
            card.append(element("span", "item-subtitle", item.subtitle));
        row.append(card);
        shelf.append(row);
    }
    return shelf;
}

function makeTrackTable(items, title) {
    const frame = element("div", "track-table-frame");
    const table = element("table", "track-table");
    const caption = element("caption", "visually-hidden", title);
    const header = element("thead");
    const names = element("tr");
    for (const [text, className] of [["#", "index-column"], ["Track", "title-column"], ["Album", "album-column"], ["Time", "time-column"], ["Actions", "action-column"]]) {
        const column = element("th", className, text);
        column.scope = "col";
        names.append(column);
    }
    header.append(names);

    const rows = element("tbody");
    for (const [index, item] of items.entries()) {
        const row = element("tr", "result");
        const titleCell = element("td", "title-column");
        const titleRow = element("div", "track-title");
        const cover = element("span", "cover track-cover");
        cover.setAttribute("aria-hidden", "true");
        putCover(cover, item.artwork);
        const meta = element("div", "item-meta");
        meta.append(button(item.title, () => navigate(itemDestination(item), { focus: true }), "link-button item-name"),
            element("span", "item-subtitle", item.subtitle));
        titleRow.append(cover, meta);
        titleCell.append(titleRow);
        const actionCell = element("td", "action-column");
        const actions = element("div", "item-actions");
        const play = button("▶", () => addTrack(item, "play"), "compact-control", `Play ${item.title}`);
        play.disabled = account.capabilities?.playback === false;
        actions.append(play,
            button("+", () => addTrack(item), "compact-control", `Add ${item.title} to queue`),
            button("↱", () => addTrack(item, "next"), "compact-control", `Play ${item.title} next`));
        if (view.type === "detail" && activeDetail?.kind === "playlist" && activeDetail.canEdit && item.entryId)
            actions.append(button("×", () => mutatePlaylist("playlistRemove", { id: activeDetail.id, trackId: item.id, entryId: item.entryId }),
                "compact-control", `Remove ${item.title} from playlist`));
        actionCell.append(actions);
        row.append(element("td", "index-column", String(index + 1)), titleCell,
            element("td", "album-column", item.albumTitle || "—"),
            element("td", "time-column", item.duration === null ? "—" : formatSeconds(item.duration)), actionCell);
        rows.append(row);
    }
    table.append(caption, header, rows);
    frame.append(table);
    return frame;
}

function updateTools() {
    const canEdit = activeDetail?.kind === "playlist" && activeDetail?.canEdit && account.capabilities?.playlists !== false;
    const favorite = byId("view-favorite");
    favorite.hidden = !activeDetail || !account.authenticated || account.capabilities?.favorites === false || activeDetail.kind === "mix";
    favorite.textContent = activeDetail?.favorited ? "Remove from favorites" : "Add to favorites";
    byId("track-add").hidden = activeDetail?.kind !== "track" || !account.authenticated || account.capabilities?.playlists === false;
    byId("playlist-delete").hidden = !canEdit;
    byId("back").hidden = !backStack.length;
    byId("view-tools").hidden = ["back", "view-favorite", "track-add", "playlist-delete"].every(id => byId(id).hidden);
}

async function libraryOverview(current) {
    const playlists = await playlistPage(null, current);
    const items = [...playlists.items];
    let failed = playlists.unavailable;
    for (const kind of ["track", "album", "artist"]) {
        if (!current() || account.capabilities?.library === false)
            break;
        try {
            const page = await readLibraryPage(kind);
            items.push(...displayItems(page.items));
        } catch (error) {
            failed = true;
        }
    }
    return { items: uniqueItems(items), failed };
}

async function loadView(cursor = null) {
    const revision = ++viewRevision;
    const destination = view;
    const current = () => revision === viewRevision;
    loading = false;
    if (!cursor) {
        homeAccessDenied = false;
        activeItems = [];
        providerSections = [];
        providerTabs = destination.tabs ?? [];
        renderProviderTabs(destination);
        setViewSource();
        activeDetail = destination.summary ?? null;
        nextCursor = null;
        byId("results").replaceChildren();
        updateDetail();
    }
    retryCursor = null;
    byId("more").hidden = true;
    byId("retry").hidden = true;
    byId("retry-account-context").hidden = true;
    if (destination.type === "search") {
        byId("query").value = destination.query;
        byId("search-kind").value = destination.kind;
    }
    const categoryTitle = destination.type === "explore" && destination.page ? destination.title : "";
    byId("explore-path").hidden = !categoryTitle;
    byId("explore-category").textContent = categoryTitle || "";
    byId("view-title").textContent = categoryTitle || (destination.type === "search" ? `Results for “${destination.query}”` :
        destination.type === "library" ? catalogKinds[destination.kind] :
        destination.type === "detail" ? activeDetail?.title || (destination.kind === "playlist" ? "Playlist" : "TIDAL music") :
            { home: "Music", feed: "Feed", explore: "Explore", saved: "Saved library" }[destination.type]);
    updateRail();
    updateTools();
    if (!account.authenticated && !account.fixture) {
        setStatus("view-status", account.available === false ? account.message || "TIDAL is unavailable in this window." : "");
        return;
    }

    const sectionType = Object.hasOwn(providerSectionNames, destination.type);
    const overview = destination.type === "saved";
    const playlistCollection = destination.type === "library" && destination.kind === "playlist";
    const playlistDetail = destination.type === "detail" && destination.kind === "playlist";
    const pagedDetail = destination.type === "detail" && ["playlist", "album", "artist"].includes(destination.kind);
    let loadingDetailItems = false;
    loading = true;
    setStatus("view-status", sectionType ? `Loading ${providerSectionNames[destination.type]}…` : "Loading music…");
    try {
        if (sectionType) {
            const label = providerSectionNames[destination.type];
            const section = readProviderSection(destination, cursor);
            const data = await section.promise;
            if (!current())
                return;
            if (data.source !== "tidal") {
                nextCursor = null;
                setStatus("view-status", `${label} is unavailable for this connection.`);
                return;
            }
            const sourceNote = [data.homeVersion === "v1" ? "Fallback feed" : "", section.cached ? "Cached response" : ""];
            if (!cursor)
                setViewSource(label, sourceNote.filter(Boolean).join(" · "));
            if (destination.type === "home" && Array.isArray(data.tabs) && data.tabs.length) {
                const tabs = new Map();
                for (const tab of data.tabs.slice(0, 15)) {
                    const id = safeProviderSlug(tab?.id);
                    const title = textOf(tab?.title, 100).trim();
                    if (id && title)
                        tabs.set(id, { id, title });
                }
                providerTabs = [...tabs.values()];
            }
            renderProviderTabs(destination, data.activeTab);
            const roomRemaining = mergeProviderSections(providerSectionItems(data, destination.type), destination.type);
            const returnedCursor = textOf(data.nextCursor, 2048);
            nextCursor = roomRemaining && returnedCursor && returnedCursor !== cursor ? returnedCursor : null;
            byId("more").hidden = !nextCursor;
            setStatus("view-status", providerSections.length ? "" : `${label} returned no music.`);
            displayResults();
            return;
        }
        let data;
        let page;
        if (overview) {
            data = await libraryOverview(current);
            page = data.items;
        } else if (playlistCollection) {
            data = await playlistPage(cursor, current);
            page = data.items;
            if (data.unavailable)
                throw new Error(data.failureMessage || "Your playlists could not be loaded.");
        } else if (destination.type === "library") {
            data = await readLibraryPage(destination.kind, cursor);
            page = displayItems(data.items);
        } else if (destination.type === "search") {
            data = await request("search", { query: destination.query, kind: destination.kind, cursor });
            page = displayItems(data.items);
        } else if (pagedDetail) {
            if (!cursor) {
                try {
                    const metadata = await request("detail", { kind: destination.kind, id: destination.id });
                    if (!current())
                        return;
                    activeDetail = itemForDisplay(metadata.item) ?? activeDetail;
                    if (activeDetail) {
                        destination.summary = activeDetail;
                        byId("view-title").textContent = activeDetail.title;
                        displayResults();
                    }
                } catch (error) {
                    if (!activeDetail)
                        throw error;
                }
            }
            if (!current())
                return;
            loadingDetailItems = true;
            setStatus("view-status", cursor ? "Loading more tracks…" : "Loading tracks…");
            data = await (playlistDetail ? request("playlistItems", { id: destination.id, cursor })
                : request("items", { kind: destination.kind, id: destination.id, cursor }));
            page = displayItems(data.items);
        } else {
            data = await request("detail", { kind: destination.kind, id: destination.id, cursor });
            page = displayItems(data.items);
        }
        if (!current())
            return;
        if (data.item) {
            activeDetail = itemForDisplay(data.item) ?? activeDetail;
            if (activeDetail)
                destination.summary = activeDetail;
        }
        for (const item of page) {
            if (item.favorited && favoriteStates.size < maximumResultCount)
                favoriteStates.set(`${item.kind}/${item.id}`, true);
        }
        if (activeDetail) {
            const state = favoriteStates.get(`${activeDetail.kind}/${activeDetail.id}`);
            if (state !== undefined)
                activeDetail.favorited = state;
        }
        const merged = activeItems.concat(page);
        activeItems = (playlistCollection ? uniqueItems(merged) : merged).slice(0, maximumResultCount);
        const returnedCursor = playlistCollection ? data.nextCursor : typeof data.nextCursor === "string" ? data.nextCursor : null;
        nextCursor = activeItems.length < maximumResultCount && returnedCursor && returnedCursor !== cursor ? returnedCursor : null;
        byId("more").hidden = !nextCursor;
        if (activeDetail)
            byId("view-title").textContent = activeDetail.title;
        const emptyMessage = overview ? "Save music to see it in your library." :
            destination.type === "search" ? "No matching music." : "Nothing to show here yet.";
        const playbackMessage = account.capabilities?.playback === false ? "Full-track playback requires TIDAL to enable playback access for this app." : "";
        const hasContent = activeItems.length || activeDetail;
        const emptyPlaylist = playlistDetail && !activeItems.length && !nextCursor;
        const message = data.failed ? "Some of your collection could not be loaded." :
            emptyPlaylist ? "This playlist has no available tracks." :
                hasContent ? playbackMessage : emptyMessage;
        setStatus("view-status", message, Boolean(data.failed));
        byId("retry").hidden = !data.failed;
        displayResults();
        if (overview)
            setViewSource("Saved library");
    } catch (error) {
        if (current()) {
            retryCursor = cursor;
            const reason = textOf(error.message, 320).trim();
            const needsAccount = error.code === "accountContextUnavailable" || error.code === "accountContextLoading";
            const denied = ["denied", "authRequired", "missingScope", "scopeRequired", "providerDenied", "catalogAccessDenied", "sectionAccessDenied"].includes(error.code);
            let message = reason;
            if (sectionType) {
                const service = providerSectionNames[destination.type];
                message = denied ? `TIDAL withheld access to ${service.replace(/^TIDAL /, "")}. ${reason}`
                    : `Could not load ${service}. ${reason}`;
            } else if (pagedDetail) {
                const subject = loadingDetailItems ? `tracks for this ${destination.kind}` : `this ${destination.kind}`;
                message = `Could not load ${subject}. ${reason ? `${reason} ` : ""}Try again, or open it on TIDAL.`;
            }
            if (destination.type === "home" && denied && !cursor && !providerSections.length) {
                homeAccessDenied = true;
                message = "Personalized Home is unavailable for this TIDAL connection.";
            }
            setStatus("view-status", message.trim(), true);
            byId("retry").hidden = denied || needsAccount;
            byId("retry-account-context").hidden = !needsAccount || account.canRetryAccountContext !== true;
            displayResults();
        }
    } finally {
        if (current())
            loading = false;
    }
}

byId("search-form").addEventListener("submit", event => {
    event.preventDefault();
    const query = byId("query").value.trim();
    if (query)
        navigate({ type: "search", query, kind: byId("search-kind").value }, { focus: true });
});
byId("home").addEventListener("click", () => {
    byId("query").value = "";
    navigate({ type: "home" });
});
byId("feed").addEventListener("click", () => navigate({ type: "feed" }, { focus: true }));
byId("explore").addEventListener("click", () => navigate({ type: "explore" }, { focus: true }));
byId("explore-root").addEventListener("click", () => navigate({ type: "explore" }, { focus: true }));
byId("all-playlists").addEventListener("click", () => navigate({ type: "library", kind: "playlist" }, { focus: true }));
byId("rail-folder-up").addEventListener("click", () => {
    if (railFolderPath.length) {
        railFolderPath.pop();
        const load = loadPlaylistRail();
        if (!railFolderPath.length)
            byId("all-playlists").focus();
        return load;
    }
});
byId("rail-folder-retry").addEventListener("click", () => {
    if (railRetryAppend !== null && !railLoading)
        return loadPlaylistRail(railRetryAppend);
});
byId("rail-playlists-more").addEventListener("click", () => {
    if (!railLoading)
        loadPlaylistRail(true);
});
byId("back").addEventListener("click", async () => {
    const previous = backStack.pop();
    if (!previous)
        return;
    if (previous.view.type !== "search")
        byId("query").value = "";
    await navigate(previous.view, { remember: false, focus: true });
    window.scrollTo(0, previous.scroll);
});
byId("more").addEventListener("click", () => { if (nextCursor && !loading) loadView(nextCursor); });
byId("retry").addEventListener("click", () => loadView(retryCursor));
byId("retry-account-context").addEventListener("click", async () => {
    const control = byId("retry-account-context");
    const revision = viewRevision;
    control.disabled = true;
    try {
        await request("retryAccountContext");
        if (revision === viewRevision)
            await loadView(retryCursor);
    } catch (error) {
        if (revision === viewRevision)
            setStatus("view-status", error.message, true);
    } finally {
        control.disabled = false;
    }
});
byId("open-original").addEventListener("click", async () => {
    try {
        await request("openOriginal", view.type === "detail" ? { kind: view.kind, id: view.id } : {});
    } catch (error) {
        setStatus("view-status", error.message, true);
    }
});
byId("view-favorite").addEventListener("click", async () => {
    const item = activeDetail;
    if (!item)
        return;
    const session = collectionRevision;
    try {
        const enabled = !item.favorited;
        await request("favorite", { id: item.id, kind: item.kind, enabled });
        if (session !== collectionRevision)
            return;
        if (item.kind === "playlist")
            refreshPlaylists();
        else
            libraryPages.delete(item.kind);
        if (favoriteStates.size >= maximumResultCount)
            favoriteStates.delete(favoriteStates.keys().next().value);
        favoriteStates.set(`${item.kind}/${item.id}`, enabled);
        if (item === activeDetail) {
            item.favorited = enabled;
            updateTools();
            setStatus("view-status", enabled ? "Added to favorites." : "Removed from favorites.");
        }
    } catch (error) {
        setStatus("view-status", error.message, true);
    }
});

byId("playlist-delete").addEventListener("click", async () => {
    const item = activeDetail;
    if (!item || !confirm(`Delete “${item.title}” from your TIDAL library?`))
        return;
    if (await mutatePlaylist("playlistDelete", { id: item.id }, false))
        navigate({ type: "library", kind: "playlist" }, { remember: false });
});
async function mutatePlaylist(action, args, reload = true) {
    const session = collectionRevision;
    const currentView = viewRevision;
    try {
        await request(action, args);
        if (session !== collectionRevision)
            return false;
        refreshPlaylists();
        if (reload && currentView === viewRevision)
            await loadView();
        return true;
    } catch (error) {
        setStatus("view-status", error.message, true);
        return false;
    }
}

byId("track-add").addEventListener("click", async () => {
    const item = activeDetail;
    try {
        const data = await playlistPage(null, () => activeDetail === item);
        if (activeDetail !== item)
            return;
        const select = byId("track-playlists");
        const playlists = data.items.filter(item => item.canEdit);
        if (!playlists.length) {
            setStatus("view-status", data.unavailable ? "Your playlists could not be loaded." : "Create an editable playlist from Collection first.", data.unavailable);
            return;
        }
        select.replaceChildren();
        for (const playlist of playlists) {
            const option = element("option", "", playlist.title);
            option.value = playlist.id;
            select.append(option);
        }
        byId("track-playlist-form").hidden = false;
        select.focus();
    } catch (error) {
        setStatus("view-status", error.message, true);
    }
});
byId("track-playlist-cancel").addEventListener("click", () => {
    byId("track-playlist-form").hidden = true;
    byId("track-add").focus();
});
byId("track-playlist-form").addEventListener("submit", async event => {
    event.preventDefault();
    if (activeDetail?.kind !== "track")
        return;
    const id = byId("track-playlists").value;
    if (id && await mutatePlaylist("playlistAdd", { id, trackId: activeDetail.id }, false)) {
        byId("track-playlist-form").hidden = true;
        setStatus("view-status", "Added to playlist.");
        byId("track-add").focus();
    }
});

let artworkRequest = 0;
let artworkTrigger = null;

async function openArtwork(item, trigger) {
    if (!(item?.hasArtwork || item?.artwork))
        return;
    const dialog = byId("artwork-dialog");
    const image = byId("expanded-artwork");
    const revision = ++artworkRequest;
    artworkTrigger = trigger;
    image.hidden = true;
    image.removeAttribute("src");
    byId("artwork-title").textContent = item.title;
    byId("artwork-size").textContent = "";
    setStatus("artwork-status", "Loading original artwork…");
    if (!dialog.open)
        dialog.showModal();

    try {
        const data = await request("artwork", { id: item.id, kind: item.kind });
        if (revision !== artworkRequest || !dialog.open)
            return;
        const source = safeArtwork(data.artwork);
        if (!source)
            throw new Error("TIDAL did not return artwork for this item.");
        image.alt = `Artwork for ${item.title}`;
        const current = () => revision === artworkRequest && dialog.open;
        image.onload = () => {
            if (!current())
                return;
            image.hidden = false;
            setStatus("artwork-status", "");
            const width = image.naturalWidth || data.width;
            const height = image.naturalHeight || data.height;
            byId("artwork-size").textContent = width > 0 && height > 0 ? `${width} × ${height}` : "";
        };
        image.onerror = () => {
            if (current())
                setStatus("artwork-status", "The artwork could not be loaded.", true);
        };
        image.src = source;
    } catch (error) {
        if (revision === artworkRequest && dialog.open)
            setStatus("artwork-status", error.message, true);
    }
}

byId("detail-cover").addEventListener("click", event => openArtwork(activeDetail, event.currentTarget));
byId("playing-cover").addEventListener("click", event => openArtwork(queueEntry(selectedKey)?.item, event.currentTarget));
byId("close-artwork").addEventListener("click", () => byId("artwork-dialog").close());
byId("artwork-dialog").addEventListener("close", () => {
    ++artworkRequest;
    const image = byId("expanded-artwork");
    image.onload = image.onerror = null;
    image.removeAttribute("src");
    if (artworkTrigger?.isConnected)
        artworkTrigger.focus();
    artworkTrigger = null;
});

let queue = [];
let selectedKey = null;
let nextQueueKey = 0;
let playback = { state: "idle" };
let requestedStart = 0;
let minimumGeneration = 0;
let lastEndedGeneration = null;
let startingTrack = false;
let shuffle = false;
let repeat = "off";
let muted = false;
let preMuteVolume = 1;
let upcomingShuffleKeys = [];

function queueEntry(key) {
    return queue.find(entry => entry.key === key);
}

function renderQueue() {
    const entries = document.createDocumentFragment();
    for (const [index, { key, item }] of queue.entries()) {
        const row = element("li", "queue-item");
        if (key === selectedKey)
            row.setAttribute("aria-current", "true");
        const meta = element("div", "item-meta");
        meta.append(button(item.title, () => startTrack(key), "link-button item-name", `Play ${item.title}`));
        meta.append(element("span", "item-subtitle", item.subtitle));
        const actions = element("div", "item-actions");
        const earlier = button("↑", () => moveTrack(key, -1), "", `Move ${item.title} earlier`);
        const later = button("↓", () => moveTrack(key, 1), "", `Move ${item.title} later`);
        earlier.disabled = index === 0;
        later.disabled = index === queue.length - 1;
        actions.append(earlier, later, button("×", () => removeTrack(key), "", `Remove ${item.title} from queue`));
        const cover = element("span", "cover queue-cover");
        cover.setAttribute("aria-hidden", "true");
        putCover(cover, item.artwork);
        const duration = element("span", "queue-duration", item.duration === null ? "" : formatSeconds(item.duration));
        row.append(cover, meta, duration, actions);
        entries.append(row);
    }
    byId("queue-items").replaceChildren(entries);
    byId("queue-summary").textContent = queue.length
        ? `${queue.length} ${queue.length === 1 ? "track" : "tracks"}`
        : "Add a track from search or your library.";
    byId("clear-queue").disabled = !queue.length;
    renderPlayback();
}

function addTrack(item, mode = "queue") {
    if (queue.length >= maximumQueueSize) {
        setStatus("playback-status", "The queue is full. Remove a track before adding another.", true);
        return;
    }
    const key = ++nextQueueKey;
    const index = mode === "next" ? queue.findIndex(entry => entry.key === selectedKey) + 1 : queue.length;
    queue.splice(index, 0, { key, item });
    if (shuffle) {
        if (mode === "next")
            upcomingShuffleKeys.unshift(key);
        else
            upcomingShuffleKeys.push(key);
    }
    renderQueue();
    if (mode === "play")
        startTrack(key);
    else
        setStatus("playback-status", `Added ${item.title} to the queue.`);
}

function addCollection(tracks) {
    const accepted = tracks.slice(0, maximumQueueSize - queue.length);
    for (const item of accepted) {
        const key = ++nextQueueKey;
        queue.push({ key, item });
        if (shuffle)
            upcomingShuffleKeys.push(key);
    }
    renderQueue();
    if (accepted.length < tracks.length)
        setStatus("playback-status", "The queue reached its 250-track limit.", true);
    else
        setStatus("playback-status", `Added ${accepted.length} ${accepted.length === 1 ? "track" : "tracks"}.`);
    return accepted.length ? queue.at(-accepted.length).key : null;
}

function playCollection(tracks) {
    const firstKey = addCollection(tracks);
    if (firstKey !== null)
        startTrack(firstKey);
}

function moveTrack(key, step) {
    const index = queue.findIndex(entry => entry.key === key);
    const target = index + step;
    if (index < 0 || target < 0 || target >= queue.length)
        return;
    [queue[index], queue[target]] = [queue[target], queue[index]];
    renderQueue();
    const list = byId("queue-items");
    list.children[target]?.querySelector(".item-name")?.focus();
}

async function removeTrack(key) {
    if (key === selectedKey) {
        requestedStart++;
        startingTrack = false;
        selectedKey = null;
        const ownedPlayback = playback.isOwner;
        playback = { state: "idle" };
        setStatus("playback-status", "");
        if (ownedPlayback)
            await control("stop");
    }
    queue = queue.filter(entry => entry.key !== key);
    upcomingShuffleKeys = upcomingShuffleKeys.filter(candidate => candidate !== key);
    renderQueue();
}

async function startTrack(key) {
    const entry = queueEntry(key);
    if (!entry)
        return;
    if (account.capabilities?.playback === false) {
        selectedKey = key;
        playback = { state: "error" };
        setStatus("playback-status", "Full-track playback requires approved TIDAL access.", true);
        renderQueue();
        return;
    }
    const attempt = ++requestedStart;
    selectedKey = key;
    startingTrack = true;
    playback = { ...playback, state: "loading", position: 0, duration: 0, isPreview: false, quality: "", errorCode: "" };
    setStatus("playback-status", "Starting track…");
    upcomingShuffleKeys = upcomingShuffleKeys.filter(candidate => candidate !== key);
    renderQueue();
    try {
        const result = await request("play", { id: entry.item.id });
        if (attempt === requestedStart) {
            if (result.state)
                updatePlayback(result);
        }
    } catch (error) {
        if (attempt === requestedStart) {
            playback = { ...playback, state: "error", isPreview: false, errorCode: error.code };
            setStatus("playback-status", playbackError(error.code, error.message), true);
            renderPlayback();
        }
    } finally {
        if (attempt === requestedStart) {
            startingTrack = false;
            renderPlayback();
        }
    }
}

function shuffledKeys() {
    const keys = queue.filter(entry => entry.key !== selectedKey).map(entry => entry.key);
    for (let index = keys.length - 1; index > 0; index--) {
        const target = Math.floor(Math.random() * (index + 1));
        [keys[index], keys[target]] = [keys[target], keys[index]];
    }
    return keys;
}

function chooseNext(automatic = false) {
    if (!queue.length)
        return null;
    if (automatic && repeat === "one" && selectedKey !== null)
        return selectedKey;
    if (shuffle) {
        if (!upcomingShuffleKeys.length && repeat === "all")
            upcomingShuffleKeys = shuffledKeys();
        if (upcomingShuffleKeys.length)
            return upcomingShuffleKeys[0];
        return repeat === "all" && queue.length === 1 ? queue[0].key : null;
    }
    const index = queue.findIndex(entry => entry.key === selectedKey);
    return queue[index + 1]?.key ?? (repeat === "all" ? queue[0].key : null);
}

function playbackError(code, detail) {
    const message = textOf(detail, 280).trim();
    if (code === "playbackAccessDenied")
        return `TIDAL denied this app full-track playback. ${message}`.trim();
    if (code === "fullTrackUnavailable")
        return "TIDAL did not offer the full track.";
    if (code === "drmRequired")
        return "This track requires protected playback.";
    if (code === "accountContextUnavailable")
        return message || "TIDAL account details are unavailable. Retry account access to play this track.";
    return message || "This track could not be played.";
}

function updatePlayback(update) {
    if (!update || typeof update.state !== "string")
        return;
    const generation = Number(update.generation);
    if (!Number.isSafeInteger(generation) || generation < minimumGeneration)
        return;
    if (update.isOwner === false) {
        if (!startingTrack) {
            minimumGeneration = generation;
            if (playback.state !== "error") {
                setStatus("playback-status", "");
                playback = { state: "idle" };
                renderPlayback();
            }
        }
        return;
    }
    minimumGeneration = generation;
    const entry = queueEntry(selectedKey);
    if (update.trackId && entry && update.trackId !== entry.item.id)
        return;
    if (update.state === "ended" && (!update.isOwner || !entry || startingTrack || lastEndedGeneration === generation))
        return;
    if (update.isOwner && update.isPreview && ["playing", "paused", "buffering", "ended"].includes(update.state)) {
        if (playback.errorCode !== "unexpectedPreview") {
            playback = { state: "error", errorCode: "unexpectedPreview" };
            setStatus("playback-status", "TIDAL returned a preview. Open the track on TIDAL to listen there.", true);
            request("stop").catch(() => {});
            renderPlayback();
        }
        return;
    }
    playback = { ...playback, ...update };
    if (update.state === "playing" || update.state === "paused")
        setStatus("playback-status", "");
    if (update.state === "error")
        setStatus("playback-status", playbackError(update.errorCode, update.message), true);
    if (update.state === "ended") {
        lastEndedGeneration = generation;
        const next = chooseNext(true);
        if (next !== null) {
            startTrack(next);
            return;
        }
    }
    renderPlayback();
}

function formatSeconds(value) {
    const total = Number.isFinite(value) && value > 0 ? Math.floor(value) : 0;
    return `${Math.floor(total / 60)}:${String(total % 60).padStart(2, "0")}`;
}

function renderPlayback() {
    const selected = queueEntry(selectedKey);
    const item = selected?.item;
    const active = Boolean(item && ["playing", "paused", "buffering", "loading"].includes(playback.state));
    byId("playing-title").textContent = item?.title || "Nothing playing";
    byId("playing-artist").textContent = item?.subtitle ?? "";
    byId("playback-original").hidden = !item || playback.state !== "error";
    byId("retry-playback-context").hidden = playback.errorCode !== "accountContextUnavailable" || account.canRetryAccountContext !== true;
    const suppliedStream = item && playback.isOwner && ["playing", "paused", "ended"].includes(playback.state);
    let quality = "";
    if (suppliedStream && ["Lossless FLAC", "AAC"].includes(playback.quality))
        quality = playback.quality;
    else if (suppliedStream && account.fixture && playback.quality === "WAV")
        quality = "Fixture WAV";
    byId("stream-quality").hidden = !quality;
    setStatus("stream-quality", quality);
    const artworkButton = byId("playing-cover");
    artworkButton.disabled = !(item?.hasArtwork || item?.artwork);
    putCover(artworkButton, item?.artwork);
    const playing = playback.state === "playing" || playback.state === "buffering";
    const duration = Math.max(0, Number(playback.duration) || 0);
    const position = Math.max(0, Number(playback.position) || 0);
    const index = queue.findIndex(entry => entry.key === selectedKey);
    byId("toggle-play").textContent = playing ? "Pause" : "Play";
    byId("toggle-play").disabled = startingTrack || !queue.length || account.capabilities?.playback === false;
    byId("visualizer-play").textContent = byId("toggle-play").textContent;
    byId("visualizer-play").disabled = byId("toggle-play").disabled;
    byId("previous").disabled = startingTrack || (index <= 0 && position < 3);
    byId("next").disabled = startingTrack || chooseNext() === null;
    byId("elapsed").textContent = formatSeconds(position);
    byId("duration").textContent = formatSeconds(duration);
    const seek = byId("seek");
    seek.max = duration;
    if (document.activeElement !== seek)
        seek.value = position;
    seek.disabled = !active || !duration || playback.seekable === false;
    const volume = Number.isFinite(playback.volume) ? playback.volume : 1;
    if (document.activeElement !== byId("volume"))
        byId("volume").value = Math.round(volume * 100);
    if (Number.isFinite(playback.volume))
        muted = playback.volume <= 0;
    byId("volume").disabled = !active;
    byId("mute").disabled = !active;
    byId("mute").textContent = muted ? "Unmute" : "Mute";
    byId("mute").setAttribute("aria-pressed", muted ? "true" : "false");
    byId("shuffle").disabled = !queue.length;
    byId("shuffle").setAttribute("aria-pressed", shuffle ? "true" : "false");
    byId("repeat").disabled = !queue.length;
    byId("repeat").textContent = `Repeat ${repeat}`;
    byId("repeat").setAttribute("aria-pressed", repeat === "off" ? "false" : "true");
}

async function control(action, args) {
    try {
        const result = await request(action, args);
        if (result.state)
            updatePlayback(result);
    } catch (error) {
        setStatus("playback-status", error.message, true);
    }
}

function togglePlaying() {
    if (playback.state === "playing" || playback.state === "buffering")
        control("pause");
    else if (playback.state === "paused")
        control("resume");
    else
        startTrack(selectedKey ?? queue[0]?.key);
}
byId("toggle-play").addEventListener("click", togglePlaying);
byId("visualizer-play").addEventListener("click", togglePlaying);
byId("retry-playback-context").addEventListener("click", async event => {
    const control = event.currentTarget;
    control.disabled = true;
    try {
        await request("retryAccountContext");
        setStatus("playback-status", "Checking TIDAL account access. Use Play to retry the track.");
    } catch (error) {
        setStatus("playback-status", error.message, true);
    } finally {
        control.disabled = account.accountContext === "loading";
    }
});
byId("playback-original").addEventListener("click", async () => {
    const item = queueEntry(selectedKey)?.item;
    if (!item)
        return;
    try {
        await request("openOriginal", { kind: "track", id: item.id });
    } catch (error) {
        setStatus("playback-status", error.message, true);
    }
});
byId("previous").addEventListener("click", () => {
    const index = queue.findIndex(entry => entry.key === selectedKey);
    if (playback.position >= 3)
        control("seek", { position: 0 });
    else if (index > 0)
        startTrack(queue[index - 1].key);
});
byId("next").addEventListener("click", () => {
    const next = chooseNext();
    if (next !== null)
        startTrack(next);
});
byId("seek").addEventListener("change", event => control("seek", { position: event.target.valueAsNumber }));
byId("volume").addEventListener("change", event => {
    const volume = event.target.valueAsNumber / 100;
    if (volume > 0)
        preMuteVolume = volume;
    control("volume", { volume });
});
byId("mute").addEventListener("click", () => {
    if (!muted && playback.volume > 0)
        preMuteVolume = playback.volume;
    control("volume", { volume: muted ? preMuteVolume : 0 });
});
byId("shuffle").addEventListener("click", () => {
    shuffle = !shuffle;
    upcomingShuffleKeys = shuffle ? shuffledKeys() : [];
    renderPlayback();
});
byId("repeat").addEventListener("click", () => {
    repeat = { off: "all", all: "one", one: "off" }[repeat];
    renderPlayback();
});
byId("clear-queue").addEventListener("click", async () => {
    if (!confirm("Clear all tracks from the queue?"))
        return;
    requestedStart++;
    startingTrack = false;
    queue = [];
    upcomingShuffleKeys = [];
    selectedKey = null;
    const ownedPlayback = playback.isOwner;
    playback = { state: "idle" };
    setStatus("playback-status", "");
    if (ownedPlayback)
        await control("stop");
    renderQueue();
});

function showQueue(show) {
    byId("workspace").classList.toggle("queue-open", show);
    byId("queue").hidden = !show;
    byId("show-queue").setAttribute("aria-expanded", show ? "true" : "false");
    byId(show ? "hide-queue" : "show-queue").focus();
}
byId("show-queue").addEventListener("click", () => showQueue(byId("queue").hidden));
byId("hide-queue").addEventListener("click", () => showQueue(false));

const visualizer = createVisualizer({
    dock: byId("analyzer"),
    dockCanvas: byId("visualizer-dock-canvas"),
    fullCanvas: byId("visualizer-full-canvas"),
    dialog: byId("visualizer-dialog"),
    stage: byId("visualizer-stage"),
    status: byId("analyzer-status"),
    enabled: byId("enable-analysis"),
    expand: byId("expand-visualizer"),
    mode: byId("analysis-mode"),
    fullscreen: byId("fullscreen-visualizer"),
});

function showAnalyzer(open) {
    byId("analyzer").hidden = !open;
    byId("show-analyzer").setAttribute("aria-expanded", open ? "true" : "false");
    byId(open ? "enable-analysis" : "show-analyzer").focus();
    if (open)
        visualizer.schedule();
    else {
        visualizer.clear();
        visualizer.schedule();
    }
}

byId("show-analyzer").addEventListener("click", () => showAnalyzer(byId("analyzer").hidden));
byId("hide-analyzer").addEventListener("click", () => showAnalyzer(false));
byId("expand-visualizer").addEventListener("click", () => {
    byId("visualizer-dialog").showModal();
    visualizer.schedule();
});
byId("close-visualizer").addEventListener("click", () => byId("visualizer-dialog").close());
byId("exit-fullscreen").addEventListener("click", () => document.exitFullscreen().catch(() => {}));
byId("visualizer-dialog").addEventListener("close", () => {
    visualizer.close();
    byId("expand-visualizer").focus();
});
byId("enable-analysis").addEventListener("change", async event => {
    const enabled = event.target.checked;
    try {
        updateAccount(await request("setVisualization", { enabled }));
    } catch (error) {
        byId("enable-analysis").checked = !enabled;
        setStatus("analyzer-status", error.message, true);
        byId("analyzer-status").hidden = false;
    }
});

view = initialView();
window.addEventListener("hashchange", () => navigate(initialView(), { remember: false }));
setStatus("view-status", "Connecting to the Gribble music service…");

let initialized = false;
function initialize() {
    if (initialized || typeof globalThis.ladybird?.sendMessage !== "function")
        return;
    initialized = true;
    document.removeEventListener("WebUILoaded", initialize);
    request("init").then(data => {
        updateAccount(data.account ?? data, false);
        if (data.playback) {
            updatePlayback(data.playback);
            visualizer.updatePlayback(data.playback);
        }
        loadView();
    }).catch(error => setStatus("view-status", error.message, true));
}
document.addEventListener("WebUILoaded", initialize);
initialize();
