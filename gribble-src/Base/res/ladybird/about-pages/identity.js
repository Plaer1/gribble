// about:identity — the user's identity policy, the per-tab switcher, and the diagnostics of a tab's identity.

const $ = id => document.getElementById(id);

let configuration = null;
let policyRevision = null;
let nextRequestId = 0;
let pendingRequest = null;
let localDraftGeneration = 0;
let tabs = [];
let selectedTabId = Number(new URLSearchParams(location.search).get("tab")) || null;
let editingRuleId = null;
let editingRuleOriginal = null;
let editingPoolId = null;
let editingProfileMode = "replace";
let editingProfileHintsMode = null;
let googleImportPreview = null;
let googleSelectorImportPreview = null;
let rayImportPreview = null;
let rayBackupSettingsPreview = null;
let remotePolicyPreview = null;
let remotePolicyRequest = null;

function setStatus(text, isError = false) {
    $("status").textContent = text;
    $("status").classList.toggle("error", isError);
}

function profileById(id) {
    return configuration.profiles.find(profile => profile.id === id);
}

function profileOptions(select, { includeDefault = false, includeNative = true, includeExclude = false, value = "" } = {}) {
    select.replaceChildren();
    const add = (optionValue, text) => {
        const option = document.createElement("option");
        option.value = optionValue;
        option.textContent = text;
        select.append(option);
    };
    if (includeDefault) add("default", uiText("Follow identity settings"));
    if (includeNative) add("native", uiText("Browser default identity"));
    if (includeExclude) add("exclude", uiText("Exception: always native, overriding tabs"));
    const groups = new Map();
    for (const profile of configuration.profiles) {
        if (!groups.has(profile.group)) groups.set(profile.group, []);
        groups.get(profile.group).push(profile);
    }
    for (const [group, profiles] of groups) {
        const optgroup = document.createElement("optgroup");
        optgroup.label = group;
        for (const profile of profiles) {
            const option = document.createElement("option");
            option.value = `profile:${profile.id}`;
            option.textContent = profile.label;
            optgroup.append(option);
        }
        select.append(optgroup);
    }
    select.value = value;
    if (select.value !== value && select.options.length) select.selectedIndex = 0;
}

function addRow(table, cells, header = false) {
    const row = document.createElement("tr");
    for (const cell of cells) {
        const element = document.createElement(header ? "th" : "td");
        if (cell instanceof Node) element.append(cell);
        else element.textContent = cell ?? "";
        row.append(element);
    }
    table.append(row);
    return row;
}

function parseCommaList(value) {
    return value.split(/[\n,]/).map(item => item.trim()).filter(Boolean);
}

function populateProfileMultiSelect(select, selectedIds = []) {
    select.replaceChildren();
    for (const profile of configuration.profiles) {
        const option = document.createElement("option");
        option.value = profile.id;
        option.textContent = `${profile.label} (${profile.group})`;
        option.selected = selectedIds.includes(profile.id);
        select.append(option);
    }
}

function selectedProfileIds(select) {
    return [...select.selectedOptions].map(option => option.value);
}

function renderCustomPools(state) {
    configuration.selectorMode ??= "structured";
    configuration.blacklistHosts ??= [];
    configuration.whitelistHosts ??= [];
    configuration.customPools ??= [];
    configuration.customFallbackProfileIds ??= [];
    configuration.protectedUrlKeywords ??= [];
    $("selector-mode").value = configuration.selectorMode;
    $("blacklist-hosts").value = configuration.blacklistHosts.join(", ");
    $("whitelist-hosts").value = configuration.whitelistHosts.join(", ");
    $("protected-url-keywords").value = configuration.protectedUrlKeywords.join("\n");
    $("blacklist-fields").classList.toggle("hidden", configuration.selectorMode !== "blacklist");
    $("whitelist-fields").classList.toggle("hidden", configuration.selectorMode !== "whitelist");
    $("custom-pool-fields").classList.toggle("hidden", configuration.selectorMode !== "custom");
    const descriptions = {
        structured: uiText("Structured site rules keep their existing precedence behavior."),
        blacklist: uiText("The default profile applies except on listed hosts, which use the browser's default identity. Explicit tab and window choices still take priority."),
        whitelist: uiText("The default profile applies only on listed hosts. Other sites use the browser's default identity unless a higher-priority explicit choice applies."),
        custom: uiText("The first matching host group supplies a stable profile choice. The wildcard/global pool is used when no group matches; the default profile is the final fallback."),
    };
    $("selector-mode-note").textContent = descriptions[configuration.selectorMode] ?? descriptions.structured;

    populateProfileMultiSelect($("custom-pool-profiles"));
    populateProfileMultiSelect($("custom-fallback-profiles"), configuration.customFallbackProfileIds);
    const table = $("custom-pools");
    table.replaceChildren();
    addRow(table, [uiText("Group"), uiText("Hosts"), uiText("Candidates"), uiText("Current session choice"), ""], true);
    const choices = new Map((state.customPoolChoices ?? []).map(choice => [choice.poolId, choice.profileId]));
    for (let index = 0; index < configuration.customPools.length; ++index) {
        const pool = configuration.customPools[index];
        const selected = choices.get(pool.id);
        const selectedLabel = configuration.profiles.find(profile => profile.id === selected)?.label ?? uiText("Not selected");
        const candidates = pool.profileIds.map(id => configuration.profiles.find(profile => profile.id === id)?.label ?? id).join(", ");
        const actions = document.createElement("span");
        actions.append(button(uiText("Edit"), () => {
            editingPoolId = pool.id;
            $("custom-pool-id").value = pool.id;
            $("custom-pool-hosts").value = pool.hosts.join(", ");
            populateProfileMultiSelect($("custom-pool-profiles"), pool.profileIds);
        }));
        actions.append(button(uiText("Delete"), () => {
            configuration.customPools = configuration.customPools.filter(other => other.id !== pool.id);
            save(uiText`Deleted custom host pool ${pool.id}`);
        }));
        const moveUp = button(uiText("Move up"), () => {
            if (index === 0) return;
            [configuration.customPools[index - 1], configuration.customPools[index]] = [configuration.customPools[index], configuration.customPools[index - 1]];
            save(uiText`Moved host pool ${pool.id} earlier`);
        });
        moveUp.disabled = index === 0 || pool.hosts.includes("*");
        actions.append(moveUp);
        const moveDown = button(uiText("Move down"), () => {
            if (index + 1 >= configuration.customPools.length) return;
            [configuration.customPools[index + 1], configuration.customPools[index]] = [configuration.customPools[index], configuration.customPools[index + 1]];
            save(uiText`Moved host pool ${pool.id} later`);
        });
        moveDown.disabled = index + 1 >= configuration.customPools.length || configuration.customPools[index + 1]?.hosts.includes("*");
        actions.append(moveDown);
        addRow(table, [pool.id, pool.hosts.join(", "), candidates, selectedLabel, actions]);
    }
    if (!configuration.customPools.length)
        addRow(table, ["", uiText("No custom host pools yet."), "", "", ""]);
    const fallbackChoice = choices.get("");
    const fallbackLabel = configuration.profiles.find(profile => profile.id === fallbackChoice)?.label ?? uiText("No selection");
    $("pool-choice-status").textContent = uiText`Global fallback choice: ${fallbackLabel}`;
    const hasRotatablePool = configuration.customFallbackProfileIds.length > 1 || configuration.customPools.some(pool => pool.profileIds.length > 1);
    $("rotate-custom-pools").disabled = !hasRotatablePool;
}

function clearCustomPoolForm() {
    editingPoolId = null;
    $("custom-pool-id").value = "";
    $("custom-pool-hosts").value = "";
    populateProfileMultiSelect($("custom-pool-profiles"));
}

function saveCustomPoolFromForm() {
    const id = $("custom-pool-id").value.trim().toLowerCase();
    const hosts = parseCommaList($("custom-pool-hosts").value);
    const profileIds = selectedProfileIds($("custom-pool-profiles"));
    if (!/^[a-z0-9-]{1,128}$/.test(id) || !hosts.length || !profileIds.length) {
        setStatus(uiText("A custom pool needs a valid group ID, at least one host, and at least one candidate profile."), true);
        return;
    }
    if (configuration.customPools.some(pool => pool.id === id && pool.id !== editingPoolId)) {
        setStatus(uiText("That custom pool ID is already in use."), true);
        return;
    }
    const pool = { id, hosts, profileIds };
    if (editingPoolId) {
        const index = configuration.customPools.findIndex(other => other.id === editingPoolId);
        if (index < 0) {
            setStatus(uiText("That custom pool was removed; reload the policy before saving."), true);
            return;
        }
        configuration.customPools[index] = pool;
    } else {
        configuration.customPools.push(pool);
    }
    save(uiText`Saved custom host pool ${id}`);
    clearCustomPoolForm();
}

function button(text, onClick) {
    const element = document.createElement("button");
    element.type = "button";
    element.textContent = text;
    element.addEventListener("click", onClick);
    return element;
}

function renderDiagnostics(table, diagnostics) {
    table.replaceChildren();
    if (!diagnostics) {
        addRow(table, ["", uiText("Choose a tab to see the identity it presents.")]);
        return;
    }
    if (diagnostics.error) {
        addRow(table, [uiText("Error"), diagnostics.error]);
        return;
    }
    const sources = {
        tabOverride: uiText("This tab's own choice"),
        siteRule: uiText("Site rule"),
        managedPolicy: uiText("Read-only managed policy"),
        siteExclusion: uiText("Site exception"),
        profileDefault: uiText("Default identity"),
        native: uiText("No profile applies"),
        windowOverride: uiText("Window choice"),
        evaluationLimit: uiText("Rule evaluation limit reached"),
        protectedUrl: uiText("Protected URL keyword (native identity)"),
        selectorMode: uiText("Selection mode"),
    };
    addRow(table, ["URL", diagnostics.url]);
    addRow(table, [uiText("Decided by"), sources[diagnostics.provenance] ?? diagnostics.provenance]);
    if (diagnostics.matchedRuleId) {
        const rule = configuration.siteRules.find(rule => rule.id === diagnostics.matchedRuleId);
        const pool = configuration.customPools?.find(pool => pool.id === diagnostics.matchedRuleId);
        addRow(table, [pool ? uiText("Winning host pool") : uiText("Winning rule"), rule ? `${rule.hostPattern}${rule.pathGlob === "*" ? "" : " " + rule.pathGlob}` : pool ? pool.hosts.join(", ") : diagnostics.matchedRuleId]);
    }
    addRow(table, [uiText("Profile"), diagnostics.native ? uiText("Browser default") : diagnostics.profileLabel ?? diagnostics.profileId ?? ""]);
    const ua = document.createElement("span");
    ua.className = "ua";
    ua.textContent = diagnostics.userAgent;
    addRow(table, ["User-Agent", ua]);
    for (const [name, value] of Object.entries(diagnostics.navigatorOverrides ?? {}))
        addRow(table, [`navigator.${name}`, value === null ? uiText("(deleted)") : value]);
    if (diagnostics.compatibilityMode) addRow(table, [uiText("Navigator flavour"), diagnostics.compatibilityMode]);
    const hints = diagnostics.clientHints ?? {};
    let hintsText = { derive: uiText("Derived from the User-Agent string"), omit: uiText("Not sent; no navigator.userAgentData") }[hints.mode] ?? "";
    if (hints.mode === "explicit")
        hintsText = uiText`${hints.brands.map(brand => `${brand.brand} ${brand.version}`).join(", ")}; platform ${hints.platform}${hints.mobile ? uiText("; mobile") : ""}${hints.model ? uiText`; model ${hints.model}` : ""}`;
    addRow(table, [uiText("Client hints"), hintsText]);
}

function selectedProfileValue(override, profileId) {
    if (override === "native") return "native";
    if (override === "profile") return `profile:${profileId}`;
    return "default";
}


function renderManagedPolicy(managedPolicy) {
    const panel = $("managed-policy-panel");
    const entries = $("managed-policy-entries");
    entries.replaceChildren();
    panel.hidden = !managedPolicy;
    if (!managedPolicy) {
        $("managed-policy-summary").textContent = "";
        return;
    }

    const policy = managedPolicy.configuration;
    $("managed-policy-summary").textContent = uiText`Read-only startup policy: ${managedPolicy.source}. ${managedPolicy.enforceDefault ? uiText("Its default is enforced for otherwise-unmatched web URLs.") : uiText("Only listed URL rules are governed.")} Managed matches take precedence over user tab, window, site, and default choices. This file is not changed by imports or policy saves.`;
    const profiles = new Map((policy.profiles || []).map(profile => [profile.id, profile.label || profile.id]));
    for (const rule of policy.siteRules || []) {
        const row = document.createElement("li");
        const selector = rule.matchKind === "exactUrl" || rule.matchKind === "regex"
            ? rule.selector
            : `${rule.scheme ? `${rule.scheme}://` : ""}${rule.hostPattern}${rule.port ? `:${rule.port}` : ""}${rule.pathGlob === "*" ? "" : rule.pathGlob}`;
        const action = rule.action === "profile" ? (profiles.get(rule.profileId) || rule.profileId)
            : rule.action === "exclude" ? uiText("native identity (managed exception)") : uiText("native identity");
        row.textContent = `${selector}: ${action}`;
        entries.append(row);
    }
    if (managedPolicy.enforceDefault) {
        const row = document.createElement("li");
        const profile = profiles.get(policy.defaultProfileId) || policy.defaultProfileId;
        row.textContent = uiText`All otherwise-unmatched web URLs: ${profile}`;
        entries.append(row);
    }
}

let remoteSourceGeneration = null;
let remoteSourcePrivate = false;

function renderRemoteSource(source) {
    if (!source) return;
    remoteSourceGeneration = Number.isSafeInteger(source.generation) ? source.generation : null;
    $("remote-source-endpoint").value = source.endpoint ?? "";
    $("remote-source-format").value = source.format === "ray-preferences" ? "ray-preferences" : "native-policy";
    $("remote-source-automatic").checked = source.automaticRefresh === true;
    const unavailable = source.privateSession === true;
    remoteSourcePrivate = unavailable;
    for (const id of ["remote-source-endpoint", "remote-source-format", "remote-source-automatic", "remote-source-save"])
        $(id).disabled = unavailable || remoteSourceGeneration === null;
    const status = source.loadError ?? source.status ?? (unavailable ? uiText("Automatic source settings are unavailable in private sessions.") : uiText("Automatic refresh is off."));
    $("remote-source-status").textContent = status;
    if (source.diagnostics?.length) {
        const list = document.createElement("ul");
        for (const diagnostic of source.diagnostics) {
            const item = document.createElement("li");
            item.textContent = `${diagnostic.path ? `${diagnostic.path}: ` : ""}${uiText(diagnostic.message)}`;
            list.append(item);
        }
        $("remote-source-status").replaceChildren(document.createTextNode(status), list);
    } else {
        $("remote-source-status").textContent = status;
    }
}

function render(state) {
    configuration = state.configuration;
    policyRevision = Math.max(policyRevision ?? 0, state.revision ?? 0);
    tabs = state.tabs;
    renderManagedPolicy(state.managedPolicy ?? null);

    const tabSelect = $("tab-select");
    tabSelect.replaceChildren();
    for (const tab of tabs) {
        const option = document.createElement("option");
        option.value = tab.tabId;
        option.textContent = `${tab.title || tab.url} — ${tab.url}`;
        tabSelect.append(option);
    }
    if (!tabs.some(tab => tab.tabId === selectedTabId)) selectedTabId = tabs.length ? tabs[0].tabId : null;
    if (selectedTabId !== null) tabSelect.value = selectedTabId;
    const tab = tabs.find(tab => tab.tabId === selectedTabId);
    profileOptions($("tab-profile"), { includeDefault: true, value: tab ? selectedProfileValue(tab.override, tab.overrideProfileId) : "default" });
    if (state.diagnostics && state.diagnostics.tabId === selectedTabId) renderDiagnostics($("diagnostics"), state.diagnostics);
    else renderDiagnostics($("diagnostics"), null);

    profileOptions($("default-profile"), { value: configuration.defaultProfileId ? `profile:${configuration.defaultProfileId}` : "native" });
    $("site-precedence").checked = configuration.googleSiteRulesOverrideContext;
    profileOptions($("rule-action"), { includeExclude: true, value: $("rule-action").value || "native" });
    renderCustomPools(state);

    const rules = $("rules");
    rules.replaceChildren();
    addRow(rules, [uiText("On"), uiText("Match / selector"), uiText("Host"), uiText("Path"), uiText("Scheme"), uiText("Identity"), uiText("Priority"), ""], true);
    for (const rule of [...configuration.siteRules].sort((a, b) => a.order - b.order)) {
        const enabled = document.createElement("input");
        enabled.type = "checkbox";
        enabled.checked = rule.enabled;
        enabled.addEventListener("change", () => {
            rule.enabled = enabled.checked;
            save(uiText("Rule updated"));
        });
        const identity = rule.action === "profile" ? profileById(rule.profileId)?.label ?? rule.profileId : rule.action === "exclude" ? uiText("Exception (native)") : uiText("Browser default (native)");
        const actions = document.createElement("span");
        actions.append(
            button(uiText("Edit"), () => editRule(rule)),
            button(uiText("Delete"), () => {
                configuration.siteRules = configuration.siteRules.filter(other => other !== rule);
                save(uiText("Rule deleted"));
            }),
        );
        const matchKind = rule.matchKind ?? "hostPath";
        const selector = matchKind === "hostPath" ? `${rule.hostPattern}${rule.pathGlob && rule.pathGlob !== "*" ? rule.pathGlob : ""}` : rule.selector;
        const matchLabel = matchKind === "hostPath" ? uiText("Host + path") : matchKind === "exactUrl" ? uiText("Exact URL") : uiText("Regex URL");
        const priority = rule.ordering === "importedSourceOrder" ? uiText`Imported source #${rule.order}` : uiText("Native specificity");
        addRow(rules, [enabled, `${matchLabel}: ${selector}`, rule.hostPattern, rule.pathGlob, rule.scheme ?? "any", identity, priority, actions]);
    }
    if (!configuration.siteRules.length) addRow(rules, ["", uiText("No site rules yet."), "", "", "", "", "", ""]);

    renderProfiles();
}

function sendRequest(name, data = {}, { changesDraft = false } = {}) {
    if (changesDraft) localDraftGeneration++;
    if (nextRequestId >= Number.MAX_SAFE_INTEGER) {
        setStatus(uiText("This identity page has sent too many requests; reload it before continuing."), true);
        return null;
    }
    const requestId = ++nextRequestId;
    pendingRequest = { requestId, draftGeneration: localDraftGeneration, name };
    ladybird.sendMessage(name, { ...data, requestId });
    return requestId;
}

function clearRemotePolicyReview({ cancel = true } = {}) {
    if (cancel && (remotePolicyRequest || remotePolicyPreview))
        ladybird.sendMessage("cancelRemoteIdentityConfiguration", {});
    remotePolicyRequest = null;
    remotePolicyPreview = null;
    $("remote-policy-preview").replaceChildren();
    $("remote-policy-apply").disabled = true;
    $("remote-policy-cancel").disabled = true;
    $("remote-policy-fetch").disabled = false;
}

function beginRemotePolicyFetch() {
    const endpoint = $("remote-policy-endpoint").value.trim();
    const format = $("remote-policy-format").value;
    if (!endpoint || policyRevision === null || !["native-policy", "ray-preferences"].includes(format)) {
        setStatus(uiText("Load the identity policy, choose a format, and enter an endpoint before fetching."), true);
        return;
    }
    clearRemotePolicyReview();
    if (nextRequestId >= Number.MAX_SAFE_INTEGER) {
        setStatus(uiText("This identity page has sent too many requests; reload it before continuing."), true);
        return;
    }
    const requestId = ++nextRequestId;
    remotePolicyRequest = { requestId, endpoint, format, draftGeneration: localDraftGeneration };
    $("remote-policy-fetch").disabled = true;
    $("remote-policy-cancel").disabled = false;
    setStatus(uiText("Fetching a policy for review; current settings are unchanged."));
    ladybird.sendMessage("fetchRemoteIdentityConfiguration", {
        requestId,
        endpoint,
        format,
        expectedRevision: policyRevision,
        draftGeneration: localDraftGeneration,
    });
}

function applyRemotePolicyReview() {
    const preview = remotePolicyPreview;
    if (!preview || preview.endpoint !== $("remote-policy-endpoint").value.trim()
        || preview.format !== $("remote-policy-format").value
        || preview.draftGeneration !== localDraftGeneration || preview.revision !== policyRevision) {
        clearRemotePolicyReview();
        setStatus(uiText("This remote review is stale. Fetch the endpoint again."), true);
        return;
    }
    const requestId = sendRequest("applyRemoteIdentityConfiguration", {
        token: preview.token,
        expectedRevision: preview.revision,
        draftGeneration: preview.draftGeneration,
        endpoint: preview.endpoint,
        format: preview.format,
        tabId: selectedTabId ?? 0,
    });
    if (requestId === null) return;
    preview.applyRequestId = requestId;
    $("identity-controls").disabled = true;
    $("remote-policy-apply").disabled = true;
    setStatus(uiText("Applying the reviewed identity policy…"));
}

function cancelRemotePolicyFetch() {
    clearRemotePolicyReview();
    setStatus(uiText("Remote policy review cancelled; current settings are unchanged."));
}

window.addEventListener("pagehide", () => clearRemotePolicyReview());
window.addEventListener("pagehide", () => { clearRayImportPreview(); clearRayBackupSettingsPreview(); });

function renderProfiles() {
    const table = $("profiles");
    const query = $("profile-search").value.trim().toLowerCase();
    table.replaceChildren();
    addRow(table, [uiText("Group"), uiText("Name"), "User-Agent", ""], true);
    for (const profile of configuration.profiles) {
        const text = `${profile.group} ${profile.label} ${profile.userAgent ?? ""}`.toLowerCase();
        if (query && !text.includes(query)) continue;
        const ua = document.createElement("span");
        ua.className = "ua";
        ua.textContent = profile.mode === "empty" ? uiText("(empty)") : `${profile.mode === "append" ? (profile.appendWithSpace === true ? uiText("Append with space: ") : "+ ") : ""}${profile.userAgent ?? ""}`;
        const actions = document.createElement("span");
        actions.append(button(uiText("Edit"), () => editProfile(profile)));
        const inUse = configuration.defaultProfileId === profile.id
            || configuration.siteRules.some(rule => rule.profileId === profile.id)
            || configuration.customFallbackProfileIds?.includes(profile.id)
            || configuration.customPools?.some(pool => pool.profileIds.includes(profile.id));
        if (!inUse)
            actions.append(
                button(uiText("Delete"), () => {
                    configuration.profiles = configuration.profiles.filter(other => other !== profile);
                    save(uiText("Profile deleted"));
                }),
            );
        addRow(table, [profile.group, profile.label, ua, actions]);
    }
}

function parseBrands(text) {
    return text
        .split(",")
        .map(item => item.trim())
        .filter(Boolean)
        .map(item => {
            const [name, version = ""] = item.split(";").map(part => part.trim());
            return { name, version };
        });
}

function formatBrands(brands) {
    return (brands ?? []).map(brand => `${brand.name};${brand.version}`).join(", ");
}

const navigatorScalarEditors = [
    ["appVersion", "profile-appversion"],
    ["platform", "profile-platform"],
    ["vendor", "profile-vendor"],
    ["product", "profile-product"],
    ["oscpu", "profile-oscpu"],
    ["productSub", "profile-productsub"],
    ["buildID", "profile-buildid"],
    ["userAgent", "profile-jsua"],
];

function setNavigatorScalarEditor(field, inputId, navigatorFields) {
    const state = $(`${inputId}-state`);
    const input = $(inputId);
    if (!Object.prototype.hasOwnProperty.call(navigatorFields, field)) {
        state.value = "default";
        input.value = "";
    } else if (navigatorFields[field] === null) {
        state.value = "hide";
        input.value = "";
    } else {
        state.value = "set";
        input.value = navigatorFields[field];
    }
    input.disabled = state.value !== "set";
}

function clearNavigatorScalarEditors() {
    for (const [, inputId] of navigatorScalarEditors) {
        $(`${inputId}-state`).value = "default";
        $(inputId).value = "";
    }
}

function readCustomNavigatorProperties() {
    const text = $("profile-custom-properties").value;
    if (new TextEncoder().encode(text).byteLength > 32 * 1024) {
        setStatus(uiText("Custom Navigator properties exceed the 32 KiB limit."), true);
        return null;
    }
    let properties;
    try {
        properties = JSON.parse(text);
    } catch (error) {
        setStatus(uiText`Custom Navigator properties are not valid JSON: ${String(error)}`, true);
        return null;
    }
    if (!properties || typeof properties !== "object" || Array.isArray(properties)) {
        setStatus(uiText("Custom Navigator properties must be a JSON object."), true);
        return null;
    }
    const entries = Object.entries(properties);
    if (entries.length > 32) {
        setStatus(uiText("Custom Navigator properties may contain at most 32 entries."), true);
        return null;
    }
    const actionKeys = {
        set: ["action", "value"],
        empty: ["action"],
        delete: ["action"],
    };
    for (const [name, action] of entries) {
        const nameBytes = new TextEncoder().encode(name).byteLength;
        if (!nameBytes || nameBytes > 128 || /[\u0000-\u001f\u007f]/.test(name)) {
            setStatus(uiText("Custom Navigator property names must be 1–128 UTF-8 bytes and contain no control characters."), true);
            return null;
        }
        if (!action || typeof action !== "object" || Array.isArray(action) || !Object.hasOwn(actionKeys, action.action)) {
            setStatus(uiText`Custom Navigator property ${name} must use a set, empty, or delete action.`, true);
            return null;
        }
        const expectedKeys = actionKeys[action.action];
        const actualKeys = Object.keys(action).sort();
        if (actualKeys.length !== expectedKeys.length || actualKeys.some((key, index) => key !== [...expectedKeys].sort()[index])) {
            setStatus(uiText`Custom Navigator property ${name} has unexpected action fields.`, true);
            return null;
        }
    }
    return properties;
}

function updateProfileModeVisibility() {
    const mode = $("profile-mode").value;
    const wireEmpty = mode === "replace" && $("profile-ua").value === "empty";
    const appendMode = mode === "append";
    const scalarDisabled = mode === "native" || mode === "empty";
    const profileModeIgnoresOverrides = mode === "native" || mode === "empty";
    $("profile-ua").disabled = mode === "native" || mode === "empty";
    $("profile-append-space").disabled = !appendMode;
    $("profile-append-space-row").classList.toggle("hidden", !appendMode);
    $("profile-compat").disabled = profileModeIgnoresOverrides;
    $("profile-hints").disabled = profileModeIgnoresOverrides;
    for (const control of $("hints-fields").querySelectorAll("input, select, textarea, button"))
        control.disabled = profileModeIgnoresOverrides;
    for (const [, inputId] of navigatorScalarEditors) {
        const state = $(`${inputId}-state`);
        const input = $(inputId);
        state.disabled = scalarDisabled;
        input.disabled = scalarDisabled || state.value !== "set";
    }
    if (mode === "native" || mode === "empty") {
        $("profile-mode-note").textContent = uiText`${mode === "native" ? uiText("Native uses browser defaults.") : uiText("Empty sends an empty HTTP User-Agent and omits Client Hints.")} Switching to either mode clears scalar navigator overrides from the draft. Compatibility and Client Hints controls are disabled until Replace or Append is selected.`;
    } else if (wireEmpty) {
        $("profile-mode-note").textContent = uiText("The literal HTTP User-Agent value ‘empty’ cannot be combined with navigator overrides. Choose Default for each field before saving.");
    } else if (appendMode) {
        $("profile-mode-note").textContent = $("profile-append-space").checked
            ? uiText("Append this suffix after one space when both the browser's default User-Agent and the suffix are nonempty. Existing suffix whitespace is preserved.")
            : uiText("Append this suffix literally to the browser's default User-Agent. Select the space option only when this suffix should be separated.");
    } else {
        $("profile-mode-note").textContent = uiText("Each navigator property can use its default, an explicit string (including empty), or Hide. navigator.userAgent affects JavaScript only; the HTTP User-Agent is set above.");
    }
}

function editProfile(profile) {
    $("profile-form-title").textContent = uiText`Edit ${profile.label}`;
    $("profile-id").value = profile.id;
    $("profile-label").value = profile.label;
    $("profile-group").value = profile.group;
    $("profile-mode").value = profile.mode;
    editingProfileMode = profile.mode;
    $("profile-ua").value = profile.userAgent ?? "";
    $("profile-append-space").checked = profile.appendWithSpace === true;
    const navigatorFields = profile.navigator ?? {};
    $("profile-custom-properties").value = JSON.stringify(navigatorFields.customProperties ?? {}, null, 2);
    for (const [field, inputId] of navigatorScalarEditors)
        setNavigatorScalarEditor(field, inputId, navigatorFields);
    $("profile-compat").value = profile.compatibilityMode ?? "";
    const hints = profile.clientHints;
    const hintsMode = !hints ? "derive" : hints.brands && hints.brands.length === 0 ? "none" : "explicit";
    editingProfileHintsMode = hintsMode;
    $("profile-hints").value = hintsMode;
    $("hints-brands").value = formatBrands(hints?.brands);
    $("hints-full").value = formatBrands(hints?.fullVersionList);
    $("hints-platform").value = hints?.platform ?? "";
    $("hints-platform-version").value = hints?.platformVersion ?? "";
    $("hints-model").value = hints?.model ?? "";
    $("hints-mobile").checked = hints?.mobile ?? false;
    updateHintsVisibility();
    updateProfileModeVisibility();
    $("profile-label").scrollIntoView();
}

function clearProfileForm() {
    $("profile-form-title").textContent = uiText("Add a custom profile");
    for (const id of ["profile-id", "profile-label", "profile-ua", "profile-platform", "profile-vendor", "profile-appversion", "profile-oscpu", "profile-product", "profile-productsub", "profile-buildid", "profile-jsua", "hints-brands", "hints-full", "hints-platform", "hints-platform-version", "hints-model"])
        $(id).value = "";
    $("profile-custom-properties").value = "{}";
    $("profile-append-space").checked = false;
    for (const [, inputId] of navigatorScalarEditors)
        $(`${inputId}-state`).value = "default";
    $("profile-group").value = "Custom";
    $("profile-mode").value = "replace";
    editingProfileMode = "replace";
    editingProfileHintsMode = null;
    $("profile-compat").value = "";
    $("profile-hints").value = "derive";
    $("hints-mobile").checked = false;
    updateHintsVisibility();
    updateProfileModeVisibility();
}

function slug(text) {
    const base = text.toLowerCase().replace(/[^a-z0-9]+/g, "-").replace(/^-+|-+$/g, "") || "profile";
    let id = /^[a-z0-9]/.test(base) ? base : `p-${base}`;
    let suffix = 2;
    while (profileById(id)) id = `${base}-${suffix++}`;
    return id.slice(0, 64);
}

function saveProfileFromForm() {
    const label = $("profile-label").value.trim();
    if (!label) {
        setStatus(uiText("A profile needs a name."), true);
        return;
    }
    const mode = $("profile-mode").value;
    const profileId = $("profile-id").value || slug(label);
    const existingProfile = configuration.profiles.find(other => other.id === profileId);
    const profile = existingProfile ? JSON.parse(JSON.stringify(existingProfile)) : {
        id: profileId,
        label,
        group: "Custom",
        mode,
    };
    profile.id = profileId;
    profile.label = label;
    profile.group = $("profile-group").value.trim() || "Custom";
    profile.mode = mode;
    if (mode === "append" && $("profile-append-space").checked)
        profile.appendWithSpace = true;
    else
        delete profile.appendWithSpace;
    if (mode === "native" || mode === "empty") {
        delete profile.userAgent;
    } else {
        profile.userAgent = $("profile-ua").value;
    }

    const navigatorFields = { ...(profile.navigator ?? {}) };
    const customProperties = readCustomNavigatorProperties();
    if (customProperties === null)
        return;
    if (Object.keys(customProperties).length)
        navigatorFields.customProperties = customProperties;
    else
        delete navigatorFields.customProperties;
    for (const [field, inputId] of navigatorScalarEditors) {
        const state = $(`${inputId}-state`).value;
        if (state === "default") delete navigatorFields[field];
        else if (state === "hide") navigatorFields[field] = null;
        else navigatorFields[field] = $(inputId).value;
    }
    if ((mode === "native" || mode === "empty") && Object.keys(navigatorFields).length) {
        setStatus(uiText("Native and empty-string profiles cannot carry Navigator overrides. The draft was not saved."), true);
        return;
    }
    if (mode === "replace" && profile.userAgent === "empty" && Object.keys(navigatorFields).length) {
        setStatus(uiText("The literal HTTP User-Agent value ‘empty’ cannot be combined with Navigator overrides. The draft was not saved."), true);
        return;
    }
    if (Object.keys(navigatorFields).length) profile.navigator = navigatorFields;
    else delete profile.navigator;

    if ($("profile-compat").value) profile.compatibilityMode = $("profile-compat").value;
    else delete profile.compatibilityMode;

    const hintsMode = $("profile-hints").value;
    if (hintsMode === "derive") {
        delete profile.clientHints;
    } else {
        const hints = { ...(profile.clientHints ?? {}) };
        if (hintsMode === "none") {
            hints.brands = [];
            if (editingProfileHintsMode !== "none") {
                // Choosing the omit mode intentionally removes the previous explicit Client Hints values.
                for (const key of ["fullVersionList", "mobile", "platform", "platformVersion", "architecture", "bitness", "model", "wow64", "formFactors"])
                    delete hints[key];
            }
        } else {
            hints.brands = parseBrands($("hints-brands").value);
            hints.fullVersionList = parseBrands($("hints-full").value);
            hints.mobile = $("hints-mobile").checked;
            hints.platform = $("hints-platform").value;
            hints.platformVersion = $("hints-platform-version").value;
            hints.model = $("hints-model").value;
        }
        profile.clientHints = hints;
    }

    const index = configuration.profiles.findIndex(other => other.id === profile.id);
    if (index >= 0) configuration.profiles[index] = profile;
    else configuration.profiles.push(profile);
    const status = (mode === "native" || mode === "empty") && editingProfileMode !== mode
        ? uiText`Saved ${label}; Navigator overrides were cleared from this profile.`
        : uiText`Saved ${label}`;
    save(status);
    clearProfileForm();
}

function updateHintsVisibility() {
    $("hints-fields").classList.toggle("hidden", $("profile-hints").value !== "explicit");
}

function updateNavigatorScalarVisibility(inputId) {
    const state = $(`${inputId}-state`);
    const input = $(inputId);
    input.disabled = state.disabled || state.value !== "set";
}

function editRule(rule) {
    editingRuleId = rule.id;
    editingRuleOriginal = { ...rule };
    const matchKind = rule.matchKind ?? "hostPath";
    $("rule-form-title").textContent = matchKind === "hostPath" ? uiText`Edit rule for ${rule.hostPattern}` : uiText`Edit ${matchKind === "exactUrl" ? uiText("exact URL") : uiText("URL regex")} selector`;
    $("rule-match-kind").value = matchKind;
    $("rule-selector").value = matchKind === "hostPath" ? "" : rule.selector;
    $("rule-host").value = rule.hostPattern;
    $("rule-path").value = rule.pathGlob;
    $("rule-scheme").value = rule.scheme ?? "";
    profileOptions($("rule-action"), { includeExclude: true, value: rule.action === "profile" ? `profile:${rule.profileId}` : rule.action });
    updateRuleMatchVisibility();
}

function clearRuleForm() {
    editingRuleId = null;
    editingRuleOriginal = null;
    $("rule-form-title").textContent = uiText("Add a site rule");
    $("rule-match-kind").value = "hostPath";
    $("rule-selector").value = "";
    $("rule-host").value = "";
    $("rule-path").value = "*";
    $("rule-scheme").value = "";
    updateRuleMatchVisibility();
}

function updateRuleMatchVisibility() {
    const isHostPath = $("rule-match-kind").value === "hostPath";
    $("rule-host-row").classList.toggle("hidden", !isHostPath);
    $("rule-path-row").classList.toggle("hidden", !isHostPath);
    $("rule-scheme-row").classList.toggle("hidden", !isHostPath);
    $("rule-selector-row").classList.toggle("hidden", isHostPath);
    $("rule-host").disabled = !isHostPath;
    $("rule-path").disabled = !isHostPath;
    $("rule-scheme").disabled = !isHostPath;
}

function saveRuleFromForm() {
    const matchKind = $("rule-match-kind").value;
    const previous = editingRuleOriginal;
    const hostPattern = matchKind === "hostPath" ? $("rule-host").value.trim().toLowerCase() : "*";
    const rawSelector = $("rule-selector").value;
    const selector = matchKind === "hostPath" ? null : matchKind === "exactUrl" ? rawSelector.trim() : rawSelector;
    if (matchKind === "hostPath" && !hostPattern) return setStatus(uiText("A site rule needs a host."), true);
    if (matchKind !== "hostPath" && !selector.trim()) return setStatus(uiText("A typed URL selector cannot be empty."), true);
    const value = $("rule-action").value;
    const rule = {
        id: editingRuleId ?? `rule-${Date.now().toString(36)}`,
        order: previous?.order ?? Math.max(0, ...configuration.siteRules.map(rule => rule.order + 1)),
        enabled: previous?.enabled ?? true,
        hostPattern,
        pathGlob: matchKind === "hostPath" ? $("rule-path").value.trim() || "*" : "*",
        action: value.startsWith("profile:") ? "profile" : value,
    };
    if (matchKind === "hostPath" && $("rule-scheme").value) rule.scheme = $("rule-scheme").value;
    if (matchKind !== "hostPath") {
        rule.matchKind = matchKind;
        rule.selector = selector;
    }
    if (previous?.ordering) rule.ordering = previous.ordering;
    if (matchKind === "hostPath" && previous?.port !== undefined) rule.port = previous.port;
    if (rule.action === "profile") rule.profileId = value.slice("profile:".length);
    configuration.siteRules = configuration.siteRules.filter(other => other.id !== rule.id);
    configuration.siteRules.push(rule);
    save(matchKind === "hostPath" ? uiText`Saved rule for ${hostPattern}` : uiText`Saved ${matchKind === "exactUrl" ? uiText("exact URL") : uiText("URL regex")} selector`);
    clearRuleForm();
}

function save(message) {
    if (!Number.isSafeInteger(policyRevision)) {
        setStatus(uiText("Reload the identity policy before saving."), true);
        return;
    }
    pendingStatus = message;
    sendRequest("saveIdentityConfiguration", { configuration, expectedRevision: policyRevision, tabId: selectedTabId ?? 0 }, { changesDraft: true });
}

let pendingStatus = null;

function load() {
    clearGoogleSelectorImportPreview();
    clearRayImportPreview();
    $("identity-controls").disabled = true;
    setStatus(uiText("Loading identity policy…"));
    sendRequest("loadIdentity", { tabId: selectedTabId ?? 0 });
}

function clearGoogleImportPreview() {
    googleImportPreview = null;
    $("google-import-apply").disabled = true;
    $("google-import-preview-result").replaceChildren();
}

function clearGoogleSelectorImportPreview() {
    googleSelectorImportPreview = null;
    $("google-selector-import-apply").disabled = true;
    $("google-selector-import-preview-result").replaceChildren();
}

function clearRayImportPreview() {
    rayImportPreview = null;
    $("ray-import-apply").disabled = true;
    $("ray-import-preview-result").replaceChildren();
}

function clearRayBackupSettingsPreview() {
    rayBackupSettingsPreview = null;
    $("ray-settings-apply").disabled = true;
    $("ray-settings-preview-result").replaceChildren();
}

function renderRayBackupSettingsPreview(data, source, draftGeneration) {
    const container = $("ray-settings-preview-result");
    container.replaceChildren();
    const proposedConfiguration = data.proposedConfiguration ?? {};
    const summary = document.createElement("p");
    summary.textContent = uiText`Proposed ${data.selectorMode ?? uiText("unchanged")} selection; ${data.appendedProfileCount} literal persona(s) would be added. Existing unrelated native rules and context overrides are preserved.`;
    container.append(summary);
    const exact = document.createElement("details");
    const exactSummary = document.createElement("summary");
    exactSummary.textContent = uiText("Review the complete proposed native identity policy");
    const exactValues = document.createElement("pre");
    exactValues.textContent = JSON.stringify(proposedConfiguration, null, 2);
    exact.append(exactSummary, exactValues);
    container.append(exact);
    if (data.diagnostics?.length) {
        const heading = document.createElement("p");
        heading.textContent = uiText("Unapplied or semantically different rows:");
        const list = document.createElement("ul");
        for (const diagnostic of data.diagnostics) {
            const row = document.createElement("li");
            row.textContent = `${diagnostic.path ? `${diagnostic.path}: ` : ""}${uiText(diagnostic.message)}`;
            list.append(row);
        }
        container.append(heading, list);
    }
    rayBackupSettingsPreview = { source, revision: data.revision, draftGeneration, hasChanges: data.hasChanges === true };
    $("ray-settings-apply").disabled = data.revision !== policyRevision || data.hasChanges !== true;
}

function renderRayImportPreview(data, source, draftGeneration) {
    const container = $("ray-import-preview-result");
    container.replaceChildren();
    const heading = document.createElement("p");
    heading.textContent = uiText`${data.profiles.length} supported persona(s) can be appended.`;
    container.append(heading);
    if (data.profiles.length) {
        const profiles = document.createElement("ul");
        for (const profile of data.profiles) {
            const row = document.createElement("li");
            const navigator = Object.entries(profile.navigator ?? {}).map(([key, value]) => `${key}=${JSON.stringify(value)}`).join(", ");
            row.textContent = `${profile.userAgent}${navigator ? ` (${navigator})` : ""}`;
            profiles.append(row);
        }
        container.append(profiles);
    }
    if (data.diagnostics.length) {
        const label = document.createElement("p");
        label.textContent = uiText("Unapplied Ray settings and omitted personas:");
        const list = document.createElement("ul");
        for (const diagnostic of data.diagnostics) {
            const row = document.createElement("li");
            row.textContent = `${diagnostic.path ? `${diagnostic.path}: ` : ""}${uiText(diagnostic.message)}`;
            list.append(row);
        }
        container.append(label, list);
    }
    rayImportPreview = { source, revision: data.revision, draftGeneration, count: data.profiles.length };
    $("ray-import-apply").disabled = !data.profiles.length || data.revision !== policyRevision;
}

function renderGoogleImportPreview(data, source, draftGeneration) {
    const container = $("google-import-preview-result");
    container.replaceChildren();

    const heading = document.createElement("p");
    heading.textContent = uiText`${data.profiles.length} eligible replacement or space-separated suffix profile(s) can be appended.`;
    container.append(heading);

    const profiles = document.createElement("ul");
    for (const profile of data.profiles) {
        const item = document.createElement("li");
        const details = document.createElement("span");
        const kind = profile.mode === "append" && profile.appendWithSpace === true ? uiText("Space-separated suffix") : uiText("Replacement");
        details.textContent = `${kind} — ${profile.group} — ${profile.label}: ${profile.userAgent || uiText("(empty User-Agent)")}`;
        item.append(details);
        profiles.append(item);
    }
    if (data.profiles.length) container.append(profiles);

    const diagnostics = document.createElement("ul");
    for (const diagnostic of data.diagnostics) {
        const item = document.createElement("li");
        item.textContent = `${diagnostic.path ? `${diagnostic.path}: ` : ""}${uiText(diagnostic.message)}`;
        diagnostics.append(item);
    }
    if (diagnostics.childElementCount) {
        const label = document.createElement("p");
        label.textContent = uiText("Omissions and unsupported data:");
        container.append(label, diagnostics);
    }

    googleImportPreview = {
        source,
        revision: data.revision,
        draftGeneration,
        count: data.profiles.length,
    };
    $("google-import-apply").disabled = !data.profiles.length || data.revision !== policyRevision;
}

function renderGoogleSelectorImportPreview(data, source, draftGeneration) {
    const container = $("google-selector-import-preview-result");
    container.replaceChildren();
    const profiles = data.profiles ?? [];
    const rules = data.siteRules ?? [];
    const hasPrecedence = typeof data.googleSiteRulesOverrideContext === "boolean";
    const heading = document.createElement("p");
    heading.textContent = uiText`${profiles.length} eligible persona(s), ${rules.length} site selector(s)${hasPrecedence ? `, and ${data.googleSiteRulesOverrideContext ? uiText("site-over-context precedence enabled") : uiText("site-over-context precedence disabled")}` : ""} can be appended to the current policy.`;
    container.append(heading);
    if (profiles.length) {
        const list = document.createElement("ul");
        for (const profile of profiles) {
            const item = document.createElement("li");
            item.textContent = `${profile.mode === "append" && profile.appendWithSpace ? uiText("Space-separated suffix") : uiText("Replacement")} — ${profile.label}: ${profile.userAgent || uiText("(empty User-Agent)")}`;
            list.append(item);
        }
        container.append(list);
    }
    if (rules.length) {
        const list = document.createElement("ul");
        for (const rule of rules) {
            const item = document.createElement("li");
            const selector = rule.matchKind === "hostPath" ? rule.hostPattern : rule.selector;
            item.textContent = uiText`Imported priority ${rule.order}: ${rule.matchKind}: ${selector} → ${rule.profileId}`;
            list.append(item);
        }
        container.append(list);
    }
    const diagnostics = document.createElement("ul");
    for (const diagnostic of data.diagnostics ?? []) {
        const item = document.createElement("li");
        item.textContent = `${diagnostic.path ? `${diagnostic.path}: ` : ""}${uiText(diagnostic.message)}`;
        diagnostics.append(item);
    }
    if (diagnostics.childElementCount) {
        const label = document.createElement("p");
        label.textContent = uiText("Unsupported or normalized source data:");
        container.append(label, diagnostics);
    }
    const count = profiles.length + rules.length + (hasPrecedence ? 1 : 0);
    googleSelectorImportPreview = { source, revision: data.revision, draftGeneration, count };
    $("google-selector-import-apply").disabled = !count || data.revision !== policyRevision;
}

function exportGoogleCompatibleProfiles() {
    if (!configuration) {
        setStatus(uiText("Load the identity policy before exporting."), true);
        return;
    }

    const userAgents = [];
    const omissions = [];
    const maximumProfiles = 4096;
    const maximumOutputBytes = 4 * 1024 * 1024;
    let estimatedOutputBytes = 64;
    const seenUserAgents = new Set();
    const encoder = new TextEncoder();
    const validText = (value, maximumBytes, allowEmpty = false) => typeof value === "string"
        && (allowEmpty || value.length > 0)
        && value.length <= maximumBytes
        && encoder.encode(value).byteLength <= maximumBytes
        && !/[\u0000-\u001f\u007f]/u.test(value);
    for (const profile of configuration.profiles.slice(0, maximumProfiles)) {
        let reason = null;
        if (!validText(profile.id, 128) || !/^[a-z0-9][a-z0-9-]*$/.test(profile.id)) reason = uiText("The profile ID is invalid.");
        else if (!validText(profile.label, 256)) reason = uiText("The profile name is invalid or exceeds the native limit.");
        else if (!validText(profile.group, 128)) reason = uiText("The profile group is invalid or exceeds the native limit.");
        else if (profile.badge !== undefined && !validText(profile.badge, 128, true)) reason = uiText("The profile badge is invalid or exceeds the native limit.");
        else if (profile.mode !== "replace") reason = uiText("Only replacement profiles have equivalent Google behavior.");
        else if (!validText(profile.userAgent, 4096)) reason = uiText("The User-Agent is empty, contains forbidden controls, or exceeds the native limit.");
        else if (profile.userAgent.includes("${")) reason = uiText("Native User-Agent templates are not expanded by the target importer.");
        else if (profile.navigator || profile.compatibilityMode || profile.clientHints) reason = uiText("Google profiles cannot preserve this profile's navigator or Client Hints settings.");
        else if (seenUserAgents.has(profile.userAgent)) reason = uiText("The target importer collapses duplicate User-Agent strings; duplicate row omitted.");

        if (reason) {
            const label = validText(profile.label, 256) ? profile.label : validText(profile.id, 128) ? profile.id : uiText("Invalid profile");
            omissions.push({ label, reason });
            continue;
        }

        // Google 2.0.2's importJson requires title, ua_string and badge. A generated badge is display metadata only.
        const item = {
            title: profile.label,
            ua_string: profile.userAgent,
            badge: profile.badge || "LB",
            append_to_default_ua: false,
        };
        if (profile.group) item.group = profile.group;
        seenUserAgents.add(profile.userAgent);
        // JSON escaping can use six ASCII bytes for each UTF-16 code unit. Reserve that bound and
        // fixed object/array overhead before constructing the complete output string.
        const itemEstimate = 256 + Object.values(item).reduce((total, value) => total + String(value).length * 6, 0);
        if (itemEstimate > maximumOutputBytes - estimatedOutputBytes) {
            setStatus(uiText("The compatible Google export would exceed the 4 MiB output limit; no export was produced."), true);
            return;
        }
        estimatedOutputBytes += itemEstimate;
        userAgents.push(item);
    }

    if (configuration.profiles.length > maximumProfiles) {
        omissions.push({ label: uiText("Additional profiles"), reason: uiText("The 4096-profile export limit was reached.") });
    }
    const output = JSON.stringify({ UserAgents: userAgents }, null, 2);
    if (new TextEncoder().encode(output).byteLength > maximumOutputBytes) {
        setStatus(uiText("The compatible Google export exceeds the 4 MiB output limit; no export was produced."), true);
        return;
    }

    $("transfer").value = output;
    clearGoogleImportPreview();
    clearGoogleSelectorImportPreview();
    const result = $("google-export-result");
    result.replaceChildren();
    const summary = document.createElement("p");
    summary.textContent = uiText`Exported ${userAgents.length} replacement profile(s); omitted ${omissions.length}. Site rules and tab choices were not exported. Google may also skip User-Agent strings already present in its profile list.`;
    result.append(summary);
    if (omissions.length) {
        const list = document.createElement("ul");
        for (const omission of omissions.slice(0, 128)) {
            const item = document.createElement("li");
            item.textContent = `${omission.label}: ${omission.reason}`;
            list.append(item);
        }
        if (omissions.length > 128) {
            const item = document.createElement("li");
            item.textContent = uiText`${omissions.length - 128} additional omission(s) not listed.`;
            list.append(item);
        }
        result.append(list);
    }
    setStatus(userAgents.length ? uiText("Exported compatible Google JSON below; unsupported settings were omitted.") : uiText("No compatible profiles were exported."), !userAgents.length);
}

function exportGoogleSupportedConfiguration() {
    const result = $("google-supported-export-result");
    result.replaceChildren();
    sendRequest("exportGoogleSupportedConfiguration");
}

document.addEventListener("WebUILoaded", () => {
    document.addEventListener("input", () => {
        localDraftGeneration++;
        clearGoogleSelectorImportPreview();
        clearRayImportPreview();
        if (remotePolicyRequest || remotePolicyPreview) {
            clearRemotePolicyReview();
            setStatus(uiText("A local edit invalidated the remote review; current settings are unchanged."));
        }
    }, true);
    document.addEventListener("change", () => {
        localDraftGeneration++;
        clearGoogleSelectorImportPreview();
        clearRayImportPreview();
        if (remotePolicyRequest || remotePolicyPreview) {
            clearRemotePolicyReview();
            setStatus(uiText("A local edit invalidated the remote review; current settings are unchanged."));
        }
    }, true);
    $("reload-policy").addEventListener("click", () => {
        clearRemotePolicyReview();
        clearProfileForm();
        clearRuleForm();
        pendingStatus = uiText("Reloaded the current identity policy");
        load();
    });
    $("tab-select").addEventListener("change", () => {
        selectedTabId = Number($("tab-select").value);
        load();
    });
    $("tab-apply").addEventListener("click", () => {
        if (selectedTabId === null) return;
        const value = $("tab-profile").value;
        pendingStatus = uiText("Applied to the tab");
        sendRequest("setTabIdentity", {
            tabId: selectedTabId,
            action: value.startsWith("profile:") ? "profile" : value,
            profileId: value.startsWith("profile:") ? value.slice("profile:".length) : undefined,
            reload: true,
        });
    });
    $("default-profile").addEventListener("change", () => {
        const value = $("default-profile").value;
        if (value.startsWith("profile:")) configuration.defaultProfileId = value.slice("profile:".length);
        else delete configuration.defaultProfileId;
        save(uiText("Default identity saved"));
    });
    $("selector-mode").addEventListener("change", () => {
        configuration.selectorMode = $("selector-mode").value;
        save(uiText("Site selection mode saved"));
    });
    $("blacklist-hosts").addEventListener("change", () => {
        configuration.blacklistHosts = parseCommaList($("blacklist-hosts").value);
        save(uiText("Blacklist hosts saved"));
    });
    $("whitelist-hosts").addEventListener("change", () => {
        configuration.whitelistHosts = parseCommaList($("whitelist-hosts").value);
        save(uiText("Whitelist hosts saved"));
    });
    $("protected-url-keywords").addEventListener("change", () => {
        configuration.protectedUrlKeywords = $("protected-url-keywords").value.split(/\n/).map(value => value.trim()).filter(Boolean);
        save(uiText("Protected URL keywords saved"));
    });
    $("custom-pool-save").addEventListener("click", saveCustomPoolFromForm);
    $("custom-pool-clear").addEventListener("click", clearCustomPoolForm);
    $("custom-fallback-profiles").addEventListener("change", () => {
        configuration.customFallbackProfileIds = selectedProfileIds($("custom-fallback-profiles"));
        save(uiText("Custom fallback profiles saved"));
    });
    $("rotate-custom-pools").addEventListener("click", () => {
        if (pendingRequest) {
            setStatus(uiText("Wait for the current identity request to finish before rotating pools."), true);
            return;
        }
        pendingStatus = uiText("Rotated pool choices for future documents");
        sendRequest("rotateIdentityPools");
    });
    $("reset-global-identity").addEventListener("click", () => {
        if (!window.confirm(uiText("Reset the global/default selector to the native identity? Named profiles, site rules, custom host groups, protected URL keywords, and temporary tab overrides will be kept."))) return;
        delete configuration.defaultProfileId;
        configuration.selectorMode = "structured";
        configuration.blacklistHosts = [];
        configuration.whitelistHosts = [];
        configuration.customFallbackProfileIds = [];
        save(uiText("Reset global/default identity; named profiles and site rules were kept"));
    });
    $("clear-tab-identity-overrides").addEventListener("click", () => {
        if (pendingRequest) {
            setStatus(uiText("Wait for the current identity request to finish before clearing tab overrides."), true);
            return;
        }
        if (!window.confirm(uiText("Clear every temporary tab identity choice in this browsing session? Existing documents keep the identity they already loaded with."))) return;
        pendingStatus = uiText("Cleared temporary tab identity choices");
        sendRequest("clearAllTabIdentityOverrides");
    });
    $("site-precedence").addEventListener("change", () => {
        configuration.googleSiteRulesOverrideContext = $("site-precedence").checked;
        save(uiText("Precedence saved"));
    });
    $("rule-save").addEventListener("click", saveRuleFromForm);
    $("rule-cancel").addEventListener("click", clearRuleForm);
    $("rule-match-kind").addEventListener("change", updateRuleMatchVisibility);
    updateRuleMatchVisibility();
    $("profile-save").addEventListener("click", saveProfileFromForm);
    $("profile-cancel").addEventListener("click", clearProfileForm);
    $("profile-mode").addEventListener("change", () => {
        const mode = $("profile-mode").value;
        let clearedOverrides = false;
        if (mode !== "append")
            $("profile-append-space").checked = false;
        if (mode === "native" || mode === "empty") {
            const hadOverrides = navigatorScalarEditors.some(([, inputId]) => $(`${inputId}-state`).value !== "default");
            if (hadOverrides) {
                clearNavigatorScalarEditors();
                clearedOverrides = true;
            }
        }
        updateProfileModeVisibility();
        if (clearedOverrides)
            $("profile-mode-note").textContent = uiText("Scalar navigator overrides were cleared from this draft because Native and empty-string modes cannot carry them.");
    });
    $("profile-ua").addEventListener("input", updateProfileModeVisibility);
    $("profile-append-space").addEventListener("change", updateProfileModeVisibility);
    for (const [, inputId] of navigatorScalarEditors)
        $(`${inputId}-state`).addEventListener("change", () => updateNavigatorScalarVisibility(inputId));
    $("profile-hints").addEventListener("change", updateHintsVisibility);
    $("profile-search").addEventListener("input", renderProfiles);
    $("preview-run").addEventListener("click", () => {
        sendRequest("previewIdentity", { url: $("preview-url").value.trim(), tabId: selectedTabId ?? 0 });
    });
    $("export").addEventListener("click", () => sendRequest("exportIdentityConfiguration"));
    $("import").addEventListener("click", () => {
        clearRemotePolicyReview();
        if (!Number.isSafeInteger(policyRevision)) {
            setStatus(uiText("Reload the identity policy before importing."), true);
            return;
        }
        pendingStatus = uiText("Imported");
        sendRequest("importIdentityConfiguration", { json: $("transfer").value, expectedRevision: policyRevision, tabId: selectedTabId ?? 0 }, { changesDraft: true });
    });
    $("transfer").addEventListener("input", clearGoogleImportPreview);
    $("transfer").addEventListener("input", clearGoogleSelectorImportPreview);
    $("transfer").addEventListener("input", clearRayImportPreview);
    $("transfer").addEventListener("input", clearRayBackupSettingsPreview);
    $("google-import-preview").addEventListener("click", () => {
        const source = $("transfer").value;
        clearGoogleImportPreview();
        const requestId = sendRequest("previewGoogleIdentityImport", { json: source, tabId: selectedTabId ?? 0 });
        if (requestId !== null)
            pendingRequest.source = source;
    });
    $("google-import-apply").addEventListener("click", () => {
        clearRemotePolicyReview();
        const preview = googleImportPreview;
        if (!preview || preview.source !== $("transfer").value || preview.draftGeneration !== localDraftGeneration || preview.revision !== policyRevision || preview.count === 0) {
            clearGoogleImportPreview();
            setStatus(uiText("Preview the current Google JSON again before applying it."), true);
            return;
        }
        const message = uiText`Append ${preview.count} supported replacement or space-separated suffix profile(s) to the current policy? Existing profiles, rules, defaults, and settings will be preserved. Unsupported entries will be omitted.`;
        if (!window.confirm(message)) return;
        pendingStatus = uiText`Appended ${preview.count} Google profile(s)`;
        sendRequest("applyGoogleIdentityImport", { json: preview.source, expectedRevision: preview.revision, tabId: selectedTabId ?? 0 }, { changesDraft: true });
        clearGoogleImportPreview();
    });
    $("google-selector-import-preview").addEventListener("click", () => {
        const source = $("transfer").value;
        clearGoogleSelectorImportPreview();
        const requestId = sendRequest("previewGoogleSelectorImport", { json: source, tabId: selectedTabId ?? 0 });
        if (requestId !== null)
            pendingRequest.source = source;
    });
    $("google-selector-import-apply").addEventListener("click", () => {
        const preview = googleSelectorImportPreview;
        if (!preview || preview.source !== $("transfer").value || preview.draftGeneration !== localDraftGeneration || preview.revision !== policyRevision || preview.count === 0) {
            clearGoogleSelectorImportPreview();
            setStatus(uiText("Preview the current Google selector JSON again before applying it."), true);
            return;
        }
        if (!window.confirm(uiText`Apply the reviewed Google selector proposal (${preview.count} profile, selector, or precedence change(s)) while preserving the rest of the current policy?`)) return;
        pendingStatus = uiText("Applied the reviewed Google permanent selectors and eligible personas");
        sendRequest("applyGoogleSelectorImport", { json: preview.source, expectedRevision: preview.revision, tabId: selectedTabId ?? 0 }, { changesDraft: true });
        clearGoogleSelectorImportPreview();
    });
    $("ray-import-preview").addEventListener("click", () => {
        const source = $("transfer").value;
        clearRayImportPreview();
        const requestId = sendRequest("previewRayIdentityImport", { json: source, tabId: selectedTabId ?? 0 });
        if (requestId !== null) pendingRequest.source = source;
    });
    $("ray-settings-preview").addEventListener("click", () => {
        const source = $("transfer").value;
        clearRayBackupSettingsPreview();
        const requestId = sendRequest("previewRayBackupSettings", { json: source, tabId: selectedTabId ?? 0 });
        if (requestId !== null) pendingRequest.source = source;
    });
    $("ray-settings-apply").addEventListener("click", () => {
        const preview = rayBackupSettingsPreview;
        if (!preview || preview.source !== $("transfer").value || preview.draftGeneration !== localDraftGeneration || preview.revision !== policyRevision || !preview.hasChanges) {
            clearRayBackupSettingsPreview();
            setStatus(uiText("Preview this exact Ray settings backup again before applying it."), true);
            return;
        }
        pendingStatus = uiText("Applied the reviewed supported Ray settings while preserving unrelated native policy");
        sendRequest("applyRayBackupSettings", { json: preview.source, expectedRevision: preview.revision, tabId: selectedTabId ?? 0 }, { changesDraft: true });
        clearRayBackupSettingsPreview();
    });
    $("ray-supported-export").addEventListener("click", () => sendRequest("exportRaySupportedBackup"));
    $("ray-import-apply").addEventListener("click", () => {
        const preview = rayImportPreview;
        if (!preview || preview.source !== $("transfer").value || preview.draftGeneration !== localDraftGeneration || preview.revision !== policyRevision || preview.count === 0) {
            clearRayImportPreview();
            setStatus(uiText("Preview the current Ray backup again before applying it."), true);
            return;
        }
        pendingStatus = uiText`Appended ${preview.count} Ray persona(s)`;
        sendRequest("applyRayIdentityImport", { json: preview.source, expectedRevision: preview.revision, tabId: selectedTabId ?? 0 }, { changesDraft: true });
        clearRayImportPreview();
    });
    $("google-export").addEventListener("click", exportGoogleCompatibleProfiles);
    $("google-supported-export").addEventListener("click", exportGoogleSupportedConfiguration);
    $("remote-source-save").addEventListener("click", () => {
        if (!Number.isSafeInteger(remoteSourceGeneration)) {
            setStatus(uiText("Reload the identity page before saving remote source settings."), true);
            return;
        }
        const endpoint = $("remote-source-endpoint").value.trim();
        const automaticRefresh = $("remote-source-automatic").checked;
        if (automaticRefresh && !endpoint) {
            $("remote-source-status").textContent = uiText("Enter an endpoint before enabling automatic refresh.");
            return;
        }
        $("remote-source-save").disabled = true;
        sendRequest("saveIdentityRemoteSourceSettings", {
            endpoint,
            format: $("remote-source-format").value,
            automaticRefresh,
            generation: remoteSourceGeneration,
            tabId: selectedTabId ?? 0,
        });
    });
    $("remote-policy-fetch").addEventListener("click", beginRemotePolicyFetch);
    $("remote-policy-cancel").addEventListener("click", cancelRemotePolicyFetch);
    $("remote-policy-apply").addEventListener("click", applyRemotePolicyReview);
    updateProfileModeVisibility();
    load();
});

document.addEventListener("WebUIMessage", event => {
    const { name, data } = event.detail;
    if (name === "identityRemotePreview") {
        const request = remotePolicyRequest;
        if (!request || data.requestId !== request.requestId) return;
        if (request.draftGeneration !== localDraftGeneration || request.endpoint !== $("remote-policy-endpoint").value.trim()
            || request.format !== $("remote-policy-format").value || data.format !== request.format
            || data.draftGeneration !== request.draftGeneration || data.endpoint !== request.endpoint || data.revision !== policyRevision) {
            clearRemotePolicyReview();
            setStatus(uiText("The policy changed while the endpoint was loading. Fetch again to review the current policy."), true);
            return;
        }
        remotePolicyRequest = null;
        if (data.hasChanges === false) {
            remotePolicyPreview = null;
            const summary = document.createElement("p");
            summary.textContent = data.format === "ray-preferences"
                ? uiText("No supported Ray settings changed the current policy. Nothing was applied.")
                : uiText("This native policy matches the current policy. Nothing was applied.");
            const exact = document.createElement("details");
            const exactSummary = document.createElement("summary");
            exactSummary.textContent = uiText("Review the unchanged proposed native policy");
            const exactValues = document.createElement("pre");
            exactValues.textContent = JSON.stringify(data.proposedConfiguration, null, 2);
            exact.append(exactSummary, exactValues);
            const contents = [summary, exact];
            if (data.diagnostics?.length) {
                const heading = document.createElement("p");
                heading.textContent = uiText("Unapplied Ray fields:");
                const diagnostics = document.createElement("ul");
                for (const diagnostic of data.diagnostics) {
                    const row = document.createElement("li");
                    row.textContent = `${diagnostic.path ? `${diagnostic.path}: ` : ""}${uiText(diagnostic.message)}`;
                    diagnostics.append(row);
                }
                contents.push(heading, diagnostics);
            }
            $("remote-policy-preview").replaceChildren(...contents);
            $("remote-policy-apply").disabled = true;
            $("remote-policy-cancel").disabled = true;
            $("remote-policy-fetch").disabled = false;
            setStatus(uiText("No supported Ray settings changed; current settings are unchanged."));
            return;
        }
        remotePolicyPreview = {
            token: data.token,
            endpoint: data.endpoint,
            format: data.format,
            draftGeneration: data.draftGeneration,
            revision: data.revision,
            proposedConfiguration: data.proposedConfiguration,
            diagnostics: data.diagnostics ?? [],
            appendedProfileCount: data.appendedProfileCount ?? 0,
            profileCount: data.profileCount,
            ruleCount: data.ruleCount,
            selectorMode: data.selectorMode,
            customPoolCount: data.customPoolCount,
            protectedKeywordCount: data.protectedKeywordCount,
            defaultLabel: data.defaultLabel,
        };
        const summary = document.createElement("p");
        const formatLabel = data.format === "ray-preferences" ? uiText("Ray preferences merge") : uiText("Native policy replacement");
        summary.textContent = uiText`Review ready: ${formatLabel}; ${data.profileCount} profile(s), ${data.ruleCount} site rule(s), ${data.customPoolCount} host pool(s), ${data.protectedKeywordCount} protected URL keyword(s), selector mode ${data.selectorMode}, default “${data.defaultLabel}”. No changes have been made yet.`;
        const exact = document.createElement("details");
        const exactSummary = document.createElement("summary");
        exactSummary.textContent = uiText("Review the complete proposed native identity policy");
        const exactValues = document.createElement("pre");
        exactValues.textContent = JSON.stringify(data.proposedConfiguration, null, 2);
        exact.append(exactSummary, exactValues);
        const contents = [summary, exact];
        if (data.diagnostics?.length) {
            const heading = document.createElement("p");
            heading.textContent = uiText("Unapplied or semantically different Ray fields:");
            const diagnostics = document.createElement("ul");
            for (const diagnostic of data.diagnostics) {
                const row = document.createElement("li");
                row.textContent = `${diagnostic.path ? `${diagnostic.path}: ` : ""}${uiText(diagnostic.message)}`;
                diagnostics.append(row);
            }
            contents.push(heading, diagnostics);
        }
        $("remote-policy-preview").replaceChildren(...contents);
        $("remote-policy-apply").disabled = false;
        $("remote-policy-cancel").disabled = false;
        $("remote-policy-fetch").disabled = false;
        setStatus(uiText("Remote policy preview is ready; current settings are unchanged."));
        return;
    }
    if (name === "identityError" && remotePolicyRequest && data.requestId === remotePolicyRequest.requestId) {
        remotePolicyRequest = null;
        $("remote-policy-fetch").disabled = false;
        $("remote-policy-cancel").disabled = true;
        $("remote-policy-apply").disabled = true;
        $("remote-policy-preview").replaceChildren();
        setStatus(uiText`Could not fetch a remote policy: ${data.message}. Current settings are unchanged.`, true);
        return;
    }
    if (name === "identityPoolChoices") {
        if (!pendingRequest || data.requestId !== pendingRequest.requestId || pendingRequest.name !== "rotateIdentityPools") return;
        pendingRequest = null;
        renderCustomPools({ customPoolChoices: data.choices ?? [] });
        setStatus(pendingStatus ?? uiText("Rotated custom pool choices for future documents"));
        pendingStatus = null;
        return;
    }
    if (name === "identityTabOverridesCleared") {
        if (!pendingRequest || data.requestId !== pendingRequest.requestId || pendingRequest.name !== "clearAllTabIdentityOverrides") return;
        pendingRequest = null;
        for (const tab of tabs) {
            delete tab.override;
            delete tab.overrideProfileId;
        }
        const tab = tabs.find(item => item.tabId === selectedTabId);
        profileOptions($("tab-profile"), { includeDefault: true, value: tab ? selectedProfileValue(tab.override, tab.overrideProfileId) : "default" });
        setStatus(pendingStatus ?? uiText("Cleared temporary tab identity choices"));
        pendingStatus = null;
        return;
    }
    if (name === "identityState") {
        if (!pendingRequest || data.requestId !== pendingRequest.requestId) return;
        const request = pendingRequest;
        pendingRequest = null;
        if (Number.isSafeInteger(data.revision)) policyRevision = Math.max(policyRevision ?? 0, data.revision);
        if (googleImportPreview && googleImportPreview.revision !== policyRevision)
            clearGoogleImportPreview();
        if (googleSelectorImportPreview && googleSelectorImportPreview.revision !== policyRevision)
            clearGoogleSelectorImportPreview();
        if (rayImportPreview && rayImportPreview.revision !== policyRevision)
            clearRayImportPreview();
        if (rayBackupSettingsPreview && rayBackupSettingsPreview.revision !== policyRevision)
            clearRayBackupSettingsPreview();
        if (request.draftGeneration !== localDraftGeneration) {
            if (pendingStatus) setStatus(uiText`${pendingStatus}; newer local edits are still unsaved.`);
            pendingStatus = null;
            return;
        }
        render(data);
        renderRemoteSource(data.remoteSource);
        $("identity-controls").disabled = false;
        const appliedRemotePolicy = remotePolicyPreview?.applyRequestId === request.requestId;
        if (appliedRemotePolicy) {
            const appliedFormat = remotePolicyPreview.format;
            clearRemotePolicyReview({ cancel: false });
            pendingStatus = appliedFormat === "ray-preferences"
                ? uiText("Applied the reviewed remote Ray preferences.")
                : uiText("Applied the reviewed remote identity policy.");
        }
        if (pendingStatus) setStatus(pendingStatus);
        else if ($("status").textContent === uiText("Loading identity policy…")) setStatus("");
        pendingStatus = null;
    } else if (name === "identityError") {
        if (!pendingRequest || data.requestId !== pendingRequest.requestId) return;
        const request = pendingRequest;
        pendingRequest = null;
        pendingStatus = null;
        if (request.name === "saveIdentityRemoteSourceSettings")
            $("remote-source-save").disabled = remoteSourcePrivate;
        if (Number.isSafeInteger(data.currentRevision)) policyRevision = Math.max(policyRevision ?? 0, data.currentRevision);
        if (remotePolicyPreview?.applyRequestId === request.requestId) {
            clearRemotePolicyReview({ cancel: false });
            $("identity-controls").disabled = false;
        }
        clearGoogleImportPreview();
        clearGoogleSelectorImportPreview();
        clearRayImportPreview();
        if (data.operation === "load") {
            $("identity-controls").disabled = true;
            setStatus(uiText`Could not load the identity policy: ${data.message}. Use “Reload policy and discard local edits” to try again.`, true);
        } else {
            setStatus(uiText`Could not ${data.operation}: ${data.message}`, true);
        }
    } else if (name === "identityPreview") {
        if (!pendingRequest || data.requestId !== pendingRequest.requestId) return;
        pendingRequest = null;
        renderDiagnostics($("preview"), data);
    } else if (name === "identityGoogleImportPreview") {
        if (!pendingRequest || data.requestId !== pendingRequest.requestId) return;
        const request = pendingRequest;
        pendingRequest = null;
        if (request.draftGeneration !== localDraftGeneration || request.source !== $("transfer").value) return;
        if (Number.isSafeInteger(data.revision)) policyRevision = Math.max(policyRevision ?? 0, data.revision);
        renderGoogleImportPreview(data, request.source, request.draftGeneration);
        setStatus(data.profiles.length ? uiText("Google JSON preview is ready; no policy changes have been made.") : uiText("Preview found no supported profiles; no policy changes have been made."), !data.profiles.length);
    } else if (name === "identityGoogleSelectorImportPreview") {
        if (!pendingRequest || data.requestId !== pendingRequest.requestId) return;
        const request = pendingRequest;
        pendingRequest = null;
        if (request.draftGeneration !== localDraftGeneration || request.source !== $("transfer").value) return;
        if (Number.isSafeInteger(data.revision)) policyRevision = Math.max(policyRevision ?? 0, data.revision);
        renderGoogleSelectorImportPreview(data, request.source, request.draftGeneration);
        const count = (data.profiles?.length ?? 0) + (data.siteRules?.length ?? 0) + (typeof data.googleSiteRulesOverrideContext === "boolean" ? 1 : 0);
        setStatus(count ? uiText("Google permanent-selector preview is ready; no policy changes have been made.") : uiText("Preview found no supported personas or selectors; no policy changes have been made."), !count);
    } else if (name === "identityRayBackupSettingsPreview") {
        if (!pendingRequest || data.requestId !== pendingRequest.requestId) return;
        const request = pendingRequest;
        pendingRequest = null;
        if (request.draftGeneration !== localDraftGeneration || request.source !== $("transfer").value) return;
        if (Number.isSafeInteger(data.revision)) policyRevision = Math.max(policyRevision ?? 0, data.revision);
        renderRayBackupSettingsPreview(data, request.source, request.draftGeneration);
        setStatus(uiText("Ray settings preview is ready; no policy changes have been made."));
    } else if (name === "identityRaySupportedExport") {
        if (!pendingRequest || data.requestId !== pendingRequest.requestId) return;
        pendingRequest = null;
        let parsed;
        try { parsed = JSON.parse(data.json); } catch (error) { setStatus(uiText`The native Ray export was not valid JSON: ${String(error)}`, true); return; }
        $("transfer").value = JSON.stringify(parsed, null, 2);
        clearGoogleImportPreview(); clearGoogleSelectorImportPreview(); clearRayImportPreview(); clearRayBackupSettingsPreview();
        const result = $("ray-supported-export-result"); result.replaceChildren();
        const summary = document.createElement("p");
        summary.textContent = uiText`Exported ${data.profileCount} profile(s) and ${data.selectorCount} selector(s); ${data.diagnostics.length} limitation(s) are listed.`;
        result.append(summary);
        if (data.diagnostics.length) {
            const list = document.createElement("ul");
            for (const diagnostic of data.diagnostics.slice(0, 128)) { const item = document.createElement("li"); item.textContent = `${diagnostic.path ? `${diagnostic.path}: ` : ""}${uiText(diagnostic.message)}`; list.append(item); }
            result.append(list);
        }
        setStatus(uiText("Exported the supported Ray backup fields below."));
    } else if (name === "identityRayImportPreview") {
        if (!pendingRequest || data.requestId !== pendingRequest.requestId) return;
        const request = pendingRequest;
        pendingRequest = null;
        if (request.draftGeneration !== localDraftGeneration || request.source !== $("transfer").value) return;
        if (Number.isSafeInteger(data.revision)) policyRevision = Math.max(policyRevision ?? 0, data.revision);
        renderRayImportPreview(data, request.source, request.draftGeneration);
        setStatus(data.profiles.length ? uiText("Ray backup preview is ready; no policy changes have been made.") : uiText("Preview found no supported personas; no policy changes have been made."), !data.profiles.length);
    } else if (name === "identityExport") {
        if (!pendingRequest || data.requestId !== pendingRequest.requestId) return;
        pendingRequest = null;
        $("transfer").value = JSON.stringify(JSON.parse(data.json), null, 2);
        clearGoogleImportPreview();
        clearGoogleSelectorImportPreview();
        clearRayImportPreview();
        setStatus(uiText("Exported the identity policy below."));
    } else if (name === "identityGoogleSupportedExport") {
        if (!pendingRequest || data.requestId !== pendingRequest.requestId) return;
        pendingRequest = null;
        let parsed;
        try {
            parsed = JSON.parse(data.json);
        } catch (error) {
            setStatus(uiText`The native Google export was not valid JSON: ${String(error)}`, true);
            return;
        }
        $("transfer").value = JSON.stringify(parsed, null, 2);
        clearGoogleImportPreview();
        clearGoogleSelectorImportPreview();
        clearRayImportPreview();
        const result = $("google-supported-export-result");
        result.replaceChildren();
        const summary = document.createElement("p");
        summary.textContent = uiText`Exported ${data.profileCount} profile(s) and ${data.selectorCount} permanent selector(s); ${data.diagnostics.length} limitation(s) are listed.`;
        result.append(summary);
        if (data.diagnostics.length) {
            const list = document.createElement("ul");
            for (const diagnostic of data.diagnostics.slice(0, 128)) {
                const item = document.createElement("li");
                item.textContent = `${diagnostic.path ? `${diagnostic.path}: ` : ""}${uiText(diagnostic.message)}`;
                list.append(item);
            }
            if (data.diagnostics.length > 128) {
                const item = document.createElement("li");
                item.textContent = uiText`${data.diagnostics.length - 128} additional limitation(s) not listed.`;
                list.append(item);
            }
            result.append(list);
        }
        setStatus(uiText("Exported the supported native policy as Google JSON; review listed omissions."));
    }
});
