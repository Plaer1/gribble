const searchNew = document.querySelector("#search-custom-new");
const searchListFilter = document.querySelector("#search-list-filter");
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
const searchCustomEnabled = document.querySelector("#search-custom-enabled");
const searchSelectedRemove = document.querySelector("#search-engine-remove-selected");
const searchSelectedMoveUp = document.querySelector("#search-engine-move-up");
const searchSelectedMoveDown = document.querySelector("#search-engine-move-down");
const searchListActionStatus = document.querySelector("#search-list-action-status");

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
let searchDraftDirty = false;
let customEngineEditPending = false;
let customEngineResetPending = false;
let engineRemovalPendingId = null;
let orderRefreshPending = false;

function selectedEngineID() {
    return searchEngine.value || "";
}

function setStatus(message) {
    searchStatus.textContent = uiText(message);
    searchStatus.hidden = !message;
}

function saveSearchEngineSettings(patch) {
    ladybird.sendMessage("setSearchEngineSettings", patch);
}

function fillEngineSelect(select, selectedID, includeNone = true) {
    const options = [];
    if (includeNone) options.push(new Option(select.id === "search-image-engine" ? uiText("No image search engine") : uiText("Use default search engine"), ""));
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
    searchEngine.replaceChildren(new Option(uiText("None"), ""), ...usableEngines.map(engine => new Option(engine.nickname ? `${engine.name} · ${engine.nickname}` : engine.name, engine.id)));
    searchEngine.value = SEARCH_ENGINE.defaultEngineId || "";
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
    renderEngineList();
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
    description.textContent = !address.checked ? uiText("Address-field search is disabled.") : (!engine ? uiText("Choose a search engine to use search suggestions.") : (!supported ? uiText`Suggestions aren't available for ${engine.name}.` : uiText`Sends what you type to ${engine.name}.`));
    fieldDescription.textContent = !document.querySelector(SEARCH_CONTROLS.searchFieldEnabled).checked ? uiText("The separate search field is disabled.") : (!engine ? uiText("Choose a search engine to use search suggestions.") : (!supported ? uiText`Suggestions aren't available for ${engine.name}.` : uiText`Sends what you type to ${engine.name}.`));
}

function parseParameters(text) {
    const output = [];
    for (const [index, line] of text.split(/\r?\n/).entries()) {
        if (!line.trim()) continue;
        const separator = line.indexOf("=");
        if (separator <= 0) throw new Error(uiText`Form field line ${index + 1} must use name=value`);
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
    searchDraftDirty = false;
    searchCustomEnabled.checked = engine?.enabled !== false;
    searchCustomName.value = engine?.name || "";
    searchCustomNickname.value = engine?.nickname || "";
    searchCustomURL.value = engine?.url || "";
    searchCustomMethod.value = engine?.method || "get";
    searchCustomPostParameters.value = serializeParameters(engine?.parameters);
    searchCustomSuggestionsURL.value = engine?.suggestionsUrl || "";
    searchCustomImageURL.value = engine?.imageSearch?.url || "";
    searchCustomImageMethod.value = engine?.imageSearch?.method || "get";
    searchCustomImageParameters.value = serializeParameters(engine?.imageSearch?.parameters);
    searchCustomAdd.textContent = engine ? uiText("Save changes") : uiText("Add engine");
    searchPostGroup.hidden = searchCustomMethod.value !== "post-form";
    searchImagePostGroup.hidden = searchCustomImageMethod.value !== "post-form";
    setStatus("");
    searchCustomName.focus();
}

function chooseEngineForEditing(engine) {
    if (engine.id === editingEngineId) return;
    if (searchDraftDirty && !confirm(uiText("Discard unsaved search-engine edits?"))) return;
    beginEdit(engine);
    renderEngineList();
}

function renderEngineList() {
    searchList.replaceChildren();
    const filter = searchListFilter.value.trim().toLocaleLowerCase();
    const matches = engine => [engine.name, engine.nickname, engine.url].some(value => String(value || "").toLocaleLowerCase().includes(filter));
    const builtin = ENGINES.filter(engine => engine.builtin && matches(engine)).sort((a, b) => a.order - b.order);
    const custom = ENGINES.filter(engine => !engine.builtin && matches(engine)).sort((a, b) => a.order - b.order);
    if (!builtin.length && !custom.length) {
        const placeholder = document.createElement("div");
        placeholder.className = "dialog-list-item-placeholder";
        placeholder.textContent = filter ? uiText("No engines match this filter.") : uiText("No search engines are available");
        searchList.appendChild(placeholder);
        renderSelectedEngineActions();
        return;
    }
    const appendRow = engine => {
        const row = document.createElement("div");
        row.className = "search-engine-row";
        row.setAttribute("role", "listitem");
        if (engine.id === editingEngineId) row.classList.add("is-selected");
        const summary = document.createElement("button");
        summary.type = "button";
        summary.className = "search-engine-row-summary";
        summary.setAttribute("aria-pressed", engine.id === editingEngineId ? "true" : "false");
        summary.setAttribute("aria-label", `${engine.name}${engine.enabled ? "" : ", disabled"}`);
        const icon = document.createElementNS("http://www.w3.org/2000/svg", "svg");
        icon.classList.add("search-engine-icon");
        icon.setAttribute("viewBox", "0 0 24 24");
        icon.setAttribute("aria-hidden", "true");
        const iconPath = document.createElementNS("http://www.w3.org/2000/svg", "path");
        iconPath.setAttribute("d", "M10.8 3.5a7.3 7.3 0 1 0 4.6 13l5.1 5.1 1.4-1.4-5.1-5.1a7.3 7.3 0 0 0-6-11.6Zm0 2a5.3 5.3 0 1 1 0 10.6 5.3 5.3 0 0 1 0-10.6Z");
        icon.append(iconPath);
        const summaryText = document.createElement("span");
        const title = document.createElement("span");
        title.textContent = engine.name;
        const details = document.createElement("small");
        const badges = [];
        if (SEARCH_ENGINE.defaultEngineId === engine.id) badges.push("default");
        if (SEARCH_ENGINE.privateEngineId === engine.id) badges.push("private");
        if (SEARCH_ENGINE.imageEngineId === engine.id) badges.push("image");
        if (SEARCH_ENGINE.lastSelectedEngineId === engine.id) badges.push(uiText("last used"));
        details.textContent = `${engine.nickname || uiText("No nickname")} · ${engine.method === "post-form" ? "POST" : "GET"}${engine.enabled ? "" : uiText(" · off")}${badges.length ? ` · ${badges.join(" · ")}` : ""}`;
        summaryText.append(title, details);
        summary.append(icon, summaryText);
        summary.addEventListener("click", () => chooseEngineForEditing(engine));
        row.append(summary);
        searchList.appendChild(row);
    };
    for (const engine of builtin) appendRow(engine);
    for (const engine of custom) appendRow(engine);
    renderSelectedEngineActions();
}


function selectedEngine() {
    return ENGINES.find(engine => engine.id === editingEngineId) || null;
}

function renderSelectedEngineActions() {
    const engine = selectedEngine();
    const filter = searchListFilter.value.trim().toLocaleLowerCase();
    const visible = engine && [engine.name, engine.nickname, engine.url].some(value => String(value || "").toLocaleLowerCase().includes(filter));
    const custom = ENGINES.filter(candidate => !candidate.builtin).sort((a, b) => a.order - b.order);
    const customIndex = engine && !engine.builtin ? custom.findIndex(candidate => candidate.id === engine.id) : -1;
    const filterActive = filter.length > 0;
    searchSelectedRemove.disabled = !engine || !visible || engineRemovalPendingId !== null || customEngineEditPending || customEngineResetPending;
    const mutationPending = engineRemovalPendingId !== null || customEngineEditPending || customEngineResetPending || orderRefreshPending;
    searchSelectedMoveUp.disabled = !engine || engine.builtin || !visible || filterActive || customIndex <= 0 || mutationPending;
    searchSelectedMoveDown.disabled = !engine || engine.builtin || !visible || filterActive || customIndex < 0 || customIndex >= custom.length - 1 || mutationPending;
    searchSelectedMoveUp.title = filterActive ? uiText("Clear the filter to reorder the full custom-engine list") : uiText`Move ${engine?.name || uiText("selected engine")} up`;
    searchSelectedMoveDown.title = filterActive ? uiText("Clear the filter to reorder the full custom-engine list") : uiText`Move ${engine?.name || uiText("selected engine")} down`;
    searchSelectedRemove.textContent = engine?.builtin ? uiText("Remove built-in") : uiText("Remove selected");
    if (!engine)
        searchListActionStatus.textContent = uiText("Select an engine to edit or remove it.");
    else if (!visible)
        searchListActionStatus.textContent = uiText("The selected engine is hidden by this filter. Clear the filter to manage it.");
    else if (engine.builtin)
        searchListActionStatus.textContent = uiText("Built-in engines cannot be reordered. Disable keeps one listed; Remove hides it from this profile.");
    else if (filterActive)
        searchListActionStatus.textContent = uiText("Clear the filter to reorder the full custom-engine list.");
    else
        searchListActionStatus.textContent = uiText("Custom engines can be reordered with the arrows.");
}

function removeSelectedEngine() {
    const engine = selectedEngine();
    if (!engine || !searchListActionStatus || engineRemovalPendingId !== null || customEngineEditPending || customEngineResetPending)
        return;
    if (!searchList.querySelector(`.search-engine-row-summary[aria-pressed="true"]`)) return;
    if (searchDraftDirty && !confirm(uiText("Discard unsaved search-engine edits before removing this engine?"))) return;
    if (!confirm(uiText`Remove ${engine.name} from this profile? Restore defaults can bring it back.`)) return;
    engineRemovalPendingId = engine.id;
    searchSelectedRemove.disabled = true;
    setStatus(uiText`Removing ${engine.name}…`);
    if (engine.builtin)
        ladybird.sendMessage("removeBuiltinSearchEngine", { id: engine.id });
    else
        ladybird.sendMessage("removeCustomSearchEngine", { id: engine.id });
    renderSelectedEngineActions();
}

function moveSelectedEngine(offset) {
    const engine = selectedEngine();
    if (!engine || engine.builtin || searchListFilter.value.trim() || orderRefreshPending || customEngineEditPending || customEngineResetPending) return;
    orderRefreshPending = true;
    renderSelectedEngineActions();
    ladybird.sendMessage("moveCustomSearchEngine", { id: engine.id, offset });
    ladybird.sendMessage("loadAvailableEngines");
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
        setStatus(uiText("Enter a name and a unique nickname using letters, numbers, dots, underscores, or hyphens."));
        return;
    }
    if (!validateTemplateURL(searchCustomURL.value)) {
        setStatus(uiText("Search URL must be a valid HTTP(S) URL without credentials."));
        return;
    }
    const method = searchCustomMethod.value;
    let parameters = [];
    try { parameters = parseParameters(searchCustomPostParameters.value); }
    catch (error) { setStatus(error.message); return; }
    if (method === "get" && !/%s|%S/.test(searchCustomURL.value)) {
        setStatus(uiText("A GET search URL needs %s or %S.")); return;
    }
    if (method === "post-form" && !parameters.some(parameter => parameter.value.includes("{{searchTerms}}"))) {
        setStatus(uiText("A POST field must include {{searchTerms}}.")); return;
    }
    const suggestionsUrl = searchCustomSuggestionsURL.value.trim();
    if (suggestionsUrl && (!validateTemplateURL(suggestionsUrl) || !suggestionsUrl.includes("%s"))) {
        setStatus(uiText("Suggestions URL must be HTTP(S) and include %s.")); return;
    }
    const imageURL = searchCustomImageURL.value.trim();
    let imageSearch;
    if (imageURL) {
        if (!validateTemplateURL(imageURL)) { setStatus(uiText("Image search URL must be a valid credential-free HTTP(S) URL.")); return; }
        const imageMethod = searchCustomImageMethod.value;
        let imageParameters = [];
        try { imageParameters = parseParameters(searchCustomImageParameters.value); }
        catch (error) { setStatus(error.message); return; }
        if (imageMethod === "get" && !imageURL.includes("{{imageUrl}}") && !imageURL.includes("{{imageDataBase64}}")) {
            setStatus(uiText("An image GET URL must include {{imageUrl}} or {{imageDataBase64}}.")); return;
        }
        if (imageMethod === "post-form" && !imageParameters.some(parameter => parameter.value.includes("{{imageUrl}}") || parameter.value.includes("{{imageDataBase64}}"))) {
            setStatus(uiText("An image POST field must include {{imageUrl}} or {{imageDataBase64}}.")); return;
        }
        imageSearch = { url: imageURL, method: imageMethod, parameters: imageParameters };
    }
    const localNicknames = Object.values(LOCAL_SHORTCUT_CONTROLS).map(scope => document.querySelector(scope.nicknameSelector).value.trim().toLowerCase());
    const collision = ENGINES.some(engine => engine.id !== editingEngineId && (engine.name.toLowerCase() === name.toLowerCase() || (engine.nickname && engine.nickname.toLowerCase() === nickname))) || localNicknames.includes(nickname);
    if (collision) { setStatus(uiText("Search engine names and nicknames must be unique.")); return; }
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
        enabled: searchCustomEnabled.checked,
    };
    customEngineEditPending = true;
    searchCustomAdd.disabled = true;
    renderSelectedEngineActions();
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
        searchShortcutStatus.textContent = uiText("Use 1–32 letters, numbers, dots, underscores, or hyphens for a shortcut.");
        searchShortcutStatus.hidden = false;
        return;
    }
    const otherNicknames = Object.entries(LOCAL_SHORTCUT_CONTROLS)
        .filter(([name]) => name !== scopeName)
        .map(([, other]) => document.querySelector(other.nicknameSelector).value.trim().toLowerCase());
    if (otherNicknames.includes(nickname) || ENGINES.some(engine => engine.nickname?.toLowerCase() === nickname || engine.name.toLowerCase() === nickname)) {
        searchShortcutStatus.textContent = uiText("Local shortcut nicknames must be unique from each other and from search engines.");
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
searchCustomCancel.addEventListener("click", () => { beginEdit(selectedEngine()); renderEngineList(); });
searchNew.addEventListener("click", () => {
    if (searchDraftDirty && !confirm(uiText("Discard unsaved search-engine edits and start a new engine?"))) return;
    beginEdit();
    renderEngineList();
    searchCustomName.focus();
});
for (const control of document.querySelectorAll("#search-engine-edit-form input, #search-engine-edit-form select, #search-engine-edit-form textarea")) {
    control.addEventListener("input", () => { searchDraftDirty = true; });
    control.addEventListener("change", () => { searchDraftDirty = true; });
}
searchListFilter.addEventListener("input", renderEngineList);
searchSelectedRemove.addEventListener("click", removeSelectedEngine);
searchSelectedMoveUp.addEventListener("click", () => moveSelectedEngine(-1));
searchSelectedMoveDown.addEventListener("click", () => moveSelectedEngine(1));
document.querySelector("#search-engine-edit-form").addEventListener("submit", event => { event.preventDefault(); saveCustomSearchEngine(); });
function exportCustomSearchEngines() {
    const custom = ENGINES.filter(engine => !engine.builtin).sort((a, b) => a.order - b.order);
    const blob = new Blob([JSON.stringify({ version: 1, engines: custom }, null, 2)], { type: "application/json" });
    const url = URL.createObjectURL(blob);
    const link = document.createElement("a");
    link.href = url;
    link.download = "custom-search-engines.json";
    link.click();
    setTimeout(() => URL.revokeObjectURL(url), 0);
    setStatus(uiText("Custom search engine backup download requested."));
}
searchExport.addEventListener("click", exportCustomSearchEngines);
searchReset.addEventListener("click", () => {
    if (customEngineEditPending || customEngineResetPending) return;
    const hasCustomEngines = ENGINES.some(engine => !engine.builtin);
    const prompt = hasCustomEngines
        ? uiText("Reset search engines? Gribble will first save the current search-engine settings to a separate file in the profile directory, then restore the built-in definitions and remove custom search engines.")
        : uiText("Reset search engines? Gribble will save the current search-engine settings to a separate file in the profile directory before restoring the built-in definitions.");
    if (!confirm(prompt)) return;
    customEngineResetPending = true;
    searchReset.disabled = true;
    searchCustomAdd.disabled = true;
    renderSelectedEngineActions();
    ladybird.sendMessage("resetSearchEngines", {});
});
searchSettings.addEventListener("click", () => { location.hash = "searchEngines"; searchDialog.scrollIntoView({ block: "start" }); searchListFilter.focus(); });
document.addEventListener("SettingsReady", () => ladybird.sendMessage("loadAvailableEngines"));
document.addEventListener("WebUIMessage", event => {
    if (event.detail.name === "loadSettings") {
        if (!Object.hasOwn(event.detail.data, "searchEngine")) return;
        SEARCH_ENGINE = event.detail.data.searchEngine || {};
        renderEngineSettings();
    } else if (event.detail.name === "loadEngines") {
        ENGINES = event.detail.data.search || [];
        if (orderRefreshPending) {
            orderRefreshPending = false;
            setStatus(uiText("Custom-engine order refreshed."));
        }
        renderEngineSettings();
    } else if (event.detail.name === "searchEngineEditResult") {
        const result = event.detail.data;
        if (result?.success) {
            const message = result.message || uiText("Search engine saved.");
            if (customEngineResetPending) {
                customEngineResetPending = false;
                searchReset.disabled = false;
                searchCustomAdd.disabled = false;
            }
            if (engineRemovalPendingId !== null) {
                engineRemovalPendingId = null;
                editingEngineId = null;
                beginEdit();
                ladybird.sendMessage("loadAvailableEngines");
            }
            if (customEngineEditPending) {
                customEngineEditPending = false;
                searchCustomAdd.disabled = false;
                beginEdit();
            } else if (message.startsWith("Built-in search defaults restored")) {
                beginEdit();
            }
            setStatus(message);
            renderEngineList();
            ladybird.sendMessage("loadAvailableEngines");
        } else {
            if (customEngineResetPending) {
                customEngineResetPending = false;
                searchReset.disabled = false;
                searchCustomAdd.disabled = false;
            }
            if (engineRemovalPendingId !== null) engineRemovalPendingId = null;
            if (orderRefreshPending) orderRefreshPending = false;
            if (customEngineEditPending) {
                customEngineEditPending = false;
                searchCustomAdd.disabled = false;
            }
            renderEngineList();
            setStatus(result?.message || result || uiText("Search engine was not saved."));
        }
    }
});
