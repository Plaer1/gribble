const PAGE_SIZE = 100;
const MAX_SOURCE_BYTES = 2 * 1024 * 1024;
const MAX_IMPORT_FILE_BYTES = 13 * 1024 * 1024;
const MAX_REVIEW_CANCELLATIONS_PER_ACTION = 32;
const MAX_PENDING_CANDIDATE_REQUESTS = 32;
let pageOffset = 0;
let hasMore = false;
let selectedId = null;
let selectedRevision = 0;
let selectedIncarnation = "";
let selectedMutationGeneration = "";
let selectedHasLocalEdits = false;
let selectedOrder = 0;
let selectedEnabled = true;
let selectedName = "";
let selectedSiteDisabledHosts = [];
let siteOverrideMutationPending = false;
let currentKind = "script";
let currentReview = null;
let requestCounter = 0;
let pageGeneration = 0;
let selectionGeneration = 0;
let sourceGeneration = 0;
let stageRequestGeneration = 0;
let currentFilter = "all";
let editorBaselineSource = "";
let searchQuery = "";
let searchTimer = null;
let runtimeStatusGeneration = 0;
let matchPreviewGeneration = 0;
let matchPreviewSectionOffset = 0;
let lastListItems = [];
let libraryTestGeneration = 0;
let storedValuesOffset = 0;
let storedValuesHasMore = false;
let storedValuesGeneration = 0;
let storedValuesRevision = 0;
let pendingStoredValueDelete = null;
const retryableReviewCancellations = new Map();
const inFlightReviewCancellations = new Map();
const pendingCandidateRequests = new Map();
let nextCandidateRequestToken = 0;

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
            reject(new Error(uiText("The browser did not respond.")));
        }, 15000);
        const onMessage = event => {
            if (event.detail.name !== responseName || event.detail.data?.requestId !== id)
                return;
            clearTimeout(timeout);
            document.removeEventListener("WebUIMessage", onMessage);
            const result = event.detail.data;
            if (!result.success)
                reject(new Error(result.message || uiText("The operation failed.")));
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

async function refreshAfterStaleMutation(error, isCurrent = null) {
    const message = String(error?.message || error || "");
    if (!["changed since this page was loaded", "changed before the update could be staged", "changed before staging", "changed during review"].some(phrase => message.includes(phrase)))
        return false;
    const selection = selectionGeneration;
    await loadPage(selection);
    if (selection !== selectionGeneration || (isCurrent && !isCurrent()))
        return true;
    setStatus(uiText("This action was not applied because the saved item changed. The list was refreshed; select the item again before retrying."), true);
    return true;
}

async function refreshRuntimeStatus(userInitiated = false) {
    const generation = ++runtimeStatusGeneration;
    const currentPageGeneration = pageGeneration;
    const panel = document.querySelector("#runtime-issues");
    const issueList = document.querySelector("#runtime-issues-list");
    const refreshButton = document.querySelector("#refresh-runtime-status");
    const refreshStatus = document.querySelector("#runtime-refresh-status");
    if (userInitiated) {
        refreshButton.disabled = true;
        refreshStatus.textContent = uiText("Refreshing runtime status…");
        refreshStatus.dataset.error = "false";
    }
    try {
        const result = await sendRequest("getCustomizationRuntimeStatus", {}, "customizationRuntimeStatus");
        if (generation !== runtimeStatusGeneration || currentPageGeneration !== pageGeneration) {
            if (userInitiated)
                refreshStatus.textContent = uiText("A newer status request superseded this refresh. Try again.");
            return;
        }
        issueList.replaceChildren();
        for (const issue of result.scriptIssues || []) {
            appendTextItem(issueList, `${issue.installationId} (revision ${issue.revision}): ${issue.code}`);
        }
        for (const diagnostic of result.executionDiagnostics || []) {
            const identity = diagnostic.displayName || diagnostic.installationId;
            appendTextItem(issueList, uiText`${identity} (${diagnostic.installationId}, revision ${diagnostic.revision}, ${diagnostic.stage}): reported ${diagnostic.code}`);
        }
        panel.hidden = issueList.childElementCount === 0;
        document.querySelector("#runtime-issues-disclosure").hidden = issueList.childElementCount === 0;
        if (userInitiated)
            refreshStatus.textContent = uiText("Runtime status refreshed.");
    } catch {
        if (generation === runtimeStatusGeneration && userInitiated) {
            refreshStatus.textContent = uiText("Runtime status could not be refreshed. Previous results may be out of date.");
            refreshStatus.dataset.error = "true";
        } else if (generation === runtimeStatusGeneration) {
            panel.hidden = true;
            document.querySelector("#runtime-issues-disclosure").hidden = true;
        }
    } finally {
        if (userInitiated)
            refreshButton.disabled = false;
    }
}

function setKind(kind) {
    currentKind = kind;
    document.querySelector("#kind-label").textContent = kind === "style" ? uiText("User style") : uiText("Userscript");
}

function renderSiteDisabledHosts() {
    const list = document.querySelector("#site-override-list");
    const status = document.querySelector("#site-override-status");
    list.replaceChildren();
    for (const host of selectedSiteDisabledHosts) {
        const item = document.createElement("li");
        const label = document.createElement("span");
        label.textContent = host;
        const remove = document.createElement("button");
        remove.type = "button";
        remove.textContent = uiText("Allow this hostname");
        remove.disabled = siteOverrideMutationPending;
        remove.addEventListener("click", () => {
            void changeSiteDisabledHost(`https://${host}/`, false, remove);
        });
        item.append(label, document.createTextNode(" "), remove);
        list.append(item);
    }
    const add = document.querySelector("#add-site-override");
    add.disabled = siteOverrideMutationPending || !selectedId;
    status.textContent = selectedSiteDisabledHosts.length === 0
        ? uiText("No host exclusions are saved for this item.")
        : selectedSiteDisabledHosts.length === 1 ? uiText("1 exact hostname excluded.") : uiText`${selectedSiteDisabledHosts.length} exact hostnames excluded.`;
}

async function changeSiteDisabledHost(url, disabled, button) {
    if (!selectedId || siteOverrideMutationPending)
        return;
    const id = selectedId;
    const selection = selectionGeneration;
    siteOverrideMutationPending = true;
    button.disabled = true;
    renderSiteDisabledHosts();
    try {
        const result = await sendRequest("setCustomizationSiteDisabled", { id, url, disabled }, "customizationSiteOverrideChanged");
        if (selection !== selectionGeneration || selectedId !== id)
            return;
        selectedSiteDisabledHosts = result.disabledHosts;
        if (disabled)
            document.querySelector("#site-override-url").value = "";
        setStatus(result.message);
        renderSiteDisabledHosts();
        void loadPage(selection);
    } catch (error) {
        if (selection === selectionGeneration && selectedId === id)
            setStatus(error.message, true);
    } finally {
        siteOverrideMutationPending = false;
        if (selectedId)
            renderSiteDisabledHosts();
    }
}

function hideReview() {
    currentReview = null;
    reviewPanel.hidden = true;
    const sourceReview = document.querySelector("#update-source-review");
    sourceReview.hidden = true;
    sourceReview.open = false;
    document.querySelector("#update-active-source").textContent = "";
    document.querySelector("#update-candidate-source").textContent = "";
    const confirmButton = document.querySelector("#confirm-save");
    confirmButton.textContent = uiText("Save reviewed version");
    confirmButton.disabled = false;
    document.querySelector("#grant-options").replaceChildren();
    document.querySelector("#overwrite-local-edits").checked = false;
}

function decimalGenerationIsAtLeast(candidate, current) {
    if (typeof candidate !== "string" || !/^(0|[1-9][0-9]{0,19})$/.test(candidate))
        return false;
    if (typeof current !== "string" || !/^(0|[1-9][0-9]{0,19})$/.test(current))
        return true;
    return candidate.length > current.length || (candidate.length === current.length && candidate >= current);
}

function beginCandidateRequest() {
    if (pendingCandidateRequests.size >= MAX_PENDING_CANDIDATE_REQUESTS)
        throw new Error(uiText("Too many candidate requests are still resolving. Wait for them to finish before staging another source."));
    const token = ++nextCandidateRequestToken;
    let resolve;
    const completed = new Promise(done => { resolve = done; });
    pendingCandidateRequests.set(token, completed);
    let released = false;
    return {
        token,
        release() {
            if (released)
                return;
            released = true;
            pendingCandidateRequests.delete(token);
            resolve();
        },
    };
}

async function waitForCandidateRequests(exceptToken = null) {
    let passes = 0;
    while (true) {
        const pending = [...pendingCandidateRequests.entries()]
            .filter(([token]) => token !== exceptToken)
            .map(([, completed]) => completed);
        if (pending.length === 0)
            return;
        if (++passes > MAX_PENDING_CANDIDATE_REQUESTS)
            throw new Error(uiText("Candidate requests did not settle; staging is paused until they finish."));
        await Promise.all(pending);
    }
}

async function cancelReviewAndRefreshToken(review) {
    const selection = selectionGeneration;
    const source = sourceGeneration;
    const intent = stageRequestGeneration;
    const result = await sendRequest("cancelCustomizationReview", { reviewKey: review.reviewKey, id: review.id }, "customizationMutationResult");
    if (selection === selectionGeneration && selectedId === review.id
        && decimalGenerationIsAtLeast(result.mutationGeneration, selectedMutationGeneration)) {
        selectedRevision = result.activeRevision ?? selectedRevision;
        selectedIncarnation = result.installationIncarnation ?? selectedIncarnation;
        selectedMutationGeneration = result.mutationGeneration;
        // Refresh only the list/token closures. The source editor and draft remain
        // untouched while the cancelled candidate's generation is reconciled.
        if (source === sourceGeneration && intent === stageRequestGeneration)
            await loadPage(selection);
    }
    return result;
}

function cancelReviewWithRetry(review) {
    if (!review?.reviewKey)
        return Promise.resolve(null);
    retainReviewForRetry(review);
    const retainedReview = retryableReviewCancellations.get(review.reviewKey);
    const inFlight = inFlightReviewCancellations.get(review.reviewKey);
    if (inFlight)
        return inFlight;
    const selection = selectionGeneration;
    const source = sourceGeneration;
    const intent = stageRequestGeneration;
    const promise = cancelReviewAndRefreshToken(retainedReview)
        .then(result => {
            if (retryableReviewCancellations.get(review.reviewKey) === retainedReview)
                retryableReviewCancellations.delete(review.reviewKey);
            return result;
        }).catch(error => {
            if (selection === selectionGeneration && source === sourceGeneration && intent === stageRequestGeneration)
                setStatus(uiText`A prior review could not be cleaned up and will be retried before staging: ${error.message}`, true);
            throw error;
        }).finally(() => {
            inFlightReviewCancellations.delete(review.reviewKey);
        });
    inFlightReviewCancellations.set(review.reviewKey, promise);
    return promise;
}

function retainReviewForRetry(review) {
    if (review?.reviewKey && !retryableReviewCancellations.has(review.reviewKey))
        retryableReviewCancellations.set(review.reviewKey, review);
}

async function discardCurrentReview(exceptCandidateRequestToken = null) {
    if (currentReview?.reviewKey) {
        retainReviewForRetry(currentReview);
        hideReview();
    }
    await waitForCandidateRequests(exceptCandidateRequestToken);
    const reviews = new Map(retryableReviewCancellations);
    const reviewsToCancel = [...reviews.values()].slice(0, MAX_REVIEW_CANCELLATIONS_PER_ACTION);
    const failed = await Promise.all(reviewsToCancel.map(async review => {
        try {
            await cancelReviewWithRetry(review);
            return false;
        } catch {
            return true;
        }
    }));
    const remaining = retryableReviewCancellations.size;
    if (failed.some(Boolean) || remaining !== 0) {
        const detail = remaining > 0
            ? (remaining === 1 ? uiText("1 review cleanup remains") : uiText`${remaining} review cleanups remain`)
            : uiText("a review cleanup failed");
        throw new Error(uiText`${detail}. Retry cleanup before staging another candidate.`);
    }
}

function hidePreview() {
    previewPanel.hidden = true;
    document.querySelector("#preview-details").replaceChildren();
}

function configureMatchPreview(kind) {
    const isStyle = kind === "style";
    matchPreviewSectionOffset = 0;
    document.querySelector("#match-preview-sections").replaceChildren();
    document.querySelector("#match-preview-sections").hidden = true;
    document.querySelector("#match-preview-section-navigation").hidden = true;
    document.querySelector("#match-preview-heading").textContent = isStyle ? uiText("UserCSS section preview") : uiText("Userscript metadata match preview");
    document.querySelector("#match-preview-advisory").textContent = isStyle
        ? uiText("Advisory only: this checks saved @-moz-document section conditions for the URL you enter. It does not validate CSS resources or variables, predict stylesheet application, apply current site restrictions, or authenticate a destination.")
        : uiText("This advisory checks the saved metadata for this revision only. It does not predict execution, grants, current site restrictions, or an authenticated destination.");
    document.querySelector("#match-preview-frame-controls").hidden = isStyle;
    document.querySelector("#run-match-preview").textContent = isStyle ? uiText("Check UserCSS sections") : uiText("Check metadata match");
}

function appendTextItem(parent, text) {
    const item = document.createElement("li");
    item.textContent = text;
    parent.append(item);
}

function validateSourceSize(source) {
    if (new TextEncoder().encode(source).byteLength > MAX_SOURCE_BYTES)
        throw new Error(uiText("Source exceeds the 2 MiB limit."));
}

function updateLibraryControls() {
    const enabledFilter = document.querySelector("#enabled-filter").value;
    const scopeFilter = document.querySelector("#scope-filter").value;
    const sortOrder = document.querySelector("#sort-order").value;
    const canReorder = currentFilter !== "menu" && currentFilter !== "all" && searchQuery === ""
        && enabledFilter === "all" && scopeFilter === "all" && sortOrder === "execution";
    const notice = document.querySelector("#order-notice");
    notice.hidden = lastListItems.length === 0 || canReorder || currentFilter === "menu";
    if (currentFilter === "all") notice.hidden = true;
    document.querySelector(".library-order-heading").style.visibility = canReorder ? "visible" : "hidden";
    if (sortOrder !== "execution") {
        notice.textContent = uiText("Select Execution order to move items.");
    } else {
        notice.textContent = uiText("Clear search and status/site-scope filters to move items in execution order.");
    }
    return canReorder;
}

function updateSelectedRow() {
    for (const row of list.querySelectorAll(".list-row[data-installation-id]")) {
        const selected = row.dataset.installationId === selectedId && row.dataset.kind === currentKind;
        row.classList.toggle("selected", selected);
        if (selected)
            row.setAttribute("aria-current", "true");
        else
            row.removeAttribute("aria-current");
    }
}

function updateSourceLineNumbers() {
    let totalLines = 1;
    for (const character of editor.value) {
        if (character === "\n")
            totalLines++;
    }
    document.querySelector("#source-line-count").textContent = totalLines + (totalLines === 1 ? uiText(" line") : uiText(" lines"));
    const lineHeight = Number.parseFloat(getComputedStyle(editor).lineHeight) || 20;
    const firstVisible = Math.floor(editor.scrollTop / lineHeight) + 1;
    const visibleCount = Math.ceil(editor.clientHeight / lineHeight) + 2;
    const lastVisible = Math.min(totalLines, firstVisible + visibleCount - 1);
    document.querySelector("#source-line-numbers").textContent = Array.from(
        { length: lastVisible - firstVisible + 1 },
        (_, index) => String(firstVisible + index),
    ).join("\n");
    document.querySelector("#source-line-numbers").style.transform = "translateY(-" + (editor.scrollTop % lineHeight) + "px)";
}

function updateDraftIndicator() {
    const dirty = editor.value !== editorBaselineSource;
    const indicator = document.querySelector("#draft-indicator");
    indicator.textContent = dirty ? uiText("Unsaved draft") : selectedId === null ? uiText("New draft") : uiText("Saved source");
    indicator.dataset.dirty = dirty ? "true" : "false";
    updateSourceLineNumbers();
}

function showEditor() {
    document.querySelector("#editor-workspace").hidden = false;
    document.querySelector("#customization-main").classList.add("editor-open");
}

function hideEditor() {
    document.querySelector("#editor-workspace").hidden = true;
    document.querySelector("#customization-main").classList.remove("editor-open");
    document.querySelector("#list-heading").focus();
}

function setEditorTab(name) {
    for (const tab of document.querySelectorAll("[data-editor-tab]")) {
        const selected = tab.dataset.editorTab === name && !tab.disabled;
        tab.setAttribute("aria-selected", selected ? "true" : "false");
        tab.tabIndex = selected ? 0 : -1;
    }
    for (const pane of document.querySelectorAll("[data-editor-pane]"))
        pane.hidden = pane.dataset.editorPane !== name;
}

function configureEditorTabs(kind, isSaved) {
    const nav = document.querySelector("#editor-tabs");
    nav.hidden = !isSaved;
    for (const tab of nav.querySelectorAll("[data-editor-tab]")) {
        const itemOnly = ["settings", "applies", "versions"].includes(tab.dataset.editorTab);
        const styleOnly = tab.dataset.editorTab === "variables";
        const scriptOnly = tab.dataset.editorTab === "storage";
        tab.disabled = (!isSaved && (itemOnly || tab.dataset.editorTab !== "source"))
            || (styleOnly && kind !== "style") || (scriptOnly && kind !== "script");
    }
    document.querySelector("#editor-source-pane").hidden = false;
    document.querySelector("#selected-actions").hidden = !isSaved;
    setEditorTab("source");
}

function confirmDiscardDraft() {
    if (editor.value === editorBaselineSource && !currentReview)
        return true;
    return window.confirm(uiText("Discard the unsaved source draft or review and continue?"));
}

async function loadPage(statusSelectionGeneration = null) {
    if (currentFilter === "menu") return;
    const generation = ++pageGeneration;
    resetLibraryTest();
    lastListItems = [];
    document.querySelector("#library-test-form button").disabled = true;
    const requestedOffset = pageOffset;
    const requestedQuery = searchQuery;
    const requestedKind = currentFilter;
    const requestedEnabledFilter = document.querySelector("#enabled-filter").value;
    const requestedScopeFilter = document.querySelector("#scope-filter").value;
    const requestedSortOrder = document.querySelector("#sort-order").value;
    const requestCurrent = () => generation === pageGeneration && requestedOffset === pageOffset
        && requestedQuery === searchQuery && requestedKind === currentFilter
        && requestedEnabledFilter === document.querySelector("#enabled-filter").value
        && requestedScopeFilter === document.querySelector("#scope-filter").value
        && requestedSortOrder === document.querySelector("#sort-order").value;
    try {
        const request = { offset: requestedOffset, limit: PAGE_SIZE, query: requestedQuery, sortOrder: requestedSortOrder };
        if (requestedKind !== "all")
            request.kind = requestedKind;
        if (requestedEnabledFilter !== "all")
            request.enabled = requestedEnabledFilter === "enabled";
        if (requestedScopeFilter !== "all")
            request.hasSiteOverrides = requestedScopeFilter === "restricted";
        const result = await sendRequest("listCustomizations", request, "customizationsListed");
        const expectedKind = requestedKind === "all" ? "" : requestedKind;
        if (!requestCurrent() || result.query !== requestedQuery || result.kind !== expectedKind)
            return;
        hasMore = result.hasMore;
        if (status.textContent === uiText("Loading saved customizations…"))
            setStatus(uiText("Library loaded."));
        document.querySelector("#previous-page").disabled = pageOffset === 0;
        document.querySelector("#next-page").disabled = !hasMore;
        const rows = document.createDocumentFragment();
        lastListItems = result.items;
        document.querySelector("#library-test-form button").disabled = lastListItems.length === 0;
        const visibleItems = result.items;
        document.querySelector(".library-column-headings").hidden = visibleItems.length === 0;
        const hasAnyFilter = requestedQuery !== "" || requestedKind !== "all" || requestedEnabledFilter !== "all" || requestedScopeFilter !== "all";
        document.querySelector("#empty-library-note").hidden = !(requestedOffset === 0 && !hasAnyFilter && result.items.length === 0 && !result.hasMore);
        const firstShown = result.items.length ? requestedOffset + 1 : 0;
        const lastShown = requestedOffset + result.items.length;
        document.querySelector("#library-summary").textContent = result.items.length
            ? uiText`Showing ${firstShown}–${lastShown}`
            : hasAnyFilter ? uiText("No saved items match the current search and filters.") : uiText("0 saved items.");
        const canReorder = updateLibraryControls();
        if (visibleItems.length === 0) {
            list.replaceChildren();
            // The summary handles filtered no-results; the visible empty-library note gives the unfiltered next step.
            void refreshRuntimeStatus();
            return;
        }
        for (const item of visibleItems) {
            const row = document.createElement("li");
            row.className = "list-row";
            row.dataset.installationId = item.id;
            row.dataset.kind = item.kind;
            if (selectedId === item.id && currentKind === item.kind) {
                row.classList.add("selected");
                row.setAttribute("aria-current", "true");
            }
            const select = document.createElement("button");
            select.className = "item-select";
            select.type = "button";
            const itemHeading = document.createElement("span");
            itemHeading.className = "item-heading";
            const site = result.siteFavicons?.items?.[item.id];
            const siteFavicon = site && result.siteFavicons.icons[site];
            if (typeof siteFavicon === "string") {
                const icon = document.createElement("img");
                icon.className = "library-site-favicon";
                icon.alt = "";
                icon.title = site;
                icon.src = `data:image/png;base64,${siteFavicon}`;
                itemHeading.append(icon);
            }
            const itemTitle = document.createElement("span");
            itemTitle.className = "item-title";
            itemTitle.textContent = item.name;
            const kindLabel = document.createElement("span");
            kindLabel.className = "library-kind";
            kindLabel.textContent = item.kind === "style" ? "CSS" : "JS";
            itemHeading.append(kindLabel, itemTitle);
            const itemMeta = document.createElement("span");
            itemMeta.className = "item-meta";
            itemMeta.textContent = `${item.kind === "style" ? uiText("UserCSS") : uiText("Userscript")} · ${item.version || uiText("no version")}`;
            select.append(itemHeading, itemMeta);
            select.setAttribute("aria-label", uiText`Edit ${item.name}, ${item.kind}${typeof siteFavicon === "string" ? `, site ${site}` : ""}`);
            select.addEventListener("click", async () => {
                if (!confirmDiscardDraft())
                    return;
                await loadItem(item, item.kind);
            });
            const statusText = document.createElement("span");
            statusText.className = "execution-status";
            statusText.textContent = item.executionStatus || (item.enabled ? uiText("Enabled") : uiText("Disabled"));
            const enabledLabel = document.createElement("label");
            enabledLabel.className = "list-enabled";
            const enabled = document.createElement("input");
            enabled.type = "checkbox";
            enabled.checked = item.enabled;
            enabled.setAttribute("aria-label", uiText`Enable ${item.name}`);
            enabled.addEventListener("change", async () => {
                const requestedEnabled = enabled.checked;
                enabled.disabled = true;
                try {
                    const mutation = await sendRequest("setCustomizationEnabled", {
                        id: item.id,
                        activeRevision: item.activeRevision,
                        installationIncarnation: item.installationIncarnation,
                        mutationGeneration: item.mutationGeneration,
                        enabled: requestedEnabled,
                    }, "customizationMutationResult");
                    if (selectedId === item.id) {
                        selectedEnabled = requestedEnabled;
                        selectedMutationGeneration = mutation.mutationGeneration;
                        document.querySelector("#enabled-toggle").checked = requestedEnabled;
                        if (currentReview?.id === item.id)
                            hideReview();
                    }
                    setStatus(typeof mutation.message === "string" && mutation.message
                        ? mutation.message
                        : requestedEnabled ? uiText`Enablement saved: ${item.name} enabled.` : uiText`Enablement saved: ${item.name} disabled; running instances were stopped.`);
                    void loadPage();
                } catch (error) {
                    enabled.checked = !requestedEnabled;
                    if (await refreshAfterStaleMutation(error))
                        return;
                    setStatus(error.message, true);
                } finally {
                    enabled.disabled = false;
                }
            });
            enabledLabel.append(enabled, document.createTextNode(uiText("Enabled")));
            const orderControls = document.createElement("span");
            orderControls.className = "order-controls";
            const moveItem = async (direction, button) => {
                const initiatingPageGeneration = pageGeneration;
                const initiatingQuery = searchQuery;
                const initiatingKind = currentFilter;
                const initiatingOffset = pageOffset;
                const initiatingSelectionGeneration = selectionGeneration;
                const listRequestIsCurrent = () => initiatingPageGeneration === pageGeneration
                    && initiatingQuery === searchQuery
                    && initiatingKind === currentFilter
                    && initiatingOffset === pageOffset;
                const selectedAtMove = selectedId;
                const selectionIsCurrent = () => initiatingSelectionGeneration === selectionGeneration && selectedAtMove === selectedId;
                button.disabled = true;
                try {
                    const result = await sendRequest("moveCustomization", {
                        id: item.id,
                        activeRevision: item.activeRevision,
                        order: item.order,
                        orderGeneration: item.orderGeneration,
                        direction,
                    }, "customizationMutationResult");
                    if (!result.moved) {
                        if (listRequestIsCurrent() && selectionIsCurrent())
                            setStatus(result.message);
                        return;
                    }

                    const initiatingViewIsCurrent = listRequestIsCurrent();
                    if (initiatingViewIsCurrent)
                        pageOffset = initiatingQuery ? 0 : Math.floor(result.globalIndex / PAGE_SIZE) * PAGE_SIZE;

                    if (initiatingViewIsCurrent && selectionIsCurrent() && selectedAtMove !== null) {
                        const selected = await sendRequest("getCustomization", { id: selectedAtMove }, "customizationLoaded");
                        if (listRequestIsCurrent() && selectionIsCurrent())
                            selectedOrder = selected.order;
                    }
                    if (listRequestIsCurrent() && selectionIsCurrent())
                        setStatus(result.message);
                    // Refresh even if the initiating view became stale: a newer page may
                    // have loaded just before this move committed.
                    await loadPage(initiatingSelectionGeneration);
                } catch (error) {
                    if (listRequestIsCurrent() && selectionIsCurrent()) {
                        setStatus(error.message, true);
                        await loadPage(initiatingSelectionGeneration);
                    }
                } finally {
                    button.disabled = false;
                }
            };
            if (requestedKind !== "all") {
                for (const [direction, label] of [["up", uiText("Move earlier")], ["down", uiText("Move later")]]) {
                    const button = document.createElement("button");
                    button.type = "button";
                    button.className = "order-button";
                    button.textContent = direction === "up" ? "↑" : "↓";
                    button.setAttribute("aria-label", `${label}: ${item.name}`);
                    button.title = uiText`${label} within ${item.kind}s`;
                    button.addEventListener("click", () => moveItem(direction, button));
                    orderControls.append(button);
                }
            }
            const scopeLabel = document.createElement("span");
            scopeLabel.className = "scope-status";
            scopeLabel.dataset.siteScope = uiText("Site scope: ");
            scopeLabel.textContent = typeof item.hasSiteOverrides !== "boolean" ? uiText("Scope status unavailable")
                : item.hasSiteOverrides ? uiText("Has host exclusions") : uiText("No host exclusions");
            orderControls.hidden = !canReorder;
            row.append(select, statusText, scopeLabel, orderControls, enabledLabel);
            rows.append(row);
        }
        list.replaceChildren(rows);
        void refreshRuntimeStatus();
    } catch (error) {
        if (requestCurrent() && (statusSelectionGeneration === null || statusSelectionGeneration === selectionGeneration))
            setStatus(error.message, true);
    }
}

async function loadItem(item, expectedKind = null) {
    const intent = ++stageRequestGeneration;
    const generation = ++selectionGeneration;
    ++matchPreviewGeneration;
    document.querySelector("#match-preview").hidden = true;
    document.querySelector("#match-preview-result").textContent = "";
    try {
        // Clear previously revealed data synchronously on selection change, before awaiting review
        // cleanup or starting the asynchronous item read. A different selection must never leave
        // the prior item's value visible while any of those operations are pending.
        document.querySelector("#stored-values-panel").hidden = true;
        resetStoredValues();
        await discardCurrentReview();
        if (intent !== stageRequestGeneration || generation !== selectionGeneration)
            return;
        const result = await sendRequest("getCustomization", { id: item.id }, "customizationLoaded");
        if (intent !== stageRequestGeneration || generation !== selectionGeneration)
            return;
        if (expectedKind && result.kind !== expectedKind)
            throw new Error(uiText("The requested customization does not have the selected kind."));
        selectedId = result.id;
        selectedName = result.name;
        selectedRevision = result.revision;
        selectedIncarnation = result.installationIncarnation;
        selectedMutationGeneration = result.mutationGeneration;
        selectedHasLocalEdits = result.hasLocalEdits;
        selectedOrder = result.order;
        selectedEnabled = result.enabled;
        selectedSiteDisabledHosts = result.disabledHosts || [];
        setKind(result.kind);
        updateSelectedRow();
        document.querySelector("#match-preview").hidden = result.kind !== "script" && result.kind !== "style";
        document.querySelector("#recompile-less").hidden = result.kind !== "style" || !/@preprocessor\s+(?:less|stylus)\b/i.test(result.source);
        if (result.kind === "script" || result.kind === "style")
            configureMatchPreview(result.kind);
        document.querySelector("#editor-context").textContent = uiText`Editing ${result.name} at revision ${result.revision}. Changes are staged for review.`;
        editor.value = result.source;
        editorBaselineSource = result.source;
        ++sourceGeneration;
        showEditor();
        configureEditorTabs(result.kind, true);
        updateDraftIndicator();
        selectedActions.hidden = false;
        const storedValuesPanel = document.querySelector("#stored-values-panel");
        storedValuesPanel.hidden = result.kind !== "script";
        document.querySelector("#enabled-toggle").checked = result.enabled;
        renderSiteDisabledHosts();
        document.querySelector("#export-source").disabled = false;
        hideReview();
        hidePreview();
        if (result.kind === "style")
            loadVariables(result.id);
        else
            document.querySelector("#variables-panel").hidden = true;
        setStatus(uiText`Loaded ${result.name}. ${result.executionStatus || ""}`);
    } catch (error) {
        if (intent === stageRequestGeneration && generation === selectionGeneration)
            setStatus(error.message, true);
    }
}

function beginNew(kind, existingIntent = null, exceptCandidateRequestToken = null) {
    const intent = existingIntent === null ? ++stageRequestGeneration : existingIntent;
    if (intent !== stageRequestGeneration)
        return Promise.resolve(false);
    const cancellation = discardCurrentReview(exceptCandidateRequestToken);
    ++selectionGeneration;
    ++matchPreviewGeneration;
    document.querySelector("#match-preview").hidden = true;
    document.querySelector("#match-preview-result").textContent = "";
    ++sourceGeneration;
    selectedId = null;
    updateSelectedRow();
    selectedName = "";
    selectedRevision = 0;
    selectedIncarnation = "";
    selectedMutationGeneration = "";
    selectedHasLocalEdits = false;
    selectedOrder = 0;
    selectedEnabled = true;
    selectedSiteDisabledHosts = [];
    renderSiteDisabledHosts();
    setKind(kind);
    showEditor();
    configureEditorTabs(kind, false);
    document.querySelector("#editor-context").textContent = uiText("New source is parsed for metadata only and will be saved only after review.");
    editor.value = kind === "style"
        ? "/* ==UserStyle==\n@name        New user style\n@namespace   local\n@version     1.0.0\n==/UserStyle== */\n\n"
        : "// ==UserScript==\n// @name        New userscript\n// @namespace   local\n// @version     1.0.0\n// @grant       none\n// ==/UserScript==\n\n";
    editorBaselineSource = editor.value;
    updateDraftIndicator();
    selectedActions.hidden = true;
    document.querySelector("#stored-values-panel").hidden = true;
    resetStoredValues();
    document.querySelector("#variables-panel").hidden = true;
    document.querySelector("#export-source").disabled = true;
    hideReview();
    hidePreview();
    editor.focus();
    return cancellation.then(() => intent === stageRequestGeneration).catch(error => {
        if (intent === stageRequestGeneration)
            setStatus(uiText`Previous review cleanup failed and will be retried before another candidate is staged: ${error.message}`, true);
        throw error;
    });
}

function previewSavedMatch(item, url, isSubframe = false, sectionOffset = 0) {
    const { id, activeRevision, installationIncarnation } = item;
    const request = { id, activeRevision, installationIncarnation, url };
    if (item.kind === "style")
        return sendRequest("previewCustomizationUserStyleSections", { ...request, sectionOffset }, "customizationUserStyleSectionPreview");
    return sendRequest("previewCustomizationMatch", { ...request, isSubframe }, "customizationMatchPreview");
}

const libraryTest = document.querySelector("#library-test");
const libraryTestForm = document.querySelector("#library-test-form");
const libraryTestURL = document.querySelector("#library-test-url");
const libraryTestStatus = document.querySelector("#library-test-status");

function resetLibraryTest() {
    ++libraryTestGeneration;
    libraryTestStatus.textContent = "";
    for (const result of list.querySelectorAll(".library-test-result")) result.remove();
    libraryTestForm.querySelector("button").disabled = lastListItems.length === 0;
}

libraryTestURL.addEventListener("input", resetLibraryTest);
libraryTest.addEventListener("toggle", () => {
    if (!libraryTest.open) resetLibraryTest();
});
libraryTestForm.addEventListener("submit", async event => {
    event.preventDefault();
    resetLibraryTest();
    const generation = libraryTestGeneration;
    const url = libraryTestURL.value.trim();
    if (new TextEncoder().encode(url).length > 8192) {
        libraryTestStatus.textContent = uiText("Enter a URL of at most 8192 bytes.");
        return;
    }
    const items = lastListItems;
    const rows = Array.from(list.children);
    const button = libraryTestForm.querySelector("button");
    button.disabled = true;
    libraryTestStatus.textContent = uiText("Checking listed items…");
    let matches = 0;
    let errors = 0;
    for (const [index, item] of items.entries()) {
        if (generation !== libraryTestGeneration) return;
        const badge = document.createElement("span");
        badge.className = "library-test-result";
        try {
            const result = await previewSavedMatch(item, url);
            if (generation !== libraryTestGeneration) return;
            if (result.id !== item.id || result.installationIncarnation !== item.installationIncarnation || result.activeRevision !== item.activeRevision)
                throw new Error(uiText("Item changed. Refresh the library."));
            const matched = item.kind === "style" ? result.matchingRanges > 0 : result.matches;
            badge.textContent = matched ? uiText("URL rules match") : uiText("No URL rule match");
            if (matched) {
                matches++;
                if (!item.enabled)
                    badge.textContent += uiText(" · disabled");
                else if (item.hasSiteOverrides)
                    badge.textContent += uiText(" · check host exclusions");
                badge.classList.add("matches");
            }
        } catch (error) {
            if (generation !== libraryTestGeneration) return;
            errors++;
            badge.textContent = uiText("Check failed");
            badge.title = error.message;
        }
        rows[index].querySelector(".item-select").append(badge);
    }
    button.disabled = items.length === 0;
    libraryTestStatus.textContent = uiText`${matches} of ${items.length} listed items match${errors ? uiText` · ${errors} failed to check` : ""}.`;
});

async function runMatchPreview() {
    const output = document.querySelector("#match-preview-result");
    const url = document.querySelector("#match-preview-url").value;
    const isSubframe = document.querySelector("#match-preview-frame").value === "subframe";
    const kind = currentKind;
    const isStyle = kind === "style";
    const requestedSectionOffset = isStyle ? matchPreviewSectionOffset : 0;
    if (!selectedId || (kind !== "script" && !isStyle)) {
        output.textContent = uiText("Select a saved userscript or user style first.");
        output.dataset.error = "true";
        return;
    }
    const generation = ++matchPreviewGeneration;
    const selection = selectionGeneration;
    const id = selectedId;
    const revision = selectedRevision;
    output.textContent = uiText("Checking saved metadata…");
    output.dataset.error = "false";
    const sectionDetails = document.querySelector("#match-preview-sections");
    const sectionNavigation = document.querySelector("#match-preview-section-navigation");
    if (isStyle) {
        sectionDetails.replaceChildren();
        sectionDetails.hidden = true;
        sectionNavigation.hidden = true;
    }
    try {
        const result = await previewSavedMatch({
            id, kind, installationIncarnation: selectedIncarnation, activeRevision: revision,
        }, url, isSubframe, requestedSectionOffset);
        if (generation !== matchPreviewGeneration || selection !== selectionGeneration
            || selectedId !== id || selectedRevision !== revision
            || currentKind !== kind
            || selectedIncarnation !== result.installationIncarnation
            || result.id !== id || result.activeRevision !== revision
            || (isStyle ? result.url !== url || Number(result.sectionOffset) !== requestedSectionOffset : result.isSubframe !== isSubframe))
            return;
        if (isStyle) {
            const matching = Number(result.matchingRanges);
            const total = Number(result.totalRanges);
            if (!Number.isSafeInteger(matching) || !Number.isSafeInteger(total) || matching < 0 || matching > total) {
                output.textContent = uiText("UserCSS preview returned invalid range counts.");
                output.dataset.error = "true";
                return;
            }
            if (!Array.isArray(result.sections) || result.sections.length > 50
                || typeof result.hasMoreSections !== "boolean") {
                output.textContent = uiText("UserCSS preview returned invalid section details.");
                output.dataset.error = "true";
                return;
            }
            const sectionList = document.querySelector("#match-preview-sections");
            sectionList.replaceChildren();
            for (const section of result.sections) {
                if (!Number.isSafeInteger(section.index) || section.index < 1
                    || !Number.isSafeInteger(section.startLine) || section.startLine < 1
                    || !Number.isSafeInteger(section.endLine) || section.endLine < section.startLine
                    || typeof section.matches !== "boolean"
                    || typeof section.scope !== "string" || section.scope.length > 1024) {
                    output.textContent = uiText("UserCSS preview returned invalid section details.");
                    output.dataset.error = "true";
                    return;
                }
                appendTextItem(sectionList,
                    uiText`Section ${section.index} · lines ${section.startLine}–${section.endLine} · ${section.scope} · ${section.matches ? uiText("selected") : uiText("not selected")}`);
            }
            sectionList.hidden = result.sections.length === 0;
            const navigation = document.querySelector("#match-preview-section-navigation");
            navigation.hidden = total <= 50;
            document.querySelector("#match-preview-previous-section-page").disabled = requestedSectionOffset === 0;
            document.querySelector("#match-preview-next-section-page").disabled = !result.hasMoreSections;
            output.textContent = total === 0
                ? uiText("No CSS ranges were found in this saved style.")
                : uiText`${matching} of ${total} CSS ranges are selected for this URL; global ranges are included.`;
        } else {
            output.textContent = result.matches
                ? uiText("Saved metadata matches this URL and frame type.")
                : uiText("Saved metadata does not match this URL and frame type.");
        }
    } catch (error) {
        if (generation !== matchPreviewGeneration || selection !== selectionGeneration || selectedId !== id || selectedRevision !== revision || currentKind !== kind)
            return;
        sectionDetails.replaceChildren();
        sectionDetails.hidden = true;
        sectionNavigation.hidden = true;
        output.textContent = error.message || uiText("Match preview failed.");
        output.dataset.error = "true";
    }
}

function resetStoredValues() {
    ++storedValuesGeneration;
    storedValuesOffset = 0;
    storedValuesHasMore = false;
    storedValuesRevision = 0;
    pendingStoredValueDelete = null;
    document.querySelector("#stored-value-keys").replaceChildren();
    document.querySelector("#stored-value-reveal").hidden = true;
    document.querySelector("#stored-value-content").textContent = "";
    delete document.querySelector("#stored-value-label").dataset.key;
    document.querySelector("#stored-value-label").textContent = "";
    document.querySelector("#stored-value-delete-confirm").hidden = true;
    document.querySelector("#stored-value-delete-label").textContent = "";
    document.querySelector("#previous-value-page").disabled = true;
    document.querySelector("#next-value-page").disabled = true;
}

async function loadStoredValueKeys() {
    const keyList = document.querySelector("#stored-value-keys");
    if (!selectedId || currentKind !== "script")
        return;
    const id = selectedId;
    const selection = selectionGeneration;
    const generation = ++storedValuesGeneration;
    const offset = storedValuesOffset;
    pendingStoredValueDelete = null;
    document.querySelector("#stored-value-delete-confirm").hidden = true;
    document.querySelector("#stored-value-reveal").hidden = true;
    document.querySelector("#stored-value-content").textContent = "";
    keyList.replaceChildren();
    try {
        const result = await sendRequest("listCustomizationValueKeys", { id, offset, limit: 10 }, "customizationValueKeysListed");
        if (generation !== storedValuesGeneration || selection !== selectionGeneration || id !== selectedId)
            return;
        storedValuesRevision = result.revision;
        storedValuesHasMore = result.hasMore;
        for (const key of result.keys || []) {
            const row = document.createElement("li");
            const label = document.createElement("span");
            label.textContent = key;
            const reveal = document.createElement("button");
            reveal.type = "button";
            reveal.textContent = uiText("Reveal value");
            reveal.setAttribute("aria-label", uiText`Reveal stored value for ${key}`);
            reveal.addEventListener("click", () => revealStoredValue(id, key, selection));
            const remove = document.createElement("button");
            remove.type = "button";
            remove.textContent = uiText("Delete");
            remove.setAttribute("aria-label", uiText`Delete stored value for ${key}`);
            remove.addEventListener("click", () => requestStoredValueDeletion(id, key, storedValuesRevision, selection));
            row.append(label, " ", reveal, " ", remove);
            keyList.append(row);
        }
        document.querySelector("#previous-value-page").disabled = offset === 0;
        document.querySelector("#next-value-page").disabled = !storedValuesHasMore;
        return (result.keys || []).length;
    } catch (error) {
        if (generation === storedValuesGeneration && selection === selectionGeneration)
            setStatus(error.message, true);
        return null;
    }
}

function requestStoredValueDeletion(id, key, revision, selection) {
    if (!selectedId || id !== selectedId || selection !== selectionGeneration || revision !== storedValuesRevision)
        return;
    pendingStoredValueDelete = { id, key, revision, selection };
    document.querySelector("#stored-value-delete-label").textContent = uiText`Delete the stored value for key “${key}”?`;
    document.querySelector("#stored-value-delete-confirm").hidden = false;
    document.querySelector("#confirm-delete-stored-value").focus();
}

async function confirmStoredValueDeletion() {
    const pending = pendingStoredValueDelete;
    if (!pending || pending.selection !== selectionGeneration || pending.id !== selectedId)
        return;
    const generation = ++storedValuesGeneration;
    const confirm = document.querySelector("#confirm-delete-stored-value");
    const cancel = document.querySelector("#cancel-delete-stored-value");
    confirm.disabled = true;
    cancel.disabled = true;
    try {
        await sendRequest("deleteCustomizationValue", {
            id: pending.id,
            key: pending.key,
            revision: pending.revision,
        }, "customizationValueDeleted");
        if (generation !== storedValuesGeneration || pending.selection !== selectionGeneration || pending.id !== selectedId)
            return;
        pendingStoredValueDelete = null;
        document.querySelector("#stored-value-delete-confirm").hidden = true;
        document.querySelector("#stored-value-delete-label").textContent = "";
        if (document.querySelector("#stored-value-label").dataset.key === pending.key) {
            document.querySelector("#stored-value-reveal").hidden = true;
            document.querySelector("#stored-value-content").textContent = "";
            delete document.querySelector("#stored-value-label").dataset.key;
            document.querySelector("#stored-value-label").textContent = "";
        }
        setStatus(uiText("Stored value deleted."));
        const remaining = await loadStoredValueKeys();
        if (remaining === 0 && storedValuesOffset > 0) {
            storedValuesOffset = Math.max(0, storedValuesOffset - 10);
            await loadStoredValueKeys();
        }
    } catch (error) {
        if (generation === storedValuesGeneration && pending.selection === selectionGeneration)
            setStatus(error.message, true);
    } finally {
        confirm.disabled = false;
        cancel.disabled = false;
    }
}

async function revealStoredValue(id, key, selection) {
    const generation = ++storedValuesGeneration;
    document.querySelector("#stored-value-reveal").hidden = true;
    document.querySelector("#stored-value-content").textContent = "";
    try {
        const result = await sendRequest("revealCustomizationValue", { id, key }, "customizationValueRevealed");
        if (generation !== storedValuesGeneration || selection !== selectionGeneration || id !== selectedId)
            return;
        document.querySelector("#stored-value-label").dataset.key = result.key;
        document.querySelector("#stored-value-label").textContent = uiText`Value for ${result.key} (revision ${result.revision})`;
        let displayValue = result.value;
        try {
            const decoded = JSON.parse(result.value);
            // GM values are stored as JSON. Show strings without their storage quotes and
            // other values as compact JSON; malformed legacy records remain visible verbatim.
            displayValue = typeof decoded === "string" ? decoded : JSON.stringify(decoded);
        } catch {
            // Preserve a legacy opaque record as text rather than hiding or interpreting it.
        }
        // textContent keeps HTML-like or script-like stored data inert.
        document.querySelector("#stored-value-content").textContent = displayValue;
        document.querySelector("#stored-value-reveal").hidden = false;
    } catch (error) {
        if (generation === storedValuesGeneration && selection === selectionGeneration)
            setStatus(error.message, true);
    }
}

function renderPreview(preview) {
    previewPanel.hidden = false;
    document.querySelector("#preview-summary").textContent = `${preview.name || uiText("Unnamed")} · ${preview.kind} · ${preview.version || uiText("no version")}${preview.valid ? uiText(" · metadata valid") : uiText(" · metadata needs attention")}`;
    const details = document.querySelector("#preview-details");
    details.replaceChildren();
    for (const grant of preview.requestedGrants || [])
        appendTextItem(details, uiText`Requests metadata grant: ${grant}`);
    for (const dependency of preview.dependencies || [])
        appendTextItem(details, uiText`Dependency (@require): ${dependency}`);
    const resources = Array.isArray(preview.resources) ? preview.resources.slice(0, 100) : [];
    for (const resource of resources) {
        if (!resource || typeof resource.name !== "string" || typeof resource.url !== "string"
            || !Number.isSafeInteger(resource.line) || resource.line < 1)
            continue;
        appendTextItem(details, uiText`Resource (@resource) ${resource.name} · line ${resource.line}: ${resource.url}`);
    }
    const totalResources = Number(preview.resourceCount);
    if (Number.isSafeInteger(totalResources) && totalResources > resources.length)
        appendTextItem(details, uiText`Showing the first ${resources.length} of ${totalResources} @resource declarations.`);
    for (const unknown of preview.unknownMetadata || [])
        appendTextItem(details, uiText`Unrecognized metadata retained: ${unknown}`);
    for (const variable of preview.variables || [])
        appendTextItem(details, uiText`Style variable: ${variable}`);
    for (const diagnostic of preview.diagnostics || [])
        appendTextItem(details, uiText`${diagnostic.severity} at line ${diagnostic.line}: ${diagnostic.message}`);
    appendTextItem(details, preview.executionStatus);
}

async function checkMetadata() {
    const generation = sourceGeneration;
    const selection = selectionGeneration;
    const intent = stageRequestGeneration;
    const source = editor.value;
    const kind = currentKind;
    try {
        validateSourceSize(source);
        const result = await sendRequest("previewCustomizationSource", { kind, source }, "customizationPreviewed");
        if (generation !== sourceGeneration || selection !== selectionGeneration || intent !== stageRequestGeneration || source !== editor.value)
            return;
        renderPreview(result);
        setStatus(result.valid ? uiText("Metadata checked. Source was not executed.") : uiText("Metadata check found issues; source was not executed."), !result.valid);
    } catch (error) {
        if (generation === sourceGeneration && selection === selectionGeneration && intent === stageRequestGeneration)
            setStatus(error.message, true);
    }
}

function renderReview(review) {
    currentReview = review;
    reviewPanel.hidden = false;
    const sourceReview = document.querySelector("#update-source-review");
    const activeSource = document.querySelector("#update-active-source");
    const candidateSource = document.querySelector("#update-candidate-source");
    if (typeof review.activeSource === "string" && review.activeSource.length <= MAX_SOURCE_BYTES
        && typeof review.candidateSource === "string" && review.candidateSource.length <= MAX_SOURCE_BYTES) {
        activeSource.textContent = review.activeSource;
        candidateSource.textContent = review.candidateSource;
        sourceReview.hidden = false;
        sourceReview.open = false;
    } else {
        activeSource.textContent = "";
        candidateSource.textContent = "";
        sourceReview.hidden = true;
        sourceReview.open = false;
    }
    document.querySelector("#confirm-save").textContent = uiText("Save reviewed version");
    let summary = uiText`Candidate revision ${review.candidateRevision} for ${review.name || review.id}.`;
    if (review.note)
        summary += ` ${review.note}.`;
    if (review.dependencyError)
        summary += ` ${review.dependencyError}`;
    else {
        const downloaded = Number.isSafeInteger(review.dependenciesFetched) ? review.dependenciesFetched : 0;
        const reused = Number.isSafeInteger(review.dependenciesReused) ? review.dependenciesReused : 0;
        if (downloaded > 0)
            summary += uiText` Downloaded ${downloaded} ${downloaded === 1 ? uiText("dependency") : uiText("dependencies")}.`;
        if (reused > 0)
            summary += uiText` Reused ${reused} cached ${reused === 1 ? uiText("dependency") : uiText("dependencies")} without refreshing them.`;
    }
    document.querySelector("#review-summary").textContent = summary;
    const options = document.querySelector("#grant-options");
    options.replaceChildren();
    for (const grant of review.addedGrants) {
        const label = document.createElement("label");
        label.className = "check-row";
        const checkbox = document.createElement("input");
        checkbox.type = "checkbox";
        checkbox.value = grant;
        checkbox.setAttribute("aria-label", uiText`Acknowledge requested metadata grant ${grant}`);
        const text = document.createElement("span");
        text.textContent = uiText`Acknowledge new metadata request: ${grant}`;
        label.append(checkbox, text);
        options.append(label);
    }
    document.querySelector("#overwrite-row").hidden = !review.overwritesLocalEdits;
    document.querySelector("#confirm-save").disabled = !review.valid;
    renderPreview(review);
}

async function stageCurrentSource() {
    const requestGeneration = ++stageRequestGeneration;
    const generation = sourceGeneration;
    const selection = selectionGeneration;
    const source = editor.value;
    const kind = currentKind;
    const id = selectedId;
    const localEdit = id !== null;
    const order = selectedOrder;
    const enabled = selectedEnabled;
    let candidateRequest = null;
    try {
        await discardCurrentReview();
        if (requestGeneration !== stageRequestGeneration || generation !== sourceGeneration || selection !== selectionGeneration || source !== editor.value)
            return;
        validateSourceSize(source);
        candidateRequest = beginCandidateRequest();
        const result = await sendRequest("stageCustomization", {
            kind,
            id,
            source,
            localEdit,
            order,
            enabled,
            ...(id !== null ? {
                activeRevision: selectedRevision,
                installationIncarnation: selectedIncarnation,
                mutationGeneration: selectedMutationGeneration,
            } : {}),
        }, "customizationStaged");
        if (requestGeneration !== stageRequestGeneration || generation !== sourceGeneration || selection !== selectionGeneration || source !== editor.value) {
            await cancelReviewWithRetry(result).catch(() => {});
            return;
        }
        renderReview(result);
        if (id !== null && result.mutationGeneration) {
            selectedMutationGeneration = result.mutationGeneration;
            await loadPage();
            if (requestGeneration !== stageRequestGeneration || generation !== sourceGeneration || selection !== selectionGeneration)
                return;
        }
        setStatus(uiText("Candidate staged. Review metadata and requested grants before saving."));
    } catch (error) {
        if (requestGeneration === stageRequestGeneration && generation === sourceGeneration && selection === selectionGeneration) {
            if (await refreshAfterStaleMutation(error, () => requestGeneration === stageRequestGeneration
                && generation === sourceGeneration && selection === selectionGeneration && source === editor.value))
                return;
            setStatus(error.message, true);
        }
    } finally {
        candidateRequest?.release();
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
    confirmButton.textContent = uiText("Saving…");
    setStatus(uiText("Saving reviewed version to storage…"));
    let candidateRequest = null;
    try {
        candidateRequest = beginCandidateRequest();
        const mutation = await sendRequest("promoteCustomization", {
            reviewKey: submittedReview.reviewKey,
            acknowledgeAddedGrants: acknowledgements,
            overwriteLocalEdits,
        }, "customizationMutationResult");
        retryableReviewCancellations.delete(submittedReview.reviewKey);
        candidateRequest.release();
        candidateRequest = null;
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
            editorBaselineSource = editor.value;
            updateDraftIndicator();
            const matchingButton = [...document.querySelectorAll("#customization-list .list-row")]
                .find(row => row.dataset.installationId === submittedReview.id)?.querySelector(".item-select");
            if (matchingButton)
                matchingButton.click();
            setStatus(typeof mutation.message === "string" && mutation.message
                ? mutation.message
                : uiText("Saved. Matching open UserCSS pages update automatically; new documents use the saved snapshot."));
        }
    } catch (error) {
        if (currentReview === submittedReview)
            setStatus(error.message, true);
    } finally {
        candidateRequest?.release();
        if (currentReview === submittedReview)
            confirmButton.disabled = !submittedReview.valid;
        if (currentReview === submittedReview)
            confirmButton.textContent = uiText("Save reviewed version");
    }
}

async function readSelectedFile(file, intent) {
    const startingSelectionGeneration = selectionGeneration;
    const startingSourceGeneration = sourceGeneration;
    if (file.size > MAX_IMPORT_FILE_BYTES)
        throw new Error(uiText("Selected import file exceeds the 13 MiB limit."));
    const lowerName = file.name.toLowerCase();
    if (lowerName.endsWith(".zip") || lowerName.endsWith(".json")) {
        const bytes = new Uint8Array(await file.arrayBuffer());
        if (intent !== stageRequestGeneration || startingSelectionGeneration !== selectionGeneration || startingSourceGeneration !== sourceGeneration)
            return;
        const adapter = await import("resource://ladybird/about-pages/customization-import.js");
        const adapted = await adapter.parseCustomizationImport(file.name, bytes);
        if (intent !== stageRequestGeneration || startingSelectionGeneration !== selectionGeneration || startingSourceGeneration !== sourceGeneration)
            return;
        if (adapted) {
            await importBackup(adapted.records, [], intent, adapted.warnings || [], adapted.format || "external");
            return;
        }
    }
    const text = await file.text();
    if (intent !== stageRequestGeneration || startingSelectionGeneration !== selectionGeneration || startingSourceGeneration !== sourceGeneration)
        return;
    if (file.name.toLowerCase().endsWith(".json")) {
        const record = JSON.parse(text);
        if (record && typeof record === "object" && Object.prototype.hasOwnProperty.call(record, "format")) {
            if (record.format !== "ladybird-customizations")
                throw new Error(uiText("Unsupported customization backup format."));
            if (record.version !== 1)
                throw new Error(uiText`Unsupported customization backup version: ${String(record.version)}.`);
            if (!Array.isArray(record.customizations))
                throw new Error(uiText("Customization backup needs a customizations array."));
            const unknownTopLevelFields = Object.keys(record).filter(key => !["format", "version", "customizations"].includes(key));
            await importBackup(record.customizations, unknownTopLevelFields, intent);
            return;
        }
        if (record && typeof record === "object" && Object.prototype.hasOwnProperty.call(record, "version"))
            throw new Error(uiText`Unsupported structured import version: ${String(record.version)}.`);
        const imported = record.installation || record;
        if (typeof imported.source !== "string")
            throw new Error(uiText("Structured import needs a source string."));
        validateSourceSize(imported.source);
        if (imported.kind !== "script" && imported.kind !== "style")
            throw new Error(uiText("Structured import kind must be script or style."));
        const began = await beginNew(imported.kind, intent);
        if (!began || intent !== stageRequestGeneration)
            return;
        editor.value = imported.source;
        editorBaselineSource = editor.value;
        updateDraftIndicator();
        ++sourceGeneration;
        selectedOrder = Number.isSafeInteger(imported.order) ? imported.order : 0;
        selectedEnabled = typeof imported.enabled === "boolean" ? imported.enabled : true;
        const generation = sourceGeneration;
        const selection = selectionGeneration;
        const reviewRequestGeneration = ++stageRequestGeneration;
        const candidateRequest = beginCandidateRequest();
        try {
            const result = await sendRequest("stageCustomizationImport", { record: imported }, "customizationStaged");
            if (reviewRequestGeneration !== stageRequestGeneration || generation !== sourceGeneration || selection !== selectionGeneration) {
                await cancelReviewWithRetry(result).catch(() => {});
                return;
            }
            renderReview(result);
            const unknownFields = listIgnoredBackupFields([], [imported]);
            if (unknownFields)
                setStatus(uiText`Review the imported source. ${unknownFields}`);
        } finally {
            candidateRequest.release();
        }
        return;
    }
    validateSourceSize(text);
    const kind = file.name.toLowerCase().endsWith(".user.css") || file.name.toLowerCase().endsWith(".css") ? "style" : "script";
    const began = await beginNew(kind, intent);
    if (!began || intent !== stageRequestGeneration)
        return;
    editor.value = text;
    editorBaselineSource = editor.value;
    updateDraftIndicator();
    ++sourceGeneration;
    await stageCurrentSource();
}

async function rollbackSelected() {
    if (!selectedId || !window.confirm(uiText("Restore the previous saved source revision?")))
        return;
    const id = selectedId;
    const generation = selectionGeneration;
    try {
        const mutation = await sendRequest("rollbackCustomization", {
            id,
            activeRevision: selectedRevision,
            installationIncarnation: selectedIncarnation,
            mutationGeneration: selectedMutationGeneration,
        }, "customizationMutationResult");
        await loadPage();
        if (generation === selectionGeneration && selectedId === id) {
            const row = [...document.querySelectorAll("#customization-list .list-row")].find(item => item.dataset.installationId === id);
            row?.querySelector(".item-select")?.click();
            setStatus(typeof mutation.message === "string" && mutation.message
                ? mutation.message
                : uiText("Previous source revision restored. Matching open UserCSS pages update automatically."));
        }
    } catch (error) {
        if (generation === selectionGeneration && selectedId === id) {
            if (await refreshAfterStaleMutation(error))
                return;
            setStatus(error.message, true);
        }
    }
}

async function recompileSelectedStyle() {
    if (!selectedId || currentKind !== "style")
        return;
    const id = selectedId;
    const revision = selectedRevision;
    const incarnation = selectedIncarnation;
    const mutationGeneration = selectedMutationGeneration;
    const selection = selectionGeneration;
    const button = document.querySelector("#recompile-less");
    button.disabled = true;
    try {
        const mutation = await sendRequest("recompileCustomizationStyle", {
            id,
            installationIncarnation: incarnation,
            expectedRevision: revision,
            expectedMutationGeneration: mutationGeneration,
        }, "customizationMutationResult");
        if (selection === selectionGeneration && selectedId === id && selectedRevision === revision)
            setStatus(typeof mutation.message === "string" && mutation.message
                ? mutation.message
                : uiText("Compiled output was refreshed for this saved revision. Matching open pages update automatically."));
    } catch (error) {
        if (selection === selectionGeneration && selectedId === id && selectedRevision === revision)
            setStatus(error.message, true);
    } finally {
        if (selection === selectionGeneration && selectedId === id)
            button.disabled = false;
    }
}

async function removeSelected() {
    if (!selectedId)
        return;
    const id = selectedId;
    const name = selectedName;
    const generation = selectionGeneration;
    const confirmation = window.prompt(uiText`Type the saved item name exactly to remove it: ${name}`);
    if (confirmation === null)
        return;
    try {
        const mutation = await sendRequest("removeCustomization", {
            id,
            confirmName: confirmation,
            activeRevision: selectedRevision,
            installationIncarnation: selectedIncarnation,
            mutationGeneration: selectedMutationGeneration,
        }, "customizationMutationResult");
        const stillSelected = generation === selectionGeneration && selectedId === id;
        if (stillSelected)
            await beginNew("script");
        await loadPage();
        if (stillSelected)
            setStatus(typeof mutation.message === "string" && mutation.message
                ? mutation.message
                : uiText("Customization removed. Matching open pages update automatically."));
    } catch (error) {
        if (generation === selectionGeneration && selectedId === id) {
            if (await refreshAfterStaleMutation(error))
                return;
            setStatus(error.message, true);
        }
    }
}

async function saveEnablement() {
    if (!selectedId)
        return;
    const id = selectedId;
    const generation = selectionGeneration;
    const enabled = document.querySelector("#enabled-toggle").checked;
    try {
        const mutation = await sendRequest("setCustomizationEnabled", {
            id,
            activeRevision: selectedRevision,
            installationIncarnation: selectedIncarnation,
            mutationGeneration: selectedMutationGeneration,
            enabled,
        }, "customizationMutationResult");
        if (selectedId === id) {
            selectedEnabled = enabled;
            selectedMutationGeneration = mutation.mutationGeneration;
            if (currentReview?.id === id)
                hideReview();
        }
        if (generation === selectionGeneration && selectedId === id)
            setStatus(typeof mutation.message === "string" && mutation.message
                ? mutation.message
                : enabled ? uiText("Enablement saved: enabled.") : uiText("Enablement saved: disabled; running instances were stopped."));
        await loadPage();
    } catch (error) {
        if (generation === selectionGeneration && selectedId === id) {
            if (await refreshAfterStaleMutation(error))
                return;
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

function listIgnoredBackupFields(unknownTopLevelFields, records) {
    const labels = [];
    const append = (prefix, key) => {
        const safeKey = /^[A-Za-z0-9_-]{1,64}$/.test(key) ? key : uiText("[nonstandard field]");
        if (labels.length < 12)
            labels.push(`${prefix}${safeKey}`);
    };
    for (const key of unknownTopLevelFields)
        append("backup.", key);
    const knownRecordFields = ["id", "kind", "name", "enabled", "order", "source", "values", "variables", "importWarnings"];
    let unknownCount = unknownTopLevelFields.length;
    records.forEach((record, index) => {
        if (!record || typeof record !== "object" || Array.isArray(record))
            return;
        const unknown = Object.keys(record).filter(key => !knownRecordFields.includes(key));
        unknownCount += unknown.length;
        unknown.forEach(key => append(`record ${index + 1}.`, key));
    });
    if (!unknownCount)
        return "";
    const remainder = unknownCount > labels.length ? uiText`; ${unknownCount - labels.length} more omitted` : "";
    return uiText`Unrecognized backup fields will be ignored: ${labels.join(", ")}${remainder}.`;
}

async function importBackup(records, unknownTopLevelFields = [], intent, formatWarnings = [], formatName = "backup") {
    if (records.length > 50)
        throw new Error(uiText("A backup import is limited to 50 customizations at a time."));
    if (records.some(record => !record || typeof record !== "object" || Array.isArray(record)))
        throw new Error(uiText("Every backup customization must be a record object."));
    const explicitIds = new Set();
    for (const record of records) {
        if ((record.kind !== "script" && record.kind !== "style") || typeof record.source !== "string")
            throw new Error(uiText("Backup records need a kind and source."));
        validateSourceSize(record.source);
        if (typeof record.id === "string" && record.id.length > 0) {
            if (explicitIds.has(record.id))
                throw new Error(uiText("Backup contains duplicate customization IDs; no items were staged."));
            explicitIds.add(record.id);
        }
    }
    const backupValuesByRecord = new Map();
    const styleVariablesByRecord = new Map();
    const backupValueKeyLimit = 1024;
    const backupValueLimit = 1024 * 1024;
    const backupValueCountLimit = 10_000;
    const backupValueTotalLimit = 16 * 1024 * 1024;
    const promotionPayloadLimit = 12 * 1024 * 1024;
    let totalBackupValueBytes = 0;
    const utf8 = new TextEncoder();
    for (const record of records) {
        if (!Object.prototype.hasOwnProperty.call(record, "values"))
            continue;
        if (record.kind !== "script" || !record.values || typeof record.values !== "object" || Array.isArray(record.values))
            throw new Error(uiText("Stored values can only be restored from a userscript values object."));
        const entries = Object.entries(record.values);
        if (entries.length > backupValueCountLimit)
            throw new Error(uiText("Backup stored-value count exceeds the supported per-script limit."));
        let valueBytes = 0;
        for (const [key, serialized] of entries) {
            const keyBytes = utf8.encode(key).byteLength;
            if (!key || keyBytes > backupValueKeyLimit || typeof serialized !== "string")
                throw new Error(uiText("Backup contains an invalid or oversized stored value."));
            const serializedBytes = utf8.encode(serialized).byteLength;
            if (serializedBytes > backupValueLimit)
                throw new Error(uiText("Backup contains an invalid or oversized stored value."));
            try {
                JSON.parse(serialized);
            } catch {
                throw new Error(uiText("Backup contains a stored value that is not valid serialized data."));
            }
            valueBytes += keyBytes + serializedBytes;
            if (!Number.isSafeInteger(valueBytes) || valueBytes > backupValueTotalLimit)
                throw new Error(uiText("Backup stored values exceed the per-script storage limit."));
        }
        totalBackupValueBytes += valueBytes;
        if (!Number.isSafeInteger(totalBackupValueBytes) || totalBackupValueBytes > backupValueTotalLimit)
            throw new Error(uiText("Backup stored values exceed the supported total import limit."));
        const nestedPayloadBytes = utf8.encode(JSON.stringify({ restoreValues: record.values })).byteLength;
        if (nestedPayloadBytes > promotionPayloadLimit)
            throw new Error(uiText("A script's stored values would exceed the safe promotion message limit."));
        backupValuesByRecord.set(record, record.values);
    }
    const importUtf8 = new TextEncoder();
    for (const record of records) {
        if (!Object.prototype.hasOwnProperty.call(record, "variables"))
            continue;
        if (record.kind !== "style" || typeof record.variables !== "string")
            throw new Error(uiText("Style variable backups must be serialized objects attached to user styles."));
        if (importUtf8.encode(record.variables).byteLength > 128 * 1024)
            throw new Error(uiText("Style variable backup exceeds the supported size limit."));
        let values;
        try {
            values = JSON.parse(record.variables);
        } catch {
            throw new Error(uiText("Style variable backup is not valid JSON."));
        }
        if (!values || typeof values !== "object" || Array.isArray(values))
            throw new Error(uiText("Style variable backup must be a JSON object."));
        await sendRequest("validateCustomizationStyleVariableImport", { source: record.source, values }, "customizationStyleVariablesValidated");
        if (intent !== stageRequestGeneration)
            return;
        styleVariablesByRecord.set(record, values);
    }
    const backupContainsStoredValues = records.some(record => record && typeof record === "object"
        && Object.prototype.hasOwnProperty.call(record, "values"));
    const ignoredFieldsNotice = listIgnoredBackupFields(unknownTopLevelFields, records);
    const staged = [];
    let candidateRequest = null;
    let promotedCount = 0;
    let restoredValuesCount = 0;
    let restoredStyleVariablesCount = 0;
    try {
        await discardCurrentReview();
        if (intent !== stageRequestGeneration)
            return;
        candidateRequest = beginCandidateRequest();
        for (const record of records) {
            if (intent !== stageRequestGeneration)
                break;
            const review = await sendRequest("stageCustomizationImport", { record: { kind: record.kind, source: record.source, id: record.id, order: record.order, enabled: record.enabled } }, "customizationStaged");
            staged.push({ record, review });
            retainReviewForRetry(review);
            if (intent !== stageRequestGeneration)
                break;
            if (!review.valid)
                throw new Error(uiText`${review.name || record.name || uiText("A record")} cannot be imported: ${review.dependencyError || uiText("metadata needs attention")}`);
        }
    } catch (error) {
        await Promise.all(staged.map(({ review }) => cancelReviewWithRetry(review).catch(() => {})));
        candidateRequest?.release();
        throw error;
    }
    if (intent !== stageRequestGeneration) {
        await Promise.all(staged.map(({ review }) => cancelReviewWithRetry(review).catch(() => {})));
        candidateRequest.release();
        return;
    }
    const lines = staged.map(({ record, review }) => `• ${review.name} (${review.kind})${review.addedGrants.length ? uiText` — grants: ${review.addedGrants.join(", ")}` : ""}${review.overwritesLocalEdits ? uiText(" — replaces local edits") : ""}${record.importWarnings?.length ? ` — ${record.importWarnings.join(" ")}` : ""}`);
    const valuesNotice = backupContainsStoredValues
        ? uiText("\n\nThis backup includes userscript stored values. You will be asked separately for each script whether to replace that script's complete current value set.")
        : "";
    const styleVariablesNotice = styleVariablesByRecord.size
        ? uiText("\n\nStyle variable data was validated before staging. Each style's source and variable overrides commit together; required preprocessor output is compiled before that commit.")
        : "";
    const duplicateMembersNotice = uiText("\n\nRepeated raw member names in JSON objects are interpreted by JSON parsing with the last member value taking effect.");
    const partialPromotionNotice = staged.length > 1
        ? uiText("\n\nPromotions happen one at a time. If a later item fails, earlier items remain installed.")
        : "";
    const ignoredFieldsText = ignoredFieldsNotice ? `\n\n${ignoredFieldsNotice}` : "";
    const formatWarningsText = formatWarnings.length ? uiText`\n\n${formatName} import notes:\n${formatWarnings.map(warning => `• ${String(warning).slice(0, 500)}`).join("\n")}` : "";
    if (!window.confirm(uiText`Import ${staged.length} customizations?\n${lines.join("\n")}${valuesNotice}${styleVariablesNotice}${duplicateMembersNotice}${formatWarningsText}${ignoredFieldsText}${partialPromotionNotice}`)) {
        await Promise.all(staged.map(({ review }) => cancelReviewWithRetry(review).catch(() => {})));
        if (intent === stageRequestGeneration)
            setStatus(uiText("Backup import cancelled."));
        candidateRequest.release();
        return;
    }
    for (let index = 0; index < staged.length; ++index) {
        const { record, review } = staged[index];
        if (intent !== stageRequestGeneration) {
            await Promise.all(staged.slice(index).map(({ review: pendingReview }) => cancelReviewWithRetry(pendingReview).catch(() => {})));
            candidateRequest.release();
            return;
        }
        try {
            const promotion = { reviewKey: review.reviewKey, acknowledgeAddedGrants: review.addedGrants, overwriteLocalEdits: review.overwritesLocalEdits };
            const storedValues = backupValuesByRecord.get(record);
            if (storedValues && window.confirm(uiText`Restore stored values for ${review.name || record.name || uiText("this userscript")}? This atomically replaces every current stored value for this script. Choose Cancel to keep its current values.`))
                promotion.restoreValues = storedValues;
            const styleVariableValues = styleVariablesByRecord.get(record);
            const restoreStyleVariables = styleVariableValues && record.kind === "style";
            if (restoreStyleVariables)
                promotion.restoreStyleVariables = styleVariableValues;
            if (intent !== stageRequestGeneration) {
                await Promise.all(staged.slice(index).map(({ review: pendingReview }) => cancelReviewWithRetry(pendingReview).catch(() => {})));
                candidateRequest.release();
                return;
            }
            await sendRequest("promoteCustomization", promotion, "customizationMutationResult");
            ++promotedCount;
            if (Object.prototype.hasOwnProperty.call(promotion, "restoreValues"))
                ++restoredValuesCount;
            retryableReviewCancellations.delete(review.reviewKey);
            if (restoreStyleVariables)
                ++restoredStyleVariablesCount;
        } catch (error) {
            await Promise.all(staged.slice(index).map(({ review: pendingReview }) => cancelReviewWithRetry(pendingReview).catch(() => {})));
            candidateRequest.release();
            const progress = promotedCount === 1
                ? uiText("Import stopped after 1 confirmed promotion.")
                : uiText`Import stopped after ${promotedCount} confirmed promotions.`;
            throw new Error(uiText`${progress} Earlier completed items remain installed; the current item may have been saved if its reply was interrupted. ${error.message}`);
        }
    }
    candidateRequest.release();
    if (intent !== stageRequestGeneration)
        return;
    pageOffset = 0;
    await loadPage();
    const valuesStatus = !backupContainsStoredValues ? ""
        : restoredValuesCount === 1 ? uiText(" Stored values were restored for 1 script; other scripts kept their existing values.")
        : uiText` Stored values were restored for ${restoredValuesCount} scripts; other scripts kept their existing values.`;
    const stylesStatus = !styleVariablesByRecord.size ? ""
        : restoredStyleVariablesCount === 1 ? uiText(" Style variable overrides were saved with the source for 1 style.")
        : uiText` Style variable overrides were saved with the source for ${restoredStyleVariablesCount} styles.`;
    setStatus(uiText`Imported ${staged.length} customizations from ${formatName}.${valuesStatus}${stylesStatus}`);
}

async function exportBackup() {
    try {
        const includeValues = window.confirm(uiText("Include userscript stored values (GM_setValue data) in the backup?"));
        const result = await sendRequest("exportCustomizationBackup", { includeValues }, "customizationBackupExported");
        const blob = new Blob([JSON.stringify(result.backup)], { type: "application/json" });
        if (blob.size > MAX_IMPORT_FILE_BYTES)
            throw new Error(uiText("The backup would exceed the 13 MiB import limit, so no file was downloaded."));
        const link = document.createElement("a");
        link.href = URL.createObjectURL(blob);
        link.download = "ladybird-customizations.json";
        link.click();
        URL.revokeObjectURL(link.href);
        setStatus(uiText`Exported ${result.backup.customizations.length} customizations.`);
    } catch (error) {
        setStatus(error.message, true);
    }
}

async function installFromUrl(url) {
    const requestGeneration = ++stageRequestGeneration;
    const selection = selectionGeneration;
    let candidateRequest = null;
    let stagedReview = null;
    try {
        await discardCurrentReview();
        if (requestGeneration !== stageRequestGeneration || selection !== selectionGeneration)
            return;
        setStatus(uiText`Downloading ${url} for review…`);
        candidateRequest = beginCandidateRequest();
        const result = stagedReview = await sendRequest("installCustomizationFromUrl", { url }, "customizationStaged");
        if (requestGeneration !== stageRequestGeneration || selection !== selectionGeneration) {
            await cancelReviewWithRetry(result).catch(() => {});
            stagedReview = null;
            return;
        }
        const beginReview = beginNew(result.kind, requestGeneration, candidateRequest.token);
        // beginNew intentionally advances the selection generation while clearing the prior editor state.
        // From this point on, correlate the candidate against the new selection, not the one captured before
        // the install request began.
        const reviewSelection = selectionGeneration;
        const began = await beginReview;
        if (!began || requestGeneration !== stageRequestGeneration || reviewSelection !== selectionGeneration) {
            await cancelReviewWithRetry(result).catch(() => {});
            stagedReview = null;
            return;
        }
        if (typeof result.source === "string") {
            editor.value = result.source;
            editorBaselineSource = editor.value;
            updateDraftIndicator();
        }
        document.querySelector("#editor-context").textContent = uiText`Reviewing ${result.name} downloaded from ${url}. Nothing runs until you save.`;
        renderReview(result);
        stagedReview = null;
        setStatus(result.valid ? uiText("Review the requested grants and dependencies, then save to install.") : (result.dependencyError || uiText("This customization cannot be installed.")), !result.valid);
    } catch (error) {
        if (stagedReview?.reviewKey) {
            await cancelReviewWithRetry(stagedReview).catch(() => {});
            stagedReview = null;
        }
        if (requestGeneration === stageRequestGeneration)
            setStatus(error.message, true);
    } finally {
        candidateRequest?.release();
    }
}

async function checkUpdate() {
    if (!selectedId)
        return;
    const intent = ++stageRequestGeneration;
    const selection = selectionGeneration;
    const source = sourceGeneration;
    const id = selectedId;
    const isCurrentRequest = () => intent === stageRequestGeneration
        && selection === selectionGeneration
        && source === sourceGeneration
        && selectedId === id;
    let candidateRequest = null;
    let stagedReview = null;
    setStatus(uiText("Checking for updates…"));
    try {
        await discardCurrentReview();
        if (!isCurrentRequest())
            return;
        candidateRequest = beginCandidateRequest();
        const result = await sendRequest("checkCustomizationUpdate", { id }, "customizationUpdateChecked");
        stagedReview = result.staged || null;
        if (!isCurrentRequest()) {
            if (result.staged?.reviewKey)
                await cancelReviewWithRetry(result.staged).catch(() => {});
            stagedReview = null;
            return;
        }
        if (!result.hasUpdate) {
            setStatus(uiText`No update: installed ${result.installedVersion || "?"}, available ${result.remoteVersion}.`);
            return;
        }
        renderReview(result.staged);
        stagedReview = null;
        if (!result.staged.valid || result.staged.dependencyError) {
            setStatus(result.staged.dependencyError || uiText("The updated script dependencies are not ready; the current version remains active."), true);
            return;
        }
        setStatus(uiText`Update ${result.installedVersion} → ${result.remoteVersion} staged. Review and save to apply; the current version keeps running until then.`);
    } catch (error) {
        if (stagedReview?.reviewKey)
            await cancelReviewWithRetry(stagedReview).catch(() => {});
        if (isCurrentRequest())
            setStatus(error.message, true);
    } finally {
        candidateRequest?.release();
    }
}

async function loadVariables(id) {
    const panel = document.querySelector("#variables-panel");
    const form = document.querySelector("#variables-form");
    try {
        const result = await sendRequest("getCustomizationStyleVariables", { id }, "customizationStyleVariables");
        if (selectedId !== id)
            return;
        form.replaceChildren();
        for (const variable of result.variables) {
            const row = document.createElement("label");
            row.className = "variable-row";
            const label = document.createElement("span");
            label.textContent = variable.label || variable.name;
            let input;
            let optionWarning = null;
            if (variable.type === "select" || variable.type === "image") {
                input = document.createElement("select");
                const options = Array.isArray(variable.options) ? variable.options : [];
                for (const option of options) {
                    const element = document.createElement("option");
                    element.value = option.name;
                    element.textContent = option.label || option.name;
                    input.append(element);
                }
                const currentChoiceExists = options.some(option => option.name === variable.value);
                const defaultOption = options.find(option => option.name === variable.defaultValue);
                const hasStaleChoice = !currentChoiceExists;
                input.value = hasStaleChoice && defaultOption ? defaultOption.name : variable.value;
                if (hasStaleChoice)
                    optionWarning = defaultOption
                        ? uiText("Saved choice is no longer available. Showing the current default; save variable values to replace it.")
                        : uiText("Saved choice is no longer available, and this variable has no available default option.");
            } else if (variable.type === "checkbox") {
                input = document.createElement("input");
                input.type = "checkbox";
                input.checked = variable.value === "1";
            } else {
                input = document.createElement("input");
                input.type = variable.type === "color" ? "color" : (variable.type === "number" || variable.type === "range") ? variable.type : "text";
                if (variable.min !== undefined)
                    input.min = variable.min;
                if (variable.max !== undefined)
                    input.max = variable.max;
                if (variable.step !== undefined)
                    input.step = variable.step;
                input.value = variable.value;
            }
            input.dataset.variableName = variable.name;
            input.dataset.variableType = variable.type;
            row.append(label, input);
            if (optionWarning) {
                const warning = document.createElement("span");
                warning.className = "variable-warning";
                warning.setAttribute("role", "status");
                warning.textContent = optionWarning;
                row.append(warning);
            }
            if (variable.unit) {
                const unit = document.createElement("span");
                unit.textContent = variable.unit;
                row.append(unit);
            }
            form.append(row);
        }
        for (const issue of result.styleIssues || [])
            appendTextItem(form, uiText`Not applied: ${issue}`);
        panel.hidden = result.variables.length === 0 && (result.styleIssues || []).length === 0;
    } catch (error) {
        panel.hidden = true;
        setStatus(error.message, true);
    }
}

async function saveVariables() {
    if (!selectedId)
        return;
    const values = {};
    for (const input of document.querySelectorAll("#variables-form [data-variable-name]")) {
        const type = input.dataset.variableType;
        values[input.dataset.variableName] = type === "checkbox" ? (input.checked ? "1" : "0") : String(input.value);
    }
    try {
        const result = await sendRequest("setCustomizationStyleVariables", {
            id: selectedId,
            installationIncarnation: selectedIncarnation,
            expectedRevision: selectedRevision,
            expectedMutationGeneration: selectedMutationGeneration,
            values,
        }, "customizationMutationResult");
        setStatus(typeof result.message === "string" && result.message
            ? result.message
            : uiText("Variable values saved. Approved metadata variables apply to matching open pages automatically. Unresolved or page-defined var() values and blocked resource values are not applied."));
    } catch (error) {
        setStatus(error.message, true);
    }
}

async function loadMenuCommands() {
    const menuList = document.querySelector("#menu-list");
    try {
        const result = await sendRequest("listCustomizationMenuCommands", {}, "customizationMenuCommands");
        menuList.replaceChildren();
        if (result.commands.length === 0) {
            appendTextItem(menuList, uiText("No running script has registered a menu command."));
            return;
        }
        for (const command of result.commands) {
            const row = document.createElement("li");
            row.className = "list-row menu-row";
            const button = document.createElement("button");
            button.type = "button";
            button.className = "menu-command";
            button.dataset.commandId = command.commandId;
            button.textContent = command.name;
            button.addEventListener("click", async () => {
                try {
                    await sendRequest("invokeCustomizationMenuCommand", { token: command.token, commandId: command.commandId }, "customizationMutationResult");
                    setStatus(uiText`Ran “${command.name}” in ${command.pageTitle || command.pageUrl}.`);
                } catch (error) {
                    setStatus(error.message, true);
                    loadMenuCommands();
                }
            });
            const context = document.createElement("span");
            context.className = "execution-status";
            context.textContent = `${command.scriptName} · ${command.pageTitle || command.pageUrl}`;
            row.append(button, context);
            menuList.append(row);
        }
    } catch (error) {
        setStatus(error.message, true);
    }
}

function selectTab(filter) {
    currentFilter = filter;
    for (const tab of document.querySelectorAll(".tabs [role=tab]")) {
        const selected = tab.dataset.filter === filter;
        tab.setAttribute("aria-selected", selected ? "true" : "false");
        tab.tabIndex = selected ? 0 : -1;
    }
    const showMenu = filter === "menu";
    document.querySelector("#menu-panel").hidden = !showMenu;
    list.hidden = showMenu;
    libraryTest.hidden = showMenu;
    if (showMenu) {
        resetLibraryTest();
        document.querySelector(".library-column-headings").hidden = true;
    }
    document.querySelector("#library-filter-controls").hidden = showMenu;
    document.querySelector("#library-summary").hidden = showMenu;
    document.querySelector("#empty-library-note").hidden = true;
    document.querySelector("#previous-page").hidden = showMenu;
    document.querySelector("#next-page").hidden = showMenu;
    updateLibraryControls();
    pageOffset = 0;
    if (showMenu)
        loadMenuCommands();
    else
        loadPage();
}

for (const tab of document.querySelectorAll(".tabs [role=tab]")) {
    tab.tabIndex = tab.dataset.filter === currentFilter ? 0 : -1;
    tab.addEventListener("click", () => selectTab(tab.dataset.filter));
    tab.addEventListener("keydown", event => {
        const tabs = [...document.querySelectorAll(".tabs [role=tab]")];
        const index = tabs.indexOf(tab);
        const next = event.key === "ArrowRight" ? (index + 1) % tabs.length
            : event.key === "ArrowLeft" ? (index + tabs.length - 1) % tabs.length
                : event.key === "Home" ? 0 : event.key === "End" ? tabs.length - 1 : -1;
        if (next < 0)
            return;
        event.preventDefault();
        tabs[next].focus();
        tabs[next].click();
    });
}
document.querySelector("#refresh-menu").addEventListener("click", loadMenuCommands);
document.querySelector("#customization-search").addEventListener("input", event => {
    const value = event.target.value;
    // JS strings are UTF-16; the native API applies the authoritative UTF-8 byte cap.
    // Do not let a stale in-flight page repaint while the debounce is pending.
    ++pageGeneration;
    resetLibraryTest();
    lastListItems = [];
    libraryTestForm.querySelector("button").disabled = true;
    if (searchTimer !== null)
        clearTimeout(searchTimer);
    pageOffset = 0;
    searchQuery = value;
    updateLibraryControls();
    if (new TextEncoder().encode(value).byteLength > 128) {
        setStatus(uiText("Search text is limited to 128 UTF-8 bytes."), true);
        list.replaceChildren();
        appendTextItem(list, uiText("Shorten the search to continue."));
        return;
    }
    searchTimer = setTimeout(() => {
        searchTimer = null;
        loadPage();
    }, 180);
});
document.querySelector("#install-url-form").addEventListener("submit", async event => {
    event.preventDefault();
    if (!confirmDiscardDraft())
        return;
    const url = document.querySelector("#install-url").value.trim();
    if (url)
        installFromUrl(url);
});
document.querySelector("#export-backup").addEventListener("click", exportBackup);
document.querySelector("#refresh-runtime-status").addEventListener("click", () => { void refreshRuntimeStatus(true); });
document.querySelector("#check-update").addEventListener("click", checkUpdate);
document.querySelector("#save-variables").addEventListener("click", saveVariables);
document.querySelector("#load-stored-value-keys").addEventListener("click", loadStoredValueKeys);
document.querySelector("#confirm-delete-stored-value").addEventListener("click", confirmStoredValueDeletion);
document.querySelector("#cancel-delete-stored-value").addEventListener("click", () => {
    pendingStoredValueDelete = null;
    document.querySelector("#stored-value-delete-confirm").hidden = true;
    document.querySelector("#stored-value-delete-label").textContent = "";
});
document.querySelector("#previous-value-page").addEventListener("click", () => {
    storedValuesOffset = Math.max(0, storedValuesOffset - 10);
    loadStoredValueKeys();
});
document.querySelector("#next-value-page").addEventListener("click", () => {
    if (!storedValuesHasMore)
        return;
    storedValuesOffset += 10;
    loadStoredValueKeys();
});
document.querySelector("#new-script").addEventListener("click", async () => {
    if (confirmDiscardDraft())
        void beginNew("script").catch(() => {});
});
document.querySelector("#new-style").addEventListener("click", async () => {
    if (confirmDiscardDraft())
        void beginNew("style").catch(() => {});
});
document.querySelector("#back-to-library").addEventListener("click", hideEditor);
for (const tab of document.querySelectorAll("[data-editor-tab]")) {
    tab.addEventListener("click", () => setEditorTab(tab.dataset.editorTab));
    tab.addEventListener("keydown", event => {
        const tabs = [...document.querySelectorAll("[data-editor-tab]:not(:disabled)")];
        const index = tabs.indexOf(tab);
        const next = event.key === "ArrowRight" ? (index + 1) % tabs.length
            : event.key === "ArrowLeft" ? (index + tabs.length - 1) % tabs.length
                : event.key === "Home" ? 0 : event.key === "End" ? tabs.length - 1 : -1;
        if (next < 0)
            return;
        event.preventDefault();
        tabs[next].focus();
        tabs[next].click();
    });
}
for (const filter of [document.querySelector("#enabled-filter"), document.querySelector("#scope-filter"), document.querySelector("#sort-order")])
    filter.addEventListener("change", () => { pageOffset = 0; updateLibraryControls(); void loadPage(); });
window.addEventListener("beforeunload", event => {
    if (editor.value === editorBaselineSource && !currentReview)
        return;
    event.preventDefault();
    event.returnValue = "";
});

document.querySelector("#source-find-toggle").addEventListener("click", () => {
    const panel = document.querySelector("#source-find");
    panel.hidden = !panel.hidden;
    document.querySelector("#source-find-toggle").setAttribute("aria-expanded", panel.hidden ? "false" : "true");
    if (!panel.hidden)
        document.querySelector("#source-find-query").focus();
});
document.querySelector("#source-find-close").addEventListener("click", () => {
    document.querySelector("#source-find").hidden = true;
    document.querySelector("#source-find-toggle").setAttribute("aria-expanded", "false");
    document.querySelector("#source-find-toggle").focus();
});
function findInSource(direction) {
    const query = document.querySelector("#source-find-query").value;
    const output = document.querySelector("#source-find-status");
    if (!query) {
        output.textContent = uiText("Enter text to find.");
        return;
    }
    const source = editor.value;
    const needle = query;
    const cursor = direction > 0 ? editor.selectionEnd : Math.max(0, editor.selectionStart - 1);
    let index = direction > 0 ? source.indexOf(needle, cursor) : source.lastIndexOf(needle, cursor);
    if (index < 0)
        index = direction > 0 ? source.indexOf(needle) : source.lastIndexOf(needle);
    if (index < 0) {
        output.textContent = uiText("No match in this source.");
        return;
    }
    editor.focus();
    editor.setSelectionRange(index, index + query.length);
    output.textContent = uiText("Match selected.");
}
document.querySelector("#source-find-next").addEventListener("click", () => findInSource(1));
document.querySelector("#source-find-previous").addEventListener("click", () => findInSource(-1));
document.querySelector("#source-find-query").addEventListener("keydown", event => {
    if (event.key === "Enter") {
        event.preventDefault();
        findInSource(event.shiftKey ? -1 : 1);
    } else if (event.key === "Escape") {
        document.querySelector("#source-find-close").click();
    }
});
editor.addEventListener("scroll", updateSourceLineNumbers);
editor.addEventListener("keydown", event => {
    if ((event.ctrlKey || event.metaKey) && event.key.toLowerCase() === "s") {
        event.preventDefault();
        if (currentReview) {
            setStatus(uiText("Review is already open. Cancel it or save the reviewed version."));
            return;
        }
        void stageCurrentSource();
        return;
    }
    if (event.key !== "Tab")
        return;
    event.preventDefault();
    const value = editor.value;
    const selectionStart = editor.selectionStart;
    const selectionEnd = editor.selectionEnd;
    const lineStart = selectionStart === 0 ? 0 : value.lastIndexOf("\n", selectionStart - 1) + 1;
    let lineEnd = value.indexOf("\n", selectionEnd);
    if (lineEnd < 0)
        lineEnd = value.length;
    else
        lineEnd++;
    const selectedLines = value.slice(lineStart, lineEnd);
    let replacement;
    if (event.shiftKey) {
        replacement = selectedLines.replace(/^(\t| {1,4})/gm, "");
        const removedBeforeStart = selectedLines.slice(0, selectionStart - lineStart).split("\n").reduce((count, line) => count + (line.startsWith("\t") ? 1 : line.match(/^ {1,4}/)?.[0].length || 0), 0);
        const removedBeforeEnd = selectedLines.slice(0, selectionEnd - lineStart).split("\n").reduce((count, line) => count + (line.startsWith("\t") ? 1 : line.match(/^ {1,4}/)?.[0].length || 0), 0);
        editor.value = value.slice(0, lineStart) + replacement + value.slice(lineEnd);
        editor.setSelectionRange(Math.max(lineStart, selectionStart - removedBeforeStart), Math.max(lineStart, selectionEnd - removedBeforeEnd));
    } else if (selectionStart === selectionEnd) {
        editor.value = value.slice(0, selectionStart) + "\t" + value.slice(selectionEnd);
        editor.setSelectionRange(selectionStart + 1, selectionStart + 1);
    } else {
        replacement = selectedLines.split("\n").map(line => line ? "\t" + line : line).join("\n");
        const addedBeforeStart = selectedLines.slice(0, selectionStart - lineStart).split("\n").filter(Boolean).length;
        const addedBeforeEnd = selectedLines.slice(0, selectionEnd - lineStart).split("\n").filter(Boolean).length;
        editor.value = value.slice(0, lineStart) + replacement + value.slice(lineEnd);
        editor.setSelectionRange(selectionStart + addedBeforeStart, selectionEnd + addedBeforeEnd);
    }
    editor.dispatchEvent(new Event("input", { bubbles: true }));
});

editor.addEventListener("input", () => {
    ++stageRequestGeneration;
    const intent = stageRequestGeneration;
    ++sourceGeneration;
    const selection = selectionGeneration;
    const source = editor.value;
    const generation = sourceGeneration;
    hidePreview();
    updateDraftIndicator();
    if (currentReview) {
        discardCurrentReview().catch(error => {
            if (intent === stageRequestGeneration && selection === selectionGeneration && generation === sourceGeneration && source === editor.value)
                setStatus(uiText`Previous review cleanup failed and will be retried before another candidate is staged: ${error.message}`, true);
        });
        setStatus(uiText("Draft changed. The previous review was discarded; review the new source before saving."));
    }
});
document.querySelector("#preview-source").addEventListener("click", checkMetadata);
document.querySelector("#run-match-preview").addEventListener("click", runMatchPreview);
document.querySelector("#match-preview-previous-section-page").addEventListener("click", () => {
    if (matchPreviewSectionOffset === 0)
        return;
    matchPreviewSectionOffset = Math.max(0, matchPreviewSectionOffset - 50);
    void runMatchPreview();
});
document.querySelector("#match-preview-next-section-page").addEventListener("click", () => {
    matchPreviewSectionOffset += 50;
    void runMatchPreview();
});
for (const input of [document.querySelector("#match-preview-url"), document.querySelector("#match-preview-frame")]) {
    input.addEventListener("input", () => {
        ++matchPreviewGeneration;
        const output = document.querySelector("#match-preview-result");
        output.textContent = "";
        output.dataset.error = "false";
    });
    input.addEventListener("change", () => {
        ++matchPreviewGeneration;
        const output = document.querySelector("#match-preview-result");
        output.textContent = "";
        output.dataset.error = "false";
    });
}
document.querySelector("#stage-source").addEventListener("click", stageCurrentSource);
document.querySelector("#cancel-review").addEventListener("click", async () => {
    const intent = ++stageRequestGeneration;
    const selection = selectionGeneration;
    const generation = sourceGeneration;
    try {
        await discardCurrentReview();
    } catch (error) {
        if (intent === stageRequestGeneration && selection === selectionGeneration && generation === sourceGeneration)
            setStatus(uiText`Review cleanup failed and can be retried: ${error.message}`, true);
    }
});
document.querySelector("#confirm-save").addEventListener("click", confirmSave);
document.querySelector("#rollback-source").addEventListener("click", rollbackSelected);
document.querySelector("#recompile-less").addEventListener("click", recompileSelectedStyle);
document.querySelector("#remove-source").addEventListener("click", removeSelected);
document.querySelector("#enabled-toggle").addEventListener("change", saveEnablement);
document.querySelector("#add-site-override").addEventListener("click", event => {
    const input = document.querySelector("#site-override-url");
    if (!input.reportValidity())
        return;
    void changeSiteDisabledHost(input.value.trim(), true, event.currentTarget);
});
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
    if (!confirmDiscardDraft())
        return;
    const intent = ++stageRequestGeneration;
    try {
        await readSelectedFile(file, intent);
    } catch (error) {
        if (intent === stageRequestGeneration)
            setStatus(error.message, true);
    }
});

document.addEventListener("WebUILoaded", async () => {
    const parameters = new URLSearchParams(location.search);
    const requestedSite = parameters.get("site");
    if (requestedSite && requestedSite.length <= 8192) {
        try {
            const siteURL = new URL(requestedSite);
            if (["http:", "https:"].includes(siteURL.protocol) && !siteURL.username && !siteURL.password) {
                libraryTestURL.value = siteURL.href;
                document.querySelector("#match-preview-url").value = siteURL.href;
                document.querySelector("#match-preview-result").textContent = uiText("Site context loaded. Select an item to preview its metadata for this site.");
                document.querySelector("#match-preview-result").dataset.error = "false";
            }
        } catch {
            // Ignore malformed or unsupported site context from an internal link.
        }
    }
    // Combined library only. `kind=script|style` preselects that filter tab; it does not
    // open a separate single-kind management page.
    const requestedKind = parameters.get("kind");
    if (requestedKind === "script" || requestedKind === "style")
        selectTab(requestedKind);
    else
        selectTab("all");

    const install = parameters.get("install");
    if (install) {
        // Preserve the existing install-review route when parameters are combined.
        installFromUrl(install);
        return;
    }

    const editId = parameters.get("edit");
    const newKind = parameters.get("new");
    if (editId && newKind) {
        setStatus(uiText("Choose either an existing item or a new draft, not both."), true);
        return;
    }
    if (editId) {
        if (!/^[A-Za-z0-9_-]{1,128}$/.test(editId)) {
            setStatus(uiText("The requested customization ID is invalid."), true);
            return;
        }
        const expectedKind = requestedKind === "script" || requestedKind === "style" ? requestedKind : null;
        try {
            await loadItem({ id: editId }, expectedKind);
        } catch (error) {
            setStatus(error.message, true);
        }
        return;
    }
    if (newKind) {
        if (newKind !== "script" && newKind !== "style") {
            setStatus(uiText("The requested customization kind is invalid."), true);
            return;
        }
        if (confirmDiscardDraft())
            await beginNew(newKind);
    }
}, { once: true });
