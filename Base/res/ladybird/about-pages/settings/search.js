import { registerDialogDeepLink } from "./dialog-deep-link.js";

const searchClose = document.querySelector("#search-close");
const searchCustomAdd = document.querySelector("#search-custom-add");
const searchCustomName = document.querySelector("#search-custom-name");
const searchCustomNickname = document.querySelector("#search-custom-nickname");
const searchCustomURL = document.querySelector("#search-custom-url");
const searchCustomMethod = document.querySelector("#search-custom-method");
const searchCustomPostParameters = document.querySelector("#search-custom-post-parameters");
const searchCustomSuggestionsURL = document.querySelector("#search-custom-suggestions-url");
const searchCustomImageURL = document.querySelector("#search-custom-image-url");
const searchCustomImageMethod = document.querySelector("#search-custom-image-method");
const searchCustomImageParameters = document.querySelector("#search-custom-image-parameters");
const searchDialog = document.querySelector("#search-dialog");
const searchEngine = document.querySelector("#search-engine");
const searchList = document.querySelector("#search-list");
const searchSettings = document.querySelector("#search-settings");
const searchStatus = document.querySelector("#search-edit-status");
const searchExport = document.querySelector("#search-export");
const searchReset = document.querySelector("#search-reset");
const searchCustomCancel = document.querySelector("#search-custom-cancel");
const searchPostGroup = document.querySelector("#search-custom-post-group");
const searchImagePostGroup = document.querySelector("#search-custom-image-post-group");
const searchShortcutStatus = document.querySelector("#search-shortcut-status");

const LOCAL_SHORTCUT_CONTROLS = {
    bookmarks: { enabled: "bookmarksShortcutEnabled", nickname: "bookmarksShortcutNickname", enabledSelector: "#search-bookmarks-shortcut-enabled", nicknameSelector: "#search-bookmarks-shortcut-nickname", fallback: "bookmarks" },
    history: { enabled: "historyShortcutEnabled", nickname: "historyShortcutNickname", enabledSelector: "#search-history-shortcut-enabled", nicknameSelector: "#search-history-shortcut-nickname", fallback: "history" },
    tabs: { enabled: "tabsShortcutEnabled", nickname: "tabsShortcutNickname", enabledSelector: "#search-tabs-shortcut-enabled", nicknameSelector: "#search-tabs-shortcut-nickname", fallback: "tabs" },
};

const SEARCH_CONTROLS = {
    privateEngineId: "#search-private-engine",
    imageEngineId: "#search-image-engine",
    addressSearchEnabled: "#search-address-enabled",
    addressSuggestionsEnabled: "#search-address-suggestions",
    directSiteSuggestionsEnabled: "#search-direct-site-suggestions",
    searchFieldEnabled: "#search-field-enabled",
    searchFieldIsButton: "#search-field-button",
    searchFieldSuggestionsEnabled: "#search-field-suggestions",
    suggestionsRequireNickname: "#search-suggestions-nickname",
    showEngineNickname: "#search-show-nickname",
    alwaysSearchInNewTab: "#search-always-new-tab",
    showEngineIcon: "#search-show-icon",
    searchFieldOnDashboard: "#search-dashboard-field",
    keepLastSelectedEngine: "#search-keep-last-engine",
    retainTypedSearchText: "#search-retain-text",
    searchSelectionInBackground: "#search-selection-background",
};

let SEARCH_ENGINE = {};
let ENGINES = [];
let editingEngineId = null;
let editingEngineBuiltin = false;
let customEngineEditPending = false;
let customEngineResetPending = false;

function selectedEngineID() {
    return searchEngine.querySelector("input:checked")?.value || "";
}

function setStatus(message) {
    searchStatus.textContent = message;
    searchStatus.hidden = !message;
}

function createEngineChoice(engine) {
    const choice = document.createElement("label");
    choice.className = "engine-choice";
    const radio = document.createElement("input");
    radio.type = "radio";
    radio.name = "search-engine";
    radio.value = engine?.id || "";
    radio.dataset.engineName = engine?.name || "";
    radio.dataset.supportsSuggestions = Boolean(engine?.supportsSuggestions);
    const tile = document.createElement("span");
    tile.setAttribute("aria-hidden", "true");
    tile.className = engine ? "letter-tile" : "empty-tile";
    tile.textContent = engine?.name?.charAt(0).toUpperCase() || "";
    const label = document.createElement("span");
    label.className = "engine-name";
    label.textContent = engine ? `${engine.name}${engine.builtin ? " · built-in" : " · custom"}` : "None";
    const check = document.createElementNS("http://www.w3.org/2000/svg", "svg");
    check.setAttribute("class", "engine-check");
    check.setAttribute("viewBox", "0 0 16 16");
    check.setAttribute("aria-hidden", "true");
    const path = document.createElementNS("http://www.w3.org/2000/svg", "path");
    path.setAttribute("d", "M3.5 8.5l3 3 6-7");
    check.append(path);
    choice.append(radio, tile, label, check);
    return choice;
}

function saveSearchEngineSettings(patch) {
    ladybird.sendMessage("setSearchEngineSettings", patch);
}

function fillEngineSelect(select, selectedID, includeNone = true) {
    const options = [];
    if (includeNone) options.push(new Option(select.id === "search-image-engine" ? "No image search engine" : "Use default search engine", ""));
    for (const engine of ENGINES) {
        if (!engine.enabled) continue;
        if (select.id === "search-image-engine" && !engine.supportsImageSearch) continue;
        const label = engine.nickname ? `${engine.name} · ${engine.nickname}` : engine.name;
        options.push(new Option(label, engine.id));
    }
    select.replaceChildren(...options);
    select.value = selectedID || "";
}

function renderEngineSettings() {
    const engines = ENGINES;
    const usableEngines = engines.filter(engine => engine.enabled);
    searchEngine.replaceChildren(createEngineChoice(null), ...usableEngines.map(createEngineChoice));
    const chosen = [...searchEngine.querySelectorAll("input")].find(radio => radio.value === (SEARCH_ENGINE.defaultEngineId || ""));
    if (chosen) chosen.checked = true;
    for (const [key, selector] of Object.entries(SEARCH_CONTROLS)) {
        const control = document.querySelector(selector);
        if (control.type === "checkbox") control.checked = SEARCH_ENGINE[key] === true;
    }
    fillEngineSelect(document.querySelector(SEARCH_CONTROLS.privateEngineId), SEARCH_ENGINE.privateEngineId);
    fillEngineSelect(document.querySelector(SEARCH_CONTROLS.imageEngineId), SEARCH_ENGINE.imageEngineId);
    updateSearchSuggestionsControl();
    for (const scope of Object.values(LOCAL_SHORTCUT_CONTROLS)) {
        document.querySelector(scope.enabledSelector).checked = SEARCH_ENGINE[scope.enabled] !== false;
        document.querySelector(scope.nicknameSelector).value = SEARCH_ENGINE[scope.nickname] || scope.fallback;
    }
    searchShortcutStatus.hidden = true;
    if (searchDialog.open) renderEngineList();
}

function updateSearchSuggestionsControl() {
    const engine = ENGINES.find(candidate => candidate.id === selectedEngineID());
    const address = document.querySelector(SEARCH_CONTROLS.addressSearchEnabled);
    const suggestions = document.querySelector(SEARCH_CONTROLS.addressSuggestionsEnabled);
    const fieldSuggestions = document.querySelector(SEARCH_CONTROLS.searchFieldSuggestionsEnabled);
    const description = document.querySelector("#search-address-suggestions-description");
    const fieldDescription = document.querySelector("#search-field-suggestions-description");
    const supported = Boolean(engine?.supportsSuggestions);
    suggestions.disabled = !address.checked || !supported;
    fieldSuggestions.disabled = !document.querySelector(SEARCH_CONTROLS.searchFieldEnabled).checked || !supported;
    description.textContent = !address.checked ? "Address-field search is disabled." : (!engine ? "Choose a search engine to use search suggestions." : (!supported ? `Suggestions aren't available for ${engine.name}.` : `Sends what you type to ${engine.name}.`));
    fieldDescription.textContent = !document.querySelector(SEARCH_CONTROLS.searchFieldEnabled).checked ? "The separate search field is disabled." : (!engine ? "Choose a search engine to use search suggestions." : (!supported ? `Suggestions aren't available for ${engine.name}.` : `Sends what you type to ${engine.name}.`));
}

function parseParameters(text) {
    const output = [];
    for (const [index, line] of text.split(/\r?\n/).entries()) {
        if (!line.trim()) continue;
        const separator = line.indexOf("=");
        if (separator <= 0) throw new Error(`Form field line ${index + 1} must use name=value`);
        output.push({ name: line.slice(0, separator).trim(), value: line.slice(separator + 1).trim() });
    }
    return output;
}

function serializeParameters(parameters = []) {
    return parameters.map(parameter => `${parameter.name}=${parameter.value}`).join("\n");
}

function beginEdit(engine = null) {
    editingEngineId = engine?.id || null;
    editingEngineBuiltin = Boolean(engine?.builtin);
    searchCustomName.value = engine?.name || "";
    searchCustomNickname.value = engine?.nickname || "";
    searchCustomURL.value = engine?.url || "";
    searchCustomMethod.value = engine?.method || "get";
    searchCustomPostParameters.value = serializeParameters(engine?.parameters);
    searchCustomSuggestionsURL.value = engine?.suggestionsUrl || "";
    searchCustomImageURL.value = engine?.imageSearch?.url || "";
    searchCustomImageMethod.value = engine?.imageSearch?.method || "get";
    searchCustomImageParameters.value = serializeParameters(engine?.imageSearch?.parameters);
    searchCustomAdd.textContent = engine ? "Save changes" : "Add engine";
    searchPostGroup.hidden = searchCustomMethod.value !== "post-form";
    searchImagePostGroup.hidden = searchCustomImageMethod.value !== "post-form";
    setStatus("");
    searchCustomName.focus();
}

function renderEngineList() {
    searchList.replaceChildren();
    const builtin = ENGINES.filter(engine => engine.builtin).sort((a, b) => a.order - b.order);
    const custom = ENGINES.filter(engine => !engine.builtin).sort((a, b) => a.order - b.order);
    if (!builtin.length && !custom.length) {
        const placeholder = document.createElement("div");
        placeholder.className = "dialog-list-item-placeholder";
        placeholder.textContent = "No search engines are available";
        searchList.appendChild(placeholder);
        return;
    }
    const appendRow = (engine, customIndex = -1) => {
        const summary = document.createElement("span");
        summary.className = "dialog-list-item-label";
        const badges = [];
        if (SEARCH_ENGINE.defaultEngineId === engine.id) badges.push("default");
        if (SEARCH_ENGINE.privateEngineId === engine.id) badges.push("private");
        if (SEARCH_ENGINE.imageEngineId === engine.id) badges.push("image");
        if (SEARCH_ENGINE.lastSelectedEngineId === engine.id) badges.push("last used");
        summary.textContent = `${engine.name} · ${engine.nickname} · ${engine.method === "post-form" ? "POST" : "GET"}${engine.enabled ? "" : " · disabled"}${badges.length ? ` · ${badges.join(" · ")}` : ""}`;
        const row = document.createElement("div");
        row.className = "dialog-list-item";
        if (engine.builtin) {
            const enabled = document.createElement("input");
            enabled.type = "checkbox";
            enabled.checked = engine.enabled;
            enabled.setAttribute("aria-label", `Enable ${engine.name}`);
            enabled.addEventListener("change", () => {
                enabled.disabled = true;
                ladybird.sendMessage("setBuiltinSearchEngineEnabled", { id: engine.id, enabled: enabled.checked });
            });
            row.append(summary, enabled);
        } else {
            row.appendChild(summary);
        }
        const edit = document.createElement("button");
        edit.className = "dialog-button";
        edit.textContent = "Edit";
        edit.addEventListener("click", () => beginEdit(engine));
        row.appendChild(edit);
        if (!engine.builtin) {
            const up = document.createElement("button");
            up.className = "dialog-button";
            up.textContent = "↑";
            up.title = `Move ${engine.name} up`;
            up.disabled = customIndex === 0;
            up.addEventListener("click", () => ladybird.sendMessage("moveCustomSearchEngine", { id: engine.id, offset: -1 }));
            const down = document.createElement("button");
            down.className = "dialog-button";
            down.textContent = "↓";
            down.title = `Move ${engine.name} down`;
            down.disabled = customIndex === custom.length - 1;
            down.addEventListener("click", () => ladybird.sendMessage("moveCustomSearchEngine", { id: engine.id, offset: 1 }));
            const remove = document.createElement("button");
            remove.className = "dialog-button";
            remove.textContent = "Remove";
            remove.addEventListener("click", () => ladybird.sendMessage("removeCustomSearchEngine", { id: engine.id }));
            row.append(up, down, remove);
        }
        searchList.appendChild(row);
    };
    for (const engine of builtin) appendRow(engine);
    for (const [index, engine] of custom.entries()) appendRow(engine, index);
}

function validateTemplateURL(raw) {
    let url;
    try { url = new URL(raw.replaceAll("%s", "term").replaceAll("%S", "term").replaceAll("{{imageUrl}}", "https://image.example/").replaceAll("{{imageDataBase64}}", "YWJj")); }
    catch { return false; }
    return ["http:", "https:"].includes(url.protocol) && !url.username && !url.password;
}

function saveCustomSearchEngine() {
    if (customEngineEditPending || customEngineResetPending) return;
    setStatus("");
    const name = searchCustomName.value.trim();
    const nickname = searchCustomNickname.value.trim().toLowerCase();
    if (!name || !/^[a-z0-9._-]{1,32}$/.test(nickname)) {
        setStatus("Enter a name and a unique nickname using letters, numbers, dots, underscores, or hyphens.");
        return;
    }
    if (!validateTemplateURL(searchCustomURL.value)) {
        setStatus("Search URL must be a valid HTTP(S) URL without credentials.");
        return;
    }
    const method = searchCustomMethod.value;
    let parameters = [];
    try { parameters = parseParameters(searchCustomPostParameters.value); }
    catch (error) { setStatus(error.message); return; }
    if (method === "get" && !/%s|%S/.test(searchCustomURL.value)) {
        setStatus("A GET search URL needs %s or %S."); return;
    }
    if (method === "post-form" && !parameters.some(parameter => parameter.value.includes("{{searchTerms}}"))) {
        setStatus("A POST field must include {{searchTerms}}."); return;
    }
    const suggestionsUrl = searchCustomSuggestionsURL.value.trim();
    if (suggestionsUrl && (!validateTemplateURL(suggestionsUrl) || !suggestionsUrl.includes("%s"))) {
        setStatus("Suggestions URL must be HTTP(S) and include %s."); return;
    }
    const imageURL = searchCustomImageURL.value.trim();
    let imageSearch;
    if (imageURL) {
        if (!validateTemplateURL(imageURL)) { setStatus("Image search URL must be a valid credential-free HTTP(S) URL."); return; }
        const imageMethod = searchCustomImageMethod.value;
        let imageParameters = [];
        try { imageParameters = parseParameters(searchCustomImageParameters.value); }
        catch (error) { setStatus(error.message); return; }
        if (imageMethod === "get" && !imageURL.includes("{{imageUrl}}") && !imageURL.includes("{{imageDataBase64}}")) {
            setStatus("An image GET URL must include {{imageUrl}} or {{imageDataBase64}}."); return;
        }
        if (imageMethod === "post-form" && !imageParameters.some(parameter => parameter.value.includes("{{imageUrl}}") || parameter.value.includes("{{imageDataBase64}}"))) {
            setStatus("An image POST field must include {{imageUrl}} or {{imageDataBase64}}."); return;
        }
        imageSearch = { url: imageURL, method: imageMethod, parameters: imageParameters };
    }
    const localNicknames = Object.values(LOCAL_SHORTCUT_CONTROLS).map(scope => document.querySelector(scope.nicknameSelector).value.trim().toLowerCase());
    const collision = ENGINES.some(engine => engine.id !== editingEngineId && (engine.name.toLowerCase() === name.toLowerCase() || (engine.nickname && engine.nickname.toLowerCase() === nickname))) || localNicknames.includes(nickname);
    if (collision) { setStatus("Search engine names and nicknames must be unique."); return; }
    const payload = {
        id: editingEngineId || undefined,
        name,
        nickname,
        url: searchCustomURL.value.trim(),
        method,
        parameters,
        suggestionsUrl,
        suggestionsFormat: ENGINES.find(engine => engine.id === editingEngineId)?.suggestionsFormat || "open-search",
        imageSearch,
        enabled: editingEngineBuiltin ? (ENGINES.find(engine => engine.id === editingEngineId)?.enabled !== false) : true,
    };
    customEngineEditPending = true;
    searchCustomAdd.disabled = true;
    ladybird.sendMessage(editingEngineBuiltin ? "updateBuiltinSearchEngine" : (editingEngineId ? "updateCustomSearchEngine" : "addCustomSearchEngine"), payload);
}

searchEngine.addEventListener("change", () => {
    saveSearchEngineSettings({ defaultEngineId: selectedEngineID() || null, engine: ENGINES.find(engine => engine.id === selectedEngineID())?.name || null });
    updateSearchSuggestionsControl();
});
for (const [key, selector] of Object.entries(SEARCH_CONTROLS)) {
    const control = document.querySelector(selector);
    control.addEventListener("change", () => {
        const value = control.type === "checkbox" ? control.checked : (control.value || null);
        saveSearchEngineSettings({ [key]: value });
        updateSearchSuggestionsControl();
    });
}
document.querySelector("#search-address-enabled").addEventListener("change", updateSearchSuggestionsControl);
function saveLocalShortcut(scopeName) {
    const scope = LOCAL_SHORTCUT_CONTROLS[scopeName];
    const nickname = document.querySelector(scope.nicknameSelector).value.trim().toLowerCase();
    if (!/^[a-z0-9._-]{1,32}$/.test(nickname)) {
        searchShortcutStatus.textContent = "Use 1–32 letters, numbers, dots, underscores, or hyphens for a shortcut.";
        searchShortcutStatus.hidden = false;
        return;
    }
    const otherNicknames = Object.entries(LOCAL_SHORTCUT_CONTROLS)
        .filter(([name]) => name !== scopeName)
        .map(([, other]) => document.querySelector(other.nicknameSelector).value.trim().toLowerCase());
    if (otherNicknames.includes(nickname) || ENGINES.some(engine => engine.nickname?.toLowerCase() === nickname || engine.name.toLowerCase() === nickname)) {
        searchShortcutStatus.textContent = "Local shortcut nicknames must be unique from each other and from search engines.";
        searchShortcutStatus.hidden = false;
        return;
    }
    searchShortcutStatus.hidden = true;
    saveSearchEngineSettings({
        [scope.enabled]: document.querySelector(scope.enabledSelector).checked,
        [scope.nickname]: nickname,
    });
}
for (const [name, scope] of Object.entries(LOCAL_SHORTCUT_CONTROLS)) {
    document.querySelector(scope.enabledSelector).addEventListener("change", () => saveLocalShortcut(name));
    document.querySelector(scope.nicknameSelector).addEventListener("change", () => saveLocalShortcut(name));
}
searchCustomMethod.addEventListener("change", () => { searchPostGroup.hidden = searchCustomMethod.value !== "post-form"; });
searchCustomImageMethod.addEventListener("change", () => { searchImagePostGroup.hidden = searchCustomImageMethod.value !== "post-form"; });
searchCustomAdd.addEventListener("click", saveCustomSearchEngine);
searchCustomCancel.addEventListener("click", () => beginEdit());
function exportCustomSearchEngines() {
    const custom = ENGINES.filter(engine => !engine.builtin).sort((a, b) => a.order - b.order);
    const blob = new Blob([JSON.stringify({ version: 1, engines: custom }, null, 2)], { type: "application/json" });
    const url = URL.createObjectURL(blob);
    const link = document.createElement("a");
    link.href = url;
    link.download = "custom-search-engines.json";
    link.click();
    setTimeout(() => URL.revokeObjectURL(url), 0);
    setStatus("Custom search engine backup download requested.");
}
searchExport.addEventListener("click", exportCustomSearchEngines);
searchReset.addEventListener("click", () => {
    if (customEngineEditPending || customEngineResetPending) return;
    const hasCustomEngines = ENGINES.some(engine => !engine.builtin);
    const prompt = hasCustomEngines
        ? "Reset search engines? Gribble will first save the current search-engine settings to a separate file in the profile directory, then restore the built-in definitions and remove custom search engines."
        : "Reset search engines? Gribble will save the current search-engine settings to a separate file in the profile directory before restoring the built-in definitions.";
    if (!confirm(prompt)) return;
    customEngineResetPending = true;
    searchReset.disabled = true;
    searchCustomAdd.disabled = true;
    ladybird.sendMessage("resetSearchEngines", {});
});
searchSettings.addEventListener("click", () => { location.hash = "searchEngines"; });
searchClose.addEventListener("click", () => searchDialog.close());
registerDialogDeepLink({ hash: "searchEngines", tab: "search", dialog: searchDialog, onOpen: () => { renderEngineList(); beginEdit(); } });
document.addEventListener("WebUILoaded", () => ladybird.sendMessage("loadAvailableEngines"));
document.addEventListener("WebUIMessage", event => {
    if (event.detail.name === "loadSettings") {
        if (!Object.hasOwn(event.detail.data, "searchEngine")) return;
        SEARCH_ENGINE = event.detail.data.searchEngine || {};
        renderEngineSettings();
    } else if (event.detail.name === "loadEngines") {
        ENGINES = event.detail.data.search || [];
        renderEngineSettings();
    } else if (event.detail.name === "searchEngineEditResult") {
        const result = event.detail.data;
        if (result?.success) {
            const message = result.message || "Search engine saved.";
            if (customEngineResetPending) {
                customEngineResetPending = false;
                searchReset.disabled = false;
                searchCustomAdd.disabled = false;
            }
            if (customEngineEditPending) {
                customEngineEditPending = false;
                searchCustomAdd.disabled = false;
                beginEdit();
            } else if (message.startsWith("Built-in search defaults restored")) {
                beginEdit();
            }
            setStatus(message);
        } else {
            if (customEngineResetPending) {
                customEngineResetPending = false;
                searchReset.disabled = false;
                searchCustomAdd.disabled = false;
            }
            if (customEngineEditPending) {
                customEngineEditPending = false;
                searchCustomAdd.disabled = false;
            }
            renderEngineList();
            setStatus(result?.message || result || "Search engine was not saved.");
        }
    }
});
