const PAGE_SIZE = 100;
const MAX_SOURCE_BYTES = 2 * 1024 * 1024;
const MAX_IMPORT_FILE_BYTES = 13 * 1024 * 1024;
let pageOffset = 0;
let hasMore = false;
let selectedId = null;
let selectedRevision = 0;
let selectedHasLocalEdits = false;
let selectedOrder = 0;
let selectedEnabled = true;
let selectedName = "";
let currentKind = "script";
let currentReview = null;
let requestCounter = 0;
let pageGeneration = 0;
let selectionGeneration = 0;
let sourceGeneration = 0;
let stageRequestGeneration = 0;

const list = document.querySelector("#customization-list");
const editor = document.querySelector("#source-editor");
const status = document.querySelector("#global-status");
const previewPanel = document.querySelector("#preview-panel");
const reviewPanel = document.querySelector("#review-panel");
const selectedActions = document.querySelector("#selected-actions");

function requestId() {
    requestCounter += 1;
    return `${Date.now().toString(36)}-${requestCounter.toString(36)}`;
}

function sendRequest(name, payload, responseName) {
    const id = requestId();
    return new Promise((resolve, reject) => {
        const timeout = setTimeout(() => {
            document.removeEventListener("WebUIMessage", onMessage);
            reject(new Error("The browser did not respond."));
        }, 15000);
        const onMessage = event => {
            if (event.detail.name !== responseName || event.detail.data?.requestId !== id)
                return;
            clearTimeout(timeout);
            document.removeEventListener("WebUIMessage", onMessage);
            const result = event.detail.data;
            if (!result.success)
                reject(new Error(result.message || "The operation failed."));
            else
                resolve(result);
        };
        document.addEventListener("WebUIMessage", onMessage);
        ladybird.sendMessage(name, { requestId: id, ...payload });
    });
}

function setStatus(message, isError = false) {
    status.textContent = message;
    status.dataset.error = isError ? "true" : "false";
}

function setKind(kind) {
    currentKind = kind;
    document.querySelector("#kind-label").textContent = kind === "style" ? "User style" : "Userscript";
}

function hideReview() {
    currentReview = null;
    reviewPanel.hidden = true;
    const confirmButton = document.querySelector("#confirm-save");
    confirmButton.textContent = "Save reviewed version";
    confirmButton.disabled = false;
    document.querySelector("#grant-options").replaceChildren();
    document.querySelector("#overwrite-local-edits").checked = false;
}

function discardCurrentReview() {
    const reviewKey = currentReview?.reviewKey;
    hideReview();
    if (reviewKey)
        sendRequest("cancelCustomizationReview", { reviewKey }, "customizationMutationResult").catch(() => {});
}

function hidePreview() {
    previewPanel.hidden = true;
    document.querySelector("#preview-details").replaceChildren();
}

function appendTextItem(parent, text) {
    const item = document.createElement("li");
    item.textContent = text;
    parent.append(item);
}

function validateSourceSize(source) {
    if (new TextEncoder().encode(source).byteLength > MAX_SOURCE_BYTES)
        throw new Error("Source exceeds the 2 MiB limit.");
}

async function loadPage() {
    const generation = ++pageGeneration;
    const requestedOffset = pageOffset;
    try {
        const result = await sendRequest("listCustomizations", { offset: requestedOffset, limit: PAGE_SIZE }, "customizationsListed");
        if (generation !== pageGeneration || requestedOffset !== pageOffset)
            return;
        hasMore = result.hasMore;
        document.querySelector("#previous-page").disabled = pageOffset === 0;
        document.querySelector("#next-page").disabled = !hasMore;
        list.replaceChildren();
        if (result.items.length === 0) {
            appendTextItem(list, "No saved customizations yet.");
            return;
        }
        for (const item of result.items) {
            const row = document.createElement("li");
            row.className = "list-row";
            row.dataset.installationId = item.id;
            const select = document.createElement("button");
            select.className = "item-select";
            select.type = "button";
            select.textContent = `${item.name} · ${item.kind} · ${item.version || "no version"}`;
            select.setAttribute("aria-label", `Edit ${item.name}, ${item.kind}`);
            select.addEventListener("click", () => loadItem(item));
            const statusText = document.createElement("span");
            statusText.className = "execution-status";
            statusText.textContent = "Execution unavailable";
            const enabledLabel = document.createElement("label");
            enabledLabel.className = "list-enabled";
            const enabled = document.createElement("input");
            enabled.type = "checkbox";
            enabled.checked = item.enabled;
            enabled.setAttribute("aria-label", `Enable ${item.name} in storage`);
            enabled.addEventListener("change", async () => {
                const requestedEnabled = enabled.checked;
                enabled.disabled = true;
                try {
                    await sendRequest("setCustomizationEnabled", { id: item.id, enabled: requestedEnabled }, "customizationMutationResult");
                    if (selectedId === item.id) {
                        selectedEnabled = requestedEnabled;
                        document.querySelector("#enabled-toggle").checked = requestedEnabled;
                        if (currentReview?.id === item.id)
                            hideReview();
                    }
                    setStatus("Enablement saved. Execution integration is not available yet.");
                } catch (error) {
                    enabled.checked = !requestedEnabled;
                    setStatus(error.message, true);
                } finally {
                    enabled.disabled = false;
                }
            });
            enabledLabel.append(enabled, document.createTextNode("Stored enabled"));
            row.append(select, statusText, enabledLabel);
            list.append(row);
        }
    } catch (error) {
        if (generation === pageGeneration)
            setStatus(error.message, true);
    }
}

async function loadItem(item) {
    discardCurrentReview();
    const generation = ++selectionGeneration;
    try {
        const result = await sendRequest("getCustomization", { id: item.id }, "customizationLoaded");
        if (generation !== selectionGeneration)
            return;
        selectedId = result.id;
        selectedName = result.name;
        selectedRevision = result.revision;
        selectedHasLocalEdits = result.hasLocalEdits;
        selectedOrder = result.order;
        selectedEnabled = result.enabled;
        setKind(result.kind);
        document.querySelector("#editor-context").textContent = `Editing ${result.name} at revision ${result.revision}. Changes are staged for review.`;
        editor.value = result.source;
        ++sourceGeneration;
        selectedActions.hidden = false;
        document.querySelector("#enabled-toggle").checked = result.enabled;
        document.querySelector("#export-source").disabled = false;
        hideReview();
        hidePreview();
        setStatus("Source loaded. Editing does not execute it.");
    } catch (error) {
        if (generation === selectionGeneration)
            setStatus(error.message, true);
    }
}

function beginNew(kind) {
    discardCurrentReview();
    ++selectionGeneration;
    ++sourceGeneration;
    selectedId = null;
    selectedName = "";
    selectedRevision = 0;
    selectedHasLocalEdits = false;
    selectedOrder = 0;
    selectedEnabled = true;
    setKind(kind);
    document.querySelector("#editor-context").textContent = "New source is parsed for metadata only and will be saved only after review.";
    editor.value = kind === "style"
        ? "/* ==UserStyle==\n@name        New user style\n@namespace   local\n@version     1.0.0\n==/UserStyle== */\n\n"
        : "// ==UserScript==\n// @name        New userscript\n// @namespace   local\n// @version     1.0.0\n// @grant       none\n// ==/UserScript==\n\n";
    selectedActions.hidden = true;
    document.querySelector("#export-source").disabled = true;
    hideReview();
    hidePreview();
    editor.focus();
}

function renderPreview(preview) {
    previewPanel.hidden = false;
    document.querySelector("#preview-summary").textContent = `${preview.name || "Unnamed"} · ${preview.kind} · ${preview.version || "no version"}${preview.valid ? " · metadata valid" : " · metadata needs attention"}`;
    const details = document.querySelector("#preview-details");
    details.replaceChildren();
    for (const grant of preview.requestedGrants || [])
        appendTextItem(details, `Requests metadata grant: ${grant}`);
    for (const dependency of preview.dependencies || [])
        appendTextItem(details, `Dependency recorded, not downloaded: ${dependency}`);
    for (const unknown of preview.unknownMetadata || [])
        appendTextItem(details, `Unrecognized metadata retained: ${unknown}`);
    for (const variable of preview.variables || [])
        appendTextItem(details, `Style variable: ${variable}`);
    for (const diagnostic of preview.diagnostics || [])
        appendTextItem(details, `${diagnostic.severity} at line ${diagnostic.line}: ${diagnostic.message}`);
    appendTextItem(details, preview.executionStatus);
}

async function checkMetadata() {
    const generation = sourceGeneration;
    const selection = selectionGeneration;
    const source = editor.value;
    const kind = currentKind;
    try {
        validateSourceSize(source);
        const result = await sendRequest("previewCustomizationSource", { kind, source }, "customizationPreviewed");
        if (generation !== sourceGeneration || selection !== selectionGeneration || source !== editor.value)
            return;
        renderPreview(result);
        setStatus(result.valid ? "Metadata checked. Source was not executed." : "Metadata check found issues; source was not executed.", !result.valid);
    } catch (error) {
        if (generation === sourceGeneration && selection === selectionGeneration)
            setStatus(error.message, true);
    }
}

function renderReview(review) {
    currentReview = review;
    reviewPanel.hidden = false;
    document.querySelector("#confirm-save").textContent = "Save reviewed version";
    document.querySelector("#review-summary").textContent = `Candidate revision ${review.candidateRevision} for ${review.name || review.id}. Promotion applies storage only; execution is unavailable.`;
    const options = document.querySelector("#grant-options");
    options.replaceChildren();
    for (const grant of review.addedGrants) {
        const label = document.createElement("label");
        label.className = "check-row";
        const checkbox = document.createElement("input");
        checkbox.type = "checkbox";
        checkbox.value = grant;
        checkbox.setAttribute("aria-label", `Acknowledge requested metadata grant ${grant}`);
        const text = document.createElement("span");
        text.textContent = `Acknowledge new metadata request: ${grant}`;
        label.append(checkbox, text);
        options.append(label);
    }
    document.querySelector("#overwrite-row").hidden = !review.overwritesLocalEdits;
    document.querySelector("#confirm-save").disabled = !review.valid;
    renderPreview(review);
}

async function stageCurrentSource() {
    const requestGeneration = ++stageRequestGeneration;
    discardCurrentReview();
    const generation = sourceGeneration;
    const selection = selectionGeneration;
    const source = editor.value;
    const kind = currentKind;
    const id = selectedId;
    const localEdit = id !== null;
    const order = selectedOrder;
    const enabled = selectedEnabled;
    try {
        validateSourceSize(source);
        const result = await sendRequest("stageCustomization", {
            kind,
            id,
            source,
            localEdit,
            order,
            enabled,
        }, "customizationStaged");
        if (requestGeneration !== stageRequestGeneration || generation !== sourceGeneration || selection !== selectionGeneration || source !== editor.value) {
            await sendRequest("cancelCustomizationReview", { reviewKey: result.reviewKey }, "customizationMutationResult").catch(() => {});
            return;
        }
        renderReview(result);
        setStatus("Candidate staged. Review metadata and requested grants before saving.");
    } catch (error) {
        if (requestGeneration === stageRequestGeneration && generation === sourceGeneration && selection === selectionGeneration)
            setStatus(error.message, true);
    }
}

async function confirmSave() {
    if (!currentReview)
        return;
    const submittedReview = currentReview;
    const submittedSourceGeneration = sourceGeneration;
    const submittedSelectionGeneration = selectionGeneration;
    const submittedStageRequestGeneration = stageRequestGeneration;
    const acknowledgements = [...document.querySelectorAll("#grant-options input:checked")].map(input => input.value);
    const overwriteLocalEdits = document.querySelector("#overwrite-local-edits").checked;
    const confirmButton = document.querySelector("#confirm-save");
    confirmButton.disabled = true;
    confirmButton.textContent = "Saving…";
    setStatus("Saving reviewed version to storage…");
    try {
        await sendRequest("promoteCustomization", {
            reviewKey: submittedReview.reviewKey,
            acknowledgeAddedGrants: acknowledgements,
            overwriteLocalEdits,
        }, "customizationMutationResult");
        const stillShowingSubmission = currentReview === submittedReview
            && sourceGeneration === submittedSourceGeneration
            && selectionGeneration === submittedSelectionGeneration;
        if (stillShowingSubmission) {
            hideReview();
            pageOffset = 0;
        }
        await loadPage();
        const contextStillMatches = stillShowingSubmission
            && sourceGeneration === submittedSourceGeneration
            && selectionGeneration === submittedSelectionGeneration
            && stageRequestGeneration === submittedStageRequestGeneration
            && currentReview === null;
        if (contextStillMatches) {
            const matchingButton = [...document.querySelectorAll("#customization-list .list-row")]
                .find(row => row.dataset.installationId === submittedReview.id)?.querySelector(".item-select");
            if (matchingButton)
                matchingButton.click();
            setStatus("Storage saved. Execution integration is not available yet.");
        }
    } catch (error) {
        if (currentReview === submittedReview)
            setStatus(error.message, true);
    } finally {
        if (currentReview === submittedReview)
            confirmButton.disabled = !submittedReview.valid;
        if (currentReview === submittedReview)
            confirmButton.textContent = "Save reviewed version";
    }
}

async function readSelectedFile(file) {
    const startingSelectionGeneration = selectionGeneration;
    if (file.size > MAX_IMPORT_FILE_BYTES)
        throw new Error("Selected import file exceeds the 13 MiB limit.");
    const text = await file.text();
    if (startingSelectionGeneration !== selectionGeneration)
        return;
    if (file.name.toLowerCase().endsWith(".json")) {
        const record = JSON.parse(text);
        const imported = record.installation || record;
        if (typeof imported.source !== "string")
            throw new Error("Structured import needs a source string.");
        validateSourceSize(imported.source);
        if (imported.kind !== "script" && imported.kind !== "style")
            throw new Error("Structured import kind must be script or style.");
        beginNew(imported.kind);
        editor.value = imported.source;
        ++sourceGeneration;
        selectedOrder = Number.isSafeInteger(imported.order) ? imported.order : 0;
        selectedEnabled = typeof imported.enabled === "boolean" ? imported.enabled : true;
        const generation = sourceGeneration;
        const selection = selectionGeneration;
        const reviewRequestGeneration = ++stageRequestGeneration;
        const result = await sendRequest("stageCustomizationImport", { record: imported }, "customizationStaged");
        if (reviewRequestGeneration !== stageRequestGeneration || generation !== sourceGeneration || selection !== selectionGeneration) {
            await sendRequest("cancelCustomizationReview", { reviewKey: result.reviewKey }, "customizationMutationResult").catch(() => {});
            return;
        }
        renderReview(result);
        return;
    }
    validateSourceSize(text);
    const kind = file.name.toLowerCase().endsWith(".user.css") || file.name.toLowerCase().endsWith(".css") ? "style" : "script";
    beginNew(kind);
    editor.value = text;
    ++sourceGeneration;
    await stageCurrentSource();
}

async function rollbackSelected() {
    if (!selectedId || !window.confirm("Restore the previous saved source revision?"))
        return;
    const id = selectedId;
    const generation = selectionGeneration;
    try {
        await sendRequest("rollbackCustomization", { id }, "customizationMutationResult");
        await loadPage();
        if (generation === selectionGeneration && selectedId === id) {
            const row = [...document.querySelectorAll("#customization-list .list-row")].find(item => item.dataset.installationId === id);
            row?.querySelector(".item-select")?.click();
            setStatus("Previous source revision restored. Execution integration is not available yet.");
        }
    } catch (error) {
        if (generation === selectionGeneration && selectedId === id)
            setStatus(error.message, true);
    }
}

async function removeSelected() {
    if (!selectedId)
        return;
    const id = selectedId;
    const name = selectedName;
    const generation = selectionGeneration;
    const confirmation = window.prompt(`Type the saved item name exactly to remove it: ${name}`);
    if (confirmation === null)
        return;
    try {
        await sendRequest("removeCustomization", { id, confirmName: confirmation }, "customizationMutationResult");
        const stillSelected = generation === selectionGeneration && selectedId === id;
        if (stillSelected)
            beginNew("script");
        await loadPage();
        if (stillSelected)
            setStatus("Customization removed from storage.");
    } catch (error) {
        if (generation === selectionGeneration && selectedId === id)
            setStatus(error.message, true);
    }
}

async function saveEnablement() {
    if (!selectedId)
        return;
    const id = selectedId;
    const generation = selectionGeneration;
    const enabled = document.querySelector("#enabled-toggle").checked;
    try {
        await sendRequest("setCustomizationEnabled", { id, enabled }, "customizationMutationResult");
        if (selectedId === id) {
            selectedEnabled = enabled;
            if (currentReview?.id === id)
                hideReview();
        }
        if (generation === selectionGeneration && selectedId === id)
            setStatus("Enablement saved. Execution integration is not available yet.");
        await loadPage();
    } catch (error) {
        if (generation === selectionGeneration && selectedId === id) {
            document.querySelector("#enabled-toggle").checked = selectedEnabled;
            setStatus(error.message, true);
        }
    }
}

function exportSource() {
    if (!selectedId)
        return;
    const extension = currentKind === "style" ? "user.css" : "user.js";
    const blob = new Blob([editor.value], { type: "text/plain;charset=utf-8" });
    const link = document.createElement("a");
    link.href = URL.createObjectURL(blob);
    link.download = `${selectedId}.${extension}`;
    link.click();
    URL.revokeObjectURL(link.href);
}

document.querySelector("#new-script").addEventListener("click", () => beginNew("script"));
document.querySelector("#new-style").addEventListener("click", () => beginNew("style"));
editor.addEventListener("input", () => {
    ++sourceGeneration;
    hidePreview();
    if (currentReview) {
        discardCurrentReview();
        setStatus("Draft changed. The previous review was discarded; review the new source before saving.");
    }
});
document.querySelector("#preview-source").addEventListener("click", checkMetadata);
document.querySelector("#stage-source").addEventListener("click", stageCurrentSource);
document.querySelector("#cancel-review").addEventListener("click", async () => {
    const reviewKey = currentReview?.reviewKey;
    hideReview();
    if (!reviewKey)
        return;
    try {
        await sendRequest("cancelCustomizationReview", { reviewKey }, "customizationMutationResult");
    } catch (error) {
        setStatus(error.message, true);
    }
});
document.querySelector("#confirm-save").addEventListener("click", confirmSave);
document.querySelector("#rollback-source").addEventListener("click", rollbackSelected);
document.querySelector("#remove-source").addEventListener("click", removeSelected);
document.querySelector("#enabled-toggle").addEventListener("change", saveEnablement);
document.querySelector("#export-source").addEventListener("click", exportSource);
document.querySelector("#previous-page").addEventListener("click", () => {
    pageOffset = Math.max(0, pageOffset - PAGE_SIZE);
    loadPage();
});
document.querySelector("#next-page").addEventListener("click", () => {
    if (!hasMore)
        return;
    pageOffset += PAGE_SIZE;
    loadPage();
});
document.querySelector("#import-source").addEventListener("click", () => document.querySelector("#source-file").click());
document.querySelector("#source-file").addEventListener("change", async event => {
    const file = event.target.files?.[0];
    event.target.value = "";
    if (!file)
        return;
    try {
        await readSelectedFile(file);
    } catch (error) {
        setStatus(error.message, true);
    }
});

document.addEventListener("WebUILoaded", () => loadPage(), { once: true });
