const panel = document.querySelector("#force-dark-controls");
const summaryState = document.querySelector("#force-dark-summary-state");
const statusNode = document.querySelector("#force-dark-controls-status");
const masterEnabled = document.querySelector("#enable-force-dark");
const themeControls = document.querySelector("#force-dark-theme-controls");
const themeBackgroundControl = document.querySelector("#force-dark-background-control");
const siteControls = document.querySelector("#force-dark-site-controls");
const automationControls = document.querySelector("#force-dark-automation-controls");
const localFixes = document.querySelector("#force-dark-local-fixes");
const customStylesheet = document.querySelector("#force-dark-custom-stylesheet");
const presetsList = document.querySelector("#force-dark-presets-list");
const profilesList = document.querySelector("#force-dark-profiles-list");
const profilePreset = document.querySelector("#force-dark-profile-preset");
const siteContext = new URLSearchParams(location.search).get("site") || "";
const LOCAL_FIX_LABELS = [
    ["darkSites", uiText("Dark site rules")],
    ["detector", uiText("Dark theme detector rules")],
    ["dynamic", uiText("Dynamic theme rules")],
    ["inversion", uiText("Inversion rules")],
    ["static", uiText("Static theme rules")],
];

let CONTENT = {};
let OPTIONS = {};
let DATA_STATUS = {};
let lastOptionsRequest = "";
let optionRequestSequence = 0;
let latestOptionRequestSequence = 0;
let validatedOptionSequence = 0;
let VALIDATED_OPTIONS = {};
const pendingOptionRequests = new Map();
const pendingThemeDraftSaves = new Map();
const pendingStylesheetSaves = new Map();
let lastLocalFixRequest = "";
let lastResetOptionsRequest = "";
let lastImportRequest = "";
let lastApplyRequest = "";
let lastSiteRequest = "";
let activeProfileIndex = -1;
let activeProfileTheme = null;
let activePresetIndex = -1;
let activePresetTheme = null;
let renderedSchemeCatalog = "";
let requestSequence = 0;

const nextRequestId = prefix => `${prefix}-${Date.now()}-${++requestSequence}`;
const clone = value => structuredClone(value);
const getPath = (object, path) => path.split(".").reduce((current, part) => current?.[part], object);
const setPath = (object, path, value) => {
    const parts = path.split(".");
    let current = object;
    for (const part of parts.slice(0, -1)) {
        if (!current[part] || typeof current[part] !== "object") current[part] = {};
        current = current[part];
    }
    current[parts.at(-1)] = value;
};
const textFromList = value => Array.isArray(value) ? value.join("\n") : "";
const listFromText = value => value.split(/\r?\n/).map(line => line.trim()).filter(Boolean);
const validColor = value => /^#[0-9a-f]{6}$/i.test(value || "");
const schemeName = value => value || "Default";
const activeThemeDraft = () => activeProfileTheme || activePresetTheme;
const hasActiveThemeDraft = () => activeProfileIndex >= 0 || activePresetIndex >= 0;
const isThemeDraftSavePending = (kind, index) => [...pendingThemeDraftSaves.values()].some(item => item.kind === kind && item.index === index);

function syncThemeColorControl(path, value) {
    const row = themeControls.querySelector(`[data-force-dark-path="${path}"]`);
    if (!row) return;
    const inputs = row.querySelectorAll("input");
    if (inputs.length < 2) return;
    inputs[0].value = validColor(value) ? value : "#000000";
    inputs[1].value = value || "";
}

function syncThemeSelectControl(path, value) {
    const select = themeControls.querySelector(`[data-force-dark-path="${path}"] select`);
    if (select && [...select.options].some(option => option.value === value))
        select.value = value;
}

function report(message, isError = false) {
    statusNode.textContent = uiText(message || "");
    statusNode.classList.toggle("error", isError);
}

function saveOptions(message = "", groups = null, metadata = {}) {
    lastOptionsRequest = nextRequestId("options");
    report(message || uiText("Saving website appearance settings…"));
    const patch = {};
    const groupNames = typeof groups === "string" ? [groups] : (groups || Object.keys(OPTIONS));
    for (const key of groupNames)
        if (Object.hasOwn(OPTIONS, key)) patch[key] = clone(OPTIONS[key]);
    const requestSequence = ++optionRequestSequence;
    latestOptionRequestSequence = requestSequence;
    pendingOptionRequests.set(lastOptionsRequest, requestSequence);
    if (metadata.draftSave) pendingThemeDraftSaves.set(lastOptionsRequest, metadata.draftSave);
    if (Object.hasOwn(metadata, "stylesheetValue")) pendingStylesheetSaves.set(lastOptionsRequest, metadata.stylesheetValue);
    ladybird.sendMessage("setForceDarkOptions", { requestId: lastOptionsRequest, options: patch });
    renderSummaryState();
    evaluateCurrentSite();
    return lastOptionsRequest;
}

function saveLocalFixes() {
    const fixes = {};
    for (const [key] of LOCAL_FIX_LABELS)
        fixes[key] = OPTIONS.localFixes?.[key] || "";
    lastLocalFixRequest = nextRequestId("fixes");
    const requestSequence = ++optionRequestSequence;
    latestOptionRequestSequence = requestSequence;
    pendingOptionRequests.set(lastLocalFixRequest, requestSequence);
    report(uiText("Saving local compatibility rules…"));
    ladybird.sendMessage("setForceDarkLocalFixes", { requestId: lastLocalFixRequest, fixes });
}

function createField(definition, schemes = {}) {
    const { path, label, description, type = "text", min, max, step, options } = definition;
    const row = document.createElement("div");
    row.className = "force-dark-field";
    row.dataset.forceDarkPath = path;
    const labelNode = document.createElement("label");
    labelNode.textContent = label;
    labelNode.htmlFor = `fd-${path.replaceAll(".", "-")}`;
    row.append(labelNode);
    let input;

    const fieldValue = () => path.startsWith("theme.") && activeThemeDraft()
        ? getPath(activeThemeDraft(), path.slice("theme.".length))
        : getPath(OPTIONS, path);
    const commit = value => {
        if (path.startsWith("theme.")) {
            const property = path.slice("theme.".length);
            const theme = activeThemeDraft() || OPTIONS.theme;
            setPath(theme, property, value);
            if (property === "engine") {
                renderThemeFields(DATA_STATUS.schemes || {});
                updateDynamicOnlyControls(themeControls);
            }
            let schemePath = null;
            if (property === "darkSchemeBackgroundColor" || property === "darkSchemeTextColor")
                schemePath = "darkColorScheme";
            else if (property === "lightSchemeBackgroundColor" || property === "lightSchemeTextColor")
                schemePath = "lightColorScheme";
            if (schemePath) {
                setPath(theme, schemePath, "Default");
                syncThemeSelectControl(`theme.${schemePath}`, "Default");
            }
            if (activeThemeDraft()) {
                report(uiText("Unsaved theme draft. Choose Save theme on its row to store it."));
                return;
            }
            saveOptions("", "theme");
            return;
        }
        setPath(OPTIONS, path, value);
        saveOptions("", path.split(".")[0]);
    };
    const commitScheme = value => {
        const paletteNamePath = path.slice("theme.".length);
        const theme = activeThemeDraft() || OPTIONS.theme;
        setPath(theme, paletteNamePath, value);
        const isDark = paletteNamePath === "darkColorScheme";
        const colors = (isDark ? schemes?.dark : schemes?.light)?.[value];
        if (colors) {
            const backgroundPath = `theme.${isDark ? "dark" : "light"}SchemeBackgroundColor`;
            const textPath = `theme.${isDark ? "dark" : "light"}SchemeTextColor`;
            setPath(theme, backgroundPath.slice("theme.".length), colors.backgroundColor);
            setPath(theme, textPath.slice("theme.".length), colors.textColor);
            syncThemeColorControl(backgroundPath, colors.backgroundColor);
            syncThemeColorControl(textPath, colors.textColor);
        }
        if (activeThemeDraft()) {
            report(uiText("Unsaved theme draft. Choose Save theme on its row to store it."));
            return;
        }
        saveOptions("", "theme");
    };

    if (type === "boolean") {
        input = document.createElement("input");
        input.type = "checkbox";
        input.setAttribute("switch", "");
        input.id = labelNode.htmlFor;
        input.checked = fieldValue() === true;
        input.addEventListener("change", () => commit(input.checked));
    } else if (type === "select" || type === "scheme") {
        input = document.createElement("select");
        input.id = labelNode.htmlFor;
        const palette = path === "theme.darkColorScheme" ? schemes?.dark : schemes?.light;
        const values = type === "scheme" ? Object.keys(palette || {}) : options;
        for (const choice of values || []) {
            const option = document.createElement("option");
            if (type === "scheme" && palette?.[choice]) {
                option.dataset.backgroundColor = palette[choice].backgroundColor || "";
                option.dataset.textColor = palette[choice].textColor || "";
            }
            if (typeof choice === "object") {
                option.value = String(choice.value);
                option.textContent = choice.label;
            } else {
                option.value = String(choice);
                option.textContent = uiText(choice);
            }
            input.append(option);
        }
        const current = fieldValue();
        const currentValue = type === "scheme" ? schemeName(current) : String(current ?? "");
        if (![...input.options].some(option => option.value === currentValue))
            input.append(new Option(currentValue, currentValue));
        input.value = currentValue;
        input.addEventListener("change", () => type === "scheme"
            ? commitScheme(input.value)
            : commit(type === "select" && definition.numeric ? Number(input.value) : input.value));
    } else if (type === "range") {
        const pair = document.createElement("div");
        pair.className = "force-dark-range-pair";
        const range = document.createElement("input");
        range.type = "range";
        range.min = String(min);
        range.max = String(max);
        range.step = String(step);
        range.id = labelNode.htmlFor;
        const number = document.createElement("input");
        number.type = "number";
        number.min = String(min);
        number.max = String(max);
        number.step = String(step);
        number.setAttribute("aria-label", uiText`${label} value`);
        const current = Number(fieldValue() ?? definition.defaultValue ?? min);
        range.value = String(current);
        number.value = String(current);
        range.addEventListener("input", () => { number.value = range.value; });
        range.addEventListener("change", () => commit(Number(range.value)));
        number.addEventListener("change", () => {
            const value = Number(number.value);
            if (!Number.isFinite(value)) return;
            const clamped = Math.min(max, Math.max(min, value));
            range.value = String(clamped);
            number.value = String(clamped);
            commit(clamped);
        });
        pair.append(range, number);
        input = pair;
    } else if (type === "color") {
        const pair = document.createElement("div");
        pair.className = "force-dark-range-pair";
        const colorInput = document.createElement("input");
        colorInput.type = "color";
        colorInput.id = labelNode.htmlFor;
        const text = document.createElement("input");
        text.type = "text";
        text.maxLength = 7;
        text.setAttribute("aria-label", uiText`${label} hex value`);
        const value = fieldValue() || definition.defaultValue || "#000000";
        colorInput.value = validColor(value) ? value : definition.defaultValue || "#000000";
        text.value = value;
        colorInput.addEventListener("input", () => { text.value = colorInput.value; });
        colorInput.addEventListener("change", () => commit(colorInput.value.toLowerCase()));
        text.addEventListener("change", () => {
            const value = text.value.trim();
            if (value === "" || value === "auto") {
                commit("");
                return;
            }
            if (!validColor(value)) {
                text.value = fieldValue() || "";
                return;
            }
            colorInput.value = value;
            commit(value.toLowerCase());
        });
        pair.append(colorInput, text);
        input = pair;
    } else if (type === "patterns") {
        input = document.createElement("textarea");
        input.id = labelNode.htmlFor;
        input.maxLength = 1024 * 2048;
        input.rows = 3;
        input.value = textFromList(fieldValue());
        input.placeholder = uiText("One URL pattern per line");
        input.addEventListener("change", () => commit(listFromText(input.value)));
    } else if (type === "textarea") {
        input = document.createElement("textarea");
        input.id = labelNode.htmlFor;
        input.rows = definition.rows || 3;
        input.maxLength = definition.maxLength || 4096;
        input.value = String(fieldValue() ?? "");
        input.addEventListener("change", () => commit(input.value));
    } else {
        input = document.createElement("input");
        input.type = type === "number" ? "number" : "text";
        input.id = labelNode.htmlFor;
        input.maxLength = definition.maxLength || 128;
        if (min !== undefined) input.min = String(min);
        if (max !== undefined) input.max = String(max);
        if (step !== undefined) input.step = String(step);
        input.value = String(fieldValue() ?? definition.defaultValue ?? "");
        input.placeholder = definition.placeholder || "";
        input.addEventListener("change", () => {
            if (type === "number") {
                if (definition.nullable && input.value.trim() === "") {
                    commit(null);
                    return;
                }
                const value = Number(input.value);
                if (!Number.isFinite(value)) return;
                commit(Math.min(max ?? Number.MAX_SAFE_INTEGER, Math.max(min ?? 0, value)));
            } else {
                commit(input.value);
            }
        });
    }
    row.append(input);
    if (definition.dynamicOnly) {
        row.dataset.dynamicOnly = "true";
        row.classList.add("force-dark-dynamic-only");
    }
    if (definition.nativeUnavailable) {
        row.classList.add("force-dark-unavailable-control");
        row.setAttribute("aria-disabled", "true");
        if (input.matches?.("input,select,textarea,button"))
            input.disabled = true;
        else
            input.querySelectorAll("input,select,textarea,button").forEach(control => { control.disabled = true; });
    }
    if (description) {
        const note = document.createElement("p");
        note.className = "description";
        note.textContent = description;
        row.append(note);
    }
    return row;
}

const themeFields = [
    { path: "theme.engine", label: uiText("Engine"), type: "select", options: [{ value: "dynamicTheme", label: uiText("Dynamic — adapts to page colors") }, { value: "staticTheme", label: uiText("Static — applies site compatibility rules") }, { value: "cssFilter", label: uiText("CSS filters — fast overall transform") }, { value: "svgFilter", label: uiText("SVG filter — vector-based transformation") }], description: uiText("All four engines use native rendering; none starts an addon or page script.") },
    { path: "theme.mode", label: uiText("Mode"), type: "select", numeric: true, options: [{ value: 0, label: uiText("Light") }, { value: 1, label: uiText("Dark") }], description: uiText("The requested color scheme for transformed pages.") },
    { path: "theme.brightness", label: uiText("Brightness"), type: "range", min: 0, max: 200, step: 1, defaultValue: 100 },
    { path: "theme.contrast", label: uiText("Contrast"), type: "range", min: 0, max: 200, step: 1, defaultValue: 100 },
    { path: "theme.grayscale", label: uiText("Grayscale"), type: "range", min: 0, max: 100, step: 1, defaultValue: 0 },
    { path: "theme.sepia", label: uiText("Sepia"), type: "range", min: 0, max: 100, step: 1, defaultValue: 0 },
    { path: "theme.useFont", label: uiText("Use custom page font"), type: "boolean", description: uiText("Code and icon fonts keep their authored family.") },
    { path: "theme.fontFamily", label: uiText("Page font family"), type: "text", maxLength: 128, defaultValue: "Comic Clank", placeholder: "Comic Clank" },
    { path: "theme.textStroke", label: uiText("Text stroke"), type: "range", min: 0, max: 2, step: 0.1, defaultValue: 0 },
    { path: "theme.darkSchemeBackgroundColor", label: uiText("Dark page background"), type: "color", defaultValue: "#191a1e", dynamicOnly: true },
    { path: "theme.darkSchemeTextColor", label: uiText("Dark page text"), type: "color", defaultValue: "#fff4d6", dynamicOnly: true },
    { path: "theme.lightSchemeBackgroundColor", label: uiText("Light page background"), type: "color", defaultValue: "#f3eedb", dynamicOnly: true },
    { path: "theme.lightSchemeTextColor", label: uiText("Light page text"), type: "color", defaultValue: "#17202a", dynamicOnly: true },
    { path: "theme.scrollbarColor", label: uiText("Scrollbar color"), type: "color", defaultValue: "#808080", dynamicOnly: true, description: uiText("Available with Dynamic native painting.") },
    { path: "theme.selectionColor", label: uiText("Selection color"), type: "color", defaultValue: "#808080", dynamicOnly: true, description: uiText("Available with Dynamic native painting.") },
    { path: "theme.styleSystemControls", label: uiText("Style form controls"), type: "boolean", dynamicOnly: true },
    { path: "theme.darkColorScheme", label: uiText("Dark color-scheme palette"), type: "scheme", dynamicOnly: true },
    { path: "theme.lightColorScheme", label: uiText("Light color-scheme palette"), type: "scheme", dynamicOnly: true },
];
function renderThemeFields(schemes) {
    renderFields(themeControls, themeFields, schemes);
    renderFields(themeBackgroundControl, [{
        path: "theme.useBrowserBackground",
        label: uiText("Use theme background on darkened websites"),
        type: "boolean",
        description: uiText("Replace the solid page color with your browser pattern. Choose and enable a pattern in Browser-page backgrounds."),
    }], schemes);
}

function updateDynamicOnlyControls(container = themeControls) {
    const engine = activeThemeDraft()?.engine || OPTIONS.theme?.engine || "dynamicTheme";
    const available = engine === "dynamicTheme";
    for (const row of container.querySelectorAll(".force-dark-field[data-dynamic-only='true']")) {
        const controls = row.querySelectorAll("input,select,textarea,button");
        for (const control of controls) control.disabled = !available;
        row.setAttribute("aria-disabled", String(!available));
        let note = row.querySelector(".force-dark-capability-note");
        if (!available && !note) {
            note = document.createElement("p");
            note.className = "description force-dark-capability-note";
            note.textContent = uiText("This native paint option is used by the Dynamic engine.");
            row.append(note);
        } else if (available && note) {
            note.remove();
        }
    }
}

const siteFields = [
    { path: "enabledByDefault", label: uiText("Enable by default"), type: "boolean" },
    { path: "detectDarkTheme", label: uiText("Keep websites’ own dark themes"), type: "boolean", description: uiText("Skip known dark sites and pages detected as dark. Turn off to apply your appearance to those pages too.") },
    { path: "enableForPDF", label: uiText("Enable in the PDF viewer"), type: "boolean" },
    { path: "enableForFilePages", label: uiText("Enable for local file pages"), type: "boolean" },
    { path: "enabledFor", label: uiText("Enabled site patterns"), type: "patterns", description: uiText("Patterns are evaluated by native URL matching, one per line.") },
    { path: "disabledFor", label: uiText("Disabled site patterns"), type: "patterns" },
];
const automationFields = [
    { path: "automation.enabled", label: uiText("Enable scheduled appearance"), type: "boolean" },
    { path: "automation.mode", label: uiText("Schedule source"), type: "select", options: ["none", "system", "time", "location"] },
    { path: "automation.behavior", label: uiText("Schedule behavior"), type: "select", options: ["OnOff", "Scheme"] },
    { path: "time.activation", label: uiText("Activate at"), type: "text", maxLength: 5, placeholder: "18:00" },
    { path: "time.deactivation", label: uiText("Deactivate at"), type: "text", maxLength: 5, placeholder: "09:00" },
    { path: "location.latitude", label: uiText("Latitude"), type: "number", min: -90, max: 90, step: 0.000001, nullable: true },
    { path: "location.longitude", label: uiText("Longitude"), type: "number", min: -180, max: 180, step: 0.000001, nullable: true },
    { path: "changeBrowserTheme", label: uiText("Link browser theme to schedule"), type: "boolean", description: uiText("Changes the browser theme only when requested by this schedule.") },
    { path: "updates.automatic", label: uiText("Check compatibility data automatically"), type: "boolean", description: uiText("On by default. Pulls Dark Reader site fixes on the interval below so broken sites improve without reinstalling.") },
    { path: "updates.intervalDays", label: uiText("Update interval (days)"), type: "number", min: 0, max: 30, step: 1, help: uiText("Use 0 for hourly checks (default) or 1–30 for days. Requires background networking.") },
];

function renderFields(container, definitions, schemes) {
    container.replaceChildren(...definitions.map(definition => createField(definition, schemes)));
}

function makeLocalFixEditors() {
    localFixes.replaceChildren();
    for (const [key, label] of LOCAL_FIX_LABELS) {
        const details = document.createElement("details");
        const summary = document.createElement("summary");
        summary.textContent = label;
        const textarea = document.createElement("textarea");
        textarea.rows = 5;
        textarea.maxLength = 524288;
        textarea.value = OPTIONS.localFixes?.[key] || "";
        textarea.setAttribute("aria-label", uiText`${label} local data`);
        textarea.addEventListener("change", () => {
            const fixes = { ...(OPTIONS.localFixes || {}) };
            fixes[key] = textarea.value;
            const totalBytes = new TextEncoder().encode(Object.values(fixes).join("\n")).length;
            if (totalBytes > 2 * 1024 * 1024) {
                report(uiText("Local compatibility rules exceed the combined 2 MiB limit."), true);
                textarea.value = OPTIONS.localFixes?.[key] || "";
                return;
            }
            OPTIONS.localFixes = fixes;
            saveLocalFixes();
        });
        details.append(summary, textarea);
        localFixes.append(details);
    }
}

function renderPresets() {
    const presets = Array.isArray(OPTIONS.presets) ? OPTIONS.presets : [];
    presetsList.replaceChildren();
    profilePreset.replaceChildren(new Option(uiText("Current theme"), ""));
    for (let index = 0; index < presets.length; ++index) {
        const preset = presets[index];
        profilePreset.append(new Option(preset.name || uiText("Unnamed preset"), preset.id));
        const row = document.createElement("div");
        row.className = "force-dark-preset-row";
        const name = document.createElement("input");
        name.type = "text";
        name.maxLength = 128;
        name.value = preset.name || "";
        name.setAttribute("aria-label", uiText("Preset name"));
        const patterns = document.createElement("textarea");
        patterns.rows = 2;
        patterns.maxLength = 128 * 2048;
        patterns.value = textFromList(preset.urls);
        patterns.placeholder = uiText("One URL pattern per line");
        patterns.setAttribute("aria-label", uiText("Preset URL patterns"));
        const actions = document.createElement("div");
        actions.className = "force-dark-preset-actions";
        const saveDetails = document.createElement("button");
        saveDetails.type = "button";
        saveDetails.className = "secondary-button";
        saveDetails.textContent = uiText("Save details");
        saveDetails.disabled = hasActiveThemeDraft();
        saveDetails.addEventListener("click", () => {
            const updatedName = name.value.trim();
            if (!updatedName) { report(uiText("Enter a name for this preset."), true); name.focus(); return; }
            const urls = listFromText(patterns.value);
            if (urls.length > 128 || urls.some(url => new TextEncoder().encode(url).length > 2048)) {
                report(uiText("A preset can contain up to 128 URL patterns, each no longer than 2048 bytes."), true);
                return;
            }
            preset.name = updatedName;
            preset.urls = urls;
            OPTIONS.presets = presets;
            saveOptions(uiText("Saved preset details."), "presets");
            renderPresets();
            renderProfiles();
        });
        const editTheme = document.createElement("button");
        editTheme.type = "button";
        editTheme.className = "secondary-button";
        editTheme.textContent = activePresetIndex === index ? uiText("Save theme") : uiText("Edit theme");
        editTheme.disabled = (hasActiveThemeDraft() && activePresetIndex !== index) || isThemeDraftSavePending("preset", index);
        editTheme.addEventListener("click", () => {
            if (activePresetIndex === index) {
                const savedTheme = clone(activePresetTheme);
                preset.theme = savedTheme;
                OPTIONS.presets = presets;
                saveOptions(uiText("Saving preset theme…"), "presets", { draftSave: { kind: "preset", index, theme: savedTheme } });
                renderPresets();
            } else {
                activePresetIndex = index;
                activePresetTheme = clone(preset.theme || OPTIONS.theme);
                renderThemeFields(DATA_STATUS.schemes || {});
                updateDynamicOnlyControls(themeControls);
                customStylesheet.value = activePresetTheme.stylesheet || "";
                renderPresets();
                renderProfiles();
                report(uiText("Editing this preset’s theme only. Save or cancel the draft in its row."));
            }
        });
        const cancel = document.createElement("button");
        cancel.type = "button";
        cancel.className = "secondary-button";
        cancel.textContent = uiText("Cancel");
        cancel.hidden = activePresetIndex !== index;
        cancel.disabled = isThemeDraftSavePending("preset", index);
        cancel.addEventListener("click", () => {
            activePresetTheme = null;
            activePresetIndex = -1;
            renderAll();
            report(uiText("Preset theme edit cancelled."));
        });
        const apply = document.createElement("button");
        apply.type = "button";
        apply.className = "secondary-button";
        apply.textContent = uiText("Apply theme");
        apply.disabled = hasActiveThemeDraft();
        apply.addEventListener("click", () => {
            OPTIONS.theme = clone(preset.theme);
            saveOptions(uiText`Applied preset “${preset.name}”.`, "theme");
            renderAll();
        });
        const remove = document.createElement("button");
        remove.type = "button";
        remove.className = "secondary-button";
        remove.textContent = uiText("Remove");
        remove.disabled = hasActiveThemeDraft();
        remove.addEventListener("click", () => {
            OPTIONS.presets = presets.filter(item => item.id !== preset.id);
            OPTIONS.customThemes = (OPTIONS.customThemes || []).map(profile => {
                if (profile.presetId !== preset.id) return profile;
                const updated = { ...profile };
                delete updated.presetId;
                return updated;
            });
            saveOptions("", ["presets", "customThemes"]);
            renderPresets();
            renderProfiles();
        });
        name.disabled = patterns.disabled = hasActiveThemeDraft();
        actions.append(saveDetails, editTheme, cancel, apply, remove);
        row.append(name, patterns, actions);
        presetsList.append(row);
    }
}

function renderProfiles() {
    const profiles = Array.isArray(OPTIONS.customThemes) ? OPTIONS.customThemes : [];
    profilesList.replaceChildren();
    for (let index = 0; index < profiles.length; ++index) {
        const profile = profiles[index];
        const row = document.createElement("div");
        row.className = "force-dark-profile-row";
        const pattern = document.createElement("textarea");
        pattern.rows = 2;
        pattern.maxLength = 2048;
        pattern.value = textFromList(profile.url);
        pattern.placeholder = uiText("One URL pattern per line");
        pattern.setAttribute("aria-label", uiText("Site profile URL pattern"));
        const preset = document.createElement("select");
        preset.append(new Option(uiText("Custom theme"), ""));
        for (const item of OPTIONS.presets || []) preset.append(new Option(item.name, item.id));
        preset.value = profile.presetId || "";
        const edit = document.createElement("button");
        edit.type = "button";
        edit.className = "secondary-button";
        edit.textContent = activeProfileIndex === index ? uiText("Save theme") : uiText("Edit theme");
        edit.disabled = (activeProfileIndex >= 0 && activeProfileIndex !== index) || activePresetIndex >= 0 || isThemeDraftSavePending("profile", index);
        edit.addEventListener("click", () => {
            if (activeProfileIndex === index) {
                const savedTheme = clone(activeProfileTheme);
                profile.theme = savedTheme;
                OPTIONS.customThemes = profiles;
                saveOptions(uiText("Saving site-profile theme…"), "customThemes", { draftSave: { kind: "profile", index, theme: savedTheme } });
                renderProfiles();
            } else {
                activeProfileIndex = index;
                activeProfileTheme = clone(profile.theme || OPTIONS.theme);
                renderThemeFields(DATA_STATUS.schemes || {});
                updateDynamicOnlyControls(themeControls);
                customStylesheet.value = activeProfileTheme.stylesheet || "";
                renderProfiles();
                report(uiText("Editing this profile only. Save or cancel the draft in its row."));
            }
        });
        const cancel = document.createElement("button");
        cancel.type = "button";
        cancel.className = "secondary-button";
        cancel.textContent = uiText("Cancel");
        cancel.hidden = activeProfileIndex !== index;
        cancel.disabled = isThemeDraftSavePending("profile", index);
        cancel.addEventListener("click", () => {
            activeProfileTheme = null;
            activeProfileIndex = -1;
            renderAll();
            report(uiText("Site-profile theme edit cancelled."));
        });
        const remove = document.createElement("button");
        remove.type = "button";
        remove.className = "secondary-button";
        remove.textContent = uiText("Remove");
        remove.addEventListener("click", () => {
            OPTIONS.customThemes = profiles.filter((_, candidate) => candidate !== index);
            activeProfileIndex = -1;
            saveOptions("", "customThemes");
            renderProfiles();
        });
        pattern.disabled = hasActiveThemeDraft();
        preset.disabled = hasActiveThemeDraft();
        remove.disabled = hasActiveThemeDraft();
        pattern.addEventListener("change", () => {
            profile.url = listFromText(pattern.value);
            OPTIONS.customThemes = profiles;
            saveOptions("", "customThemes");
        });
        preset.addEventListener("change", () => {
            profile.presetId = preset.value || undefined;
            if (preset.value) {
                const selected = (OPTIONS.presets || []).find(item => item.id === preset.value);
                if (selected) profile.theme = clone(selected.theme);
            }
            OPTIONS.customThemes = profiles;
            saveOptions("", "customThemes");
        });
        row.append(pattern, preset, edit, cancel, remove);
        profilesList.append(row);
    }
}

function updateSchemes(status = DATA_STATUS) {
    const schemes = status?.schemes || {};
    renderThemeFields(schemes);
    renderFields(siteControls, siteFields, schemes);
    renderFields(automationControls, automationFields, schemes);
    updateDynamicOnlyControls(themeControls);
    makeLocalFixEditors();
    renderPresets();
    renderProfiles();
}

function renderAll() {
    updateSchemes();
    customStylesheet.value = activeThemeDraft()?.stylesheet ?? OPTIONS.theme?.stylesheet ?? "";
    renderSummaryState();
    renderSiteContext();
}

function renderSummaryState() {
    const active = masterEnabled.checked;
    const source = DATA_STATUS.source ? ` · ${DATA_STATUS.source}` : "";
    summaryState.textContent = `${active ? uiText("On") : uiText("Off")}${source}`;
    summaryState.setAttribute("aria-label", `${active ? uiText("Force dark mode enabled") : uiText("Force dark mode disabled")}${source}`);
}

function formatDataStatus(status) {
    const state = status.state || "bundled";
    const source = status.source || "bundled";
    const updated = status.updatedAt ? new Date(status.updatedAt).toLocaleString(uiText.locale) : uiText("not yet updated");
    const checked = status.lastCheckedAt ? new Date(status.lastCheckedAt).toLocaleString(uiText.locale) : uiText("not checked");
    const accepted = Object.entries(status.counts || {}).map(([file, count]) => `${file}: ${count}`).join(" · ");
    let label = uiText`Compatibility data: ${state} (${source}); revision ${status.dataRevision ?? 0}; updated ${updated}; last checked ${checked}.`;
    if (accepted) label += uiText` Accepted: ${accepted}.`;
    if (status.error) label += ` ${status.error}`;
    return label;
}

function updateDataStatus(status) {
    DATA_STATUS = status || {};
    const statusText = formatDataStatus(DATA_STATUS);
    report(statusText, DATA_STATUS.state === "error");
    renderSummaryState();
    const schemeSignature = JSON.stringify(DATA_STATUS.schemes || {});
    if (OPTIONS && Object.keys(OPTIONS).length && schemeSignature !== renderedSchemeCatalog) {
        renderedSchemeCatalog = schemeSignature;
        renderThemeFields(DATA_STATUS.schemes || {});
        updateDynamicOnlyControls(themeControls);
    }
    evaluateCurrentSite();
}

function requestDataUpdate() {
    const requestId = nextRequestId("data");
    report(uiText("Checking for a compatibility data update…"));
    ladybird.sendMessage("updateForceDarkData", { requestId });
}

document.querySelector("#force-dark-reset-options").addEventListener("click", () => {
    if (!confirm(uiText("Reset Force Dark appearance options to their defaults? Your global and per-site legacy enable choices are kept."))) return;
    lastResetOptionsRequest = nextRequestId("reset-options");
    const requestSequence = ++optionRequestSequence;
    latestOptionRequestSequence = requestSequence;
    pendingOptionRequests.set(lastResetOptionsRequest, requestSequence);
    report(uiText("Resetting website appearance options…"));
    ladybird.sendMessage("resetForceDarkOptions", { requestId: lastResetOptionsRequest });
});

customStylesheet.addEventListener("change", () => {
    const value = customStylesheet.value;
    if (new TextEncoder().encode(value).length > 128 * 1024) {
        report(uiText("The custom stylesheet exceeds the 128 KiB limit."), true);
        customStylesheet.value = activeThemeDraft()?.stylesheet ?? OPTIONS.theme?.stylesheet ?? "";
        return;
    }
    if (activeThemeDraft()) {
        activeThemeDraft().stylesheet = value;
        report(uiText("Unsaved theme stylesheet draft. Choose Save theme on its row to store it."));
        return;
    }
    OPTIONS.theme.stylesheet = value;
    saveOptions("", "theme", { stylesheetValue: value });
});

document.querySelector("#force-dark-update-data").addEventListener("click", requestDataUpdate);
document.querySelector("#force-dark-reset-data").addEventListener("click", () => {
    if (!confirm(uiText("Restore the bundled compatibility data? This replaces the local compatibility lists and rules."))) return;
    const requestId = nextRequestId("reset-data");
    report(uiText("Restoring bundled compatibility data…"));
    ladybird.sendMessage("resetForceDarkData", { requestId });
});

document.querySelector("#force-dark-save-preset").addEventListener("click", () => {
    if (hasActiveThemeDraft()) { report(uiText("Save or cancel the open theme draft before creating a preset."), true); return; }
    const nameInput = document.querySelector("#force-dark-preset-name");
    const urlsInput = document.querySelector("#force-dark-preset-urls");
    const name = nameInput.value.trim();
    if (!name) { report(uiText("Enter a name for this preset."), true); nameInput.focus(); return; }
    const presets = Array.isArray(OPTIONS.presets) ? [...OPTIONS.presets] : [];
    if (presets.length >= 128) { report(uiText("The preset limit is 128."), true); return; }
    const id = globalThis.crypto?.randomUUID?.() || `preset-${Date.now()}-${++requestSequence}`;
    presets.push({ id, name, urls: listFromText(urlsInput.value), theme: clone(OPTIONS.theme) });
    OPTIONS.presets = presets;
    saveOptions(uiText("Preset saved."), "presets");
    nameInput.value = "";
    urlsInput.value = "";
    renderPresets();
    renderProfiles();
});

document.querySelector("#force-dark-add-profile").addEventListener("click", () => {
    if (hasActiveThemeDraft()) { report(uiText("Save or cancel the open theme draft before adding a profile."), true); return; }
    const input = document.querySelector("#force-dark-profile-url");
    const url = input.value.trim();
    if (!url) { report(uiText("Enter a URL pattern for this site profile."), true); input.focus(); return; }
    const profiles = Array.isArray(OPTIONS.customThemes) ? [...OPTIONS.customThemes] : [];
    if (profiles.length >= 128) { report(uiText("The site profile limit is 128."), true); return; }
    const presetId = profilePreset.value;
    const preset = (OPTIONS.presets || []).find(item => item.id === presetId);
    profiles.push({ url: [url], theme: clone(preset?.theme || OPTIONS.theme), ...(preset ? { presetId } : {}) });
    OPTIONS.customThemes = profiles;
    saveOptions(uiText("Site profile added."), "customThemes");
    input.value = "";
    renderProfiles();
});

function renderSiteContext() {
    const context = document.querySelector("#force-dark-site-context");
    const evaluation = document.querySelector("#force-dark-site-evaluation");
    const exportCss = document.querySelector("#force-dark-export-css");
    if (!siteContext) {
        context.hidden = true;
        evaluation.hidden = true;
        exportCss.hidden = true;
        return;
    }
    context.hidden = false;
    evaluation.hidden = false;
    exportCss.hidden = false;
    document.querySelector("#force-dark-site-summary").textContent = siteContext;
    const normalized = siteContext.replace(/\/$/, "");
    const inEnabled = (OPTIONS.enabledFor || []).includes(normalized);
    const inDisabled = (OPTIONS.disabledFor || []).includes(normalized);
    document.querySelector("#force-dark-site-enabled").textContent = inEnabled ? uiText("Remove from enabled sites") : uiText("Add to enabled sites");
    document.querySelector("#force-dark-site-disabled").textContent = inDisabled ? uiText("Remove from disabled sites") : uiText("Add to disabled sites");
    document.querySelector("#force-dark-profile-url").value ||= normalized;
    document.querySelector("#force-dark-site-enabled").onclick = () => updateSiteList("enabledFor", "disabledFor");
    document.querySelector("#force-dark-site-disabled").onclick = () => updateSiteList("disabledFor", "enabledFor");
}

function updateSiteList(target, opposite) {
    const normalized = siteContext.replace(/\/$/, "");
    const alreadyPresent = (OPTIONS[target] || []).includes(normalized);
    OPTIONS[target] = alreadyPresent ? (OPTIONS[target] || []).filter(value => value !== normalized) : [...new Set([...(OPTIONS[target] || []), normalized])];
    if (!alreadyPresent)
        OPTIONS[opposite] = (OPTIONS[opposite] || []).filter(value => value !== normalized);
    const message = target === "enabledFor"
        ? (alreadyPresent ? uiText`Removed ${normalized} from enabled sites.` : uiText`Added ${normalized} to enabled sites.`)
        : (alreadyPresent ? uiText`Removed ${normalized} from disabled sites.` : uiText`Added ${normalized} to disabled sites.`);
    saveOptions(message, [target, opposite]);
    renderSiteContext();
}

function renderSitePolicy(result) {
    const node = document.querySelector("#force-dark-site-evaluation-result");
    const theme = result.theme || {};
    const state = result.enabled ? uiText("requests a dark appearance") : uiText("does not request a dark appearance");
    const reason = result.reason ? uiText` Reason: ${result.reason}.` : "";
    node.textContent = uiText`Configured policy ${state}.${reason} Engine: ${theme.engine || OPTIONS.theme?.engine || "unknown"}; mode: ${theme.mode === 0 ? uiText("light") : uiText("dark")}.`;
}

function evaluateCurrentSite() {
    if (!siteContext) return;
    lastSiteRequest = nextRequestId("site-policy");
    const now = new Date();
    ladybird.sendMessage("evaluateForceDarkSite", {
        requestId: lastSiteRequest,
        url: siteContext,
        topURL: siteContext,
        isTopFrame: true,
        systemDark: globalThis.matchMedia?.("(prefers-color-scheme: dark)").matches ?? false,
        localMinutes: now.getHours() * 60 + now.getMinutes(),
        utcMillis: Date.now(),
        timezoneOffsetMinutes: -now.getTimezoneOffset(),
    });
}

function downloadText(filename, text, type = "application/json") {
    const blob = new Blob([text], { type });
    const url = URL.createObjectURL(blob);
    const link = document.createElement("a");
    link.href = url;
    link.download = filename;
    link.click();
    setTimeout(() => URL.revokeObjectURL(url), 1000);
}

document.querySelector("#force-dark-import").addEventListener("click", () => document.querySelector("#force-dark-import-file").click());
document.querySelector("#force-dark-import-file").addEventListener("change", async event => {
    const file = event.target.files?.[0];
    event.target.value = "";
    if (!file) return;
    if (file.size > 8 * 1024 * 1024) { report(uiText("Settings file exceeds the 8 MiB import limit."), true); return; }
    const text = await file.text();
    lastImportRequest = nextRequestId("import");
    report(uiText("Validating imported settings…"));
    ladybird.sendMessage("importForceDarkSettings", { requestId: lastImportRequest, text });
});
document.querySelector("#force-dark-export").addEventListener("click", () => {
    lastApplyRequest = nextRequestId("export");
    ladybird.sendMessage("exportForceDarkSettings", {
        requestId: lastApplyRequest,
        options: clone(OPTIONS),
        enabled: masterEnabled.checked,
        siteOverrides: CONTENT.forceDarkPerHost || {},
    });
});
document.querySelector("#force-dark-export-css").addEventListener("click", () => {
    if (!siteContext) return;
    lastApplyRequest = nextRequestId("export-css");
    ladybird.sendMessage("exportForceDarkStylesheet", { requestId: lastApplyRequest, url: siteContext, topURL: siteContext });
});

masterEnabled.addEventListener("change", () => {
    renderSummaryState();
    evaluateCurrentSite();
});
function placeBackgroundControl() {
    const slot = document.getElementById(panel.open ? "force-dark-background-panel-slot" : "force-dark-background-shortcut");
    if (themeBackgroundControl.parentElement !== slot) slot.append(themeBackgroundControl);
}
panel.addEventListener("toggle", () => {
    placeBackgroundControl();
    if (!panel.open && location.hash === "#force-dark-controls")
        history.replaceState(null, "", "#appearance");
});
function syncDeepLink() {
    if (location.hash === "#force-dark-controls") panel.open = true;
    placeBackgroundControl();
}
window.addEventListener("hashchange", syncDeepLink);
syncDeepLink();

function loadSettings(settings) {
    if (Object.hasOwn(settings, "forceDarkDataStatus")) {
        DATA_STATUS = settings.forceDarkDataStatus || DATA_STATUS;
        updateDataStatus(DATA_STATUS);
    }
    // SettingsUI sends partial loadSettings messages for unrelated controls such as browser appearance.
    // Keep the last full content snapshot unless this message actually contains content settings.
    if (!Object.hasOwn(settings, "content"))
        return;
    CONTENT = settings.content || {};
    OPTIONS = clone(CONTENT.forceDarkOptions || {});
    if (!OPTIONS.theme) OPTIONS.theme = {};
    VALIDATED_OPTIONS = clone(OPTIONS);
    validatedOptionSequence = ++optionRequestSequence;
    latestOptionRequestSequence = validatedOptionSequence;
    masterEnabled.checked = !!CONTENT.enableForceDark;
    activeProfileIndex = -1;
    activeProfileTheme = null;
    activePresetIndex = -1;
    activePresetTheme = null;
    renderedSchemeCatalog = JSON.stringify(DATA_STATUS.schemes || {});
    renderAll();
}

document.addEventListener("WebUIMessage", event => {
    const { name, data = {} } = event.detail;
    if (name === "loadSettings") {
        loadSettings(data);
    } else if (name === "forceDarkOptionsResult" && pendingOptionRequests.has(data.requestId)) {
        const requestSequence = pendingOptionRequests.get(data.requestId);
        const draftSave = pendingThemeDraftSaves.get(data.requestId);
        const stylesheetDraft = pendingStylesheetSaves.get(data.requestId);
        pendingOptionRequests.delete(data.requestId);
        pendingThemeDraftSaves.delete(data.requestId);
        pendingStylesheetSaves.delete(data.requestId);
        if (!data.ok || !data.options) {
            if (requestSequence === latestOptionRequestSequence) {
                OPTIONS = clone(VALIDATED_OPTIONS);
                renderAll();
                if (stylesheetDraft !== undefined && !hasActiveThemeDraft())
                    customStylesheet.value = stylesheetDraft;
                const fallbackError = draftSave
                    ? uiText("Website appearance settings were not saved. The last saved options were restored; your theme draft is still open for correction.")
                    : stylesheetDraft !== undefined
                        ? uiText("Website appearance settings were not saved. The last saved options were restored; your stylesheet edit is still shown for correction.")
                        : uiText("Website appearance settings were not saved; the last saved values were restored.");
                report(data.error || fallbackError, true);
            }
        } else {
            const isReset = data.requestId === lastResetOptionsRequest;
            const isLocalFix = data.requestId === lastLocalFixRequest;
            if (requestSequence >= validatedOptionSequence && data.options) {
                VALIDATED_OPTIONS = clone(data.options);
                validatedOptionSequence = requestSequence;
            }
            if (requestSequence === latestOptionRequestSequence) {
                OPTIONS = clone(VALIDATED_OPTIONS);
                if (draftSave) {
                    const sameDraft = draftSave.kind === "profile"
                        ? activeProfileIndex === draftSave.index && JSON.stringify(activeProfileTheme) === JSON.stringify(draftSave.theme)
                        : activePresetIndex === draftSave.index && JSON.stringify(activePresetTheme) === JSON.stringify(draftSave.theme);
                    if (sameDraft) {
                        if (draftSave.kind === "profile") { activeProfileIndex = -1; activeProfileTheme = null; }
                        else { activePresetIndex = -1; activePresetTheme = null; }
                    }
                }
                if (isReset) {
                    activeProfileIndex = -1;
                    activeProfileTheme = null;
                    activePresetIndex = -1;
                    activePresetTheme = null;
                    renderAll();
                    report(uiText("Website appearance options restored to defaults. Legacy enable choices were kept."));
                } else if (isLocalFix) {
                    renderAll();
                    report(uiText("Local compatibility rules saved."));
                } else {
                    renderAll();
                    report(uiText("Website appearance settings saved."));
                }
                evaluateCurrentSite();
            }
        }
    } else if (name === "forceDarkDataStatus") {
        updateDataStatus(data);
    } else if (name === "forceDarkSiteSummary" && data.requestId === lastSiteRequest && data.url === siteContext) {
        renderSitePolicy(data);
    } else if (name === "forceDarkImportResult" && data.requestId === lastImportRequest) {
        if (!data.ok) { report(data.error || uiText("Settings import could not be validated."), true); return; }
        const diagnostics = Array.isArray(data.diagnostics)
            ? data.diagnostics.slice(0, 8).map(item => (typeof item === "string" ? item : JSON.stringify(item)).slice(0, 500)).join("\n")
            : "";
        const presetCount = Array.isArray(data.options?.presets) ? data.options.presets.length : 0;
        const profileCount = Array.isArray(data.options?.customThemes) ? data.options.customThemes.length : 0;
        const overrideCount = data.siteOverrides && typeof data.siteOverrides === "object" ? Object.keys(data.siteOverrides).length : 0;
        const importDetails = [
            uiText`Options version: ${data.options?.version ?? 1}`,
            uiText`${presetCount} named presets; ${profileCount} site profiles; ${overrideCount} site overrides`,
            data.enabled === undefined ? uiText("Global enable choice is unchanged") : uiText`Global Force Dark: ${data.enabled ? uiText("on") : uiText("off")}`,
        ].join("\n");
        const summary = uiText`Import these website appearance settings?\n\n${importDetails}${diagnostics ? uiText`\n\nNotes:\n${diagnostics}` : ""}`;
        if (!confirm(summary)) { report(uiText("Settings import cancelled.")); return; }
        const requestId = data.requestId;
        lastApplyRequest = requestId;
        ladybird.sendMessage("applyForceDarkImport", { requestId, options: data.options, enabled: data.enabled, siteOverrides: data.siteOverrides });
        report(uiText("Applying imported settings…"));
    } else if (name === "forceDarkImportApplied" && data.requestId === lastApplyRequest) {
        if (!data.ok) report(data.error || uiText("Imported settings were not applied."), true);
        else { report(uiText("Imported settings applied.")); ladybird.sendMessage("loadCurrentSettings"); }
    } else if (name === "forceDarkSettingsExportResult" && data.requestId === lastApplyRequest) {
        if (!data.ok) { report(data.error || uiText("Settings export failed."), true); return; }
        downloadText("ladybird-website-appearance.json", data.text || "{}", "application/json");
        report(uiText("Settings exported."));
    } else if (name === "forceDarkStylesheetExportResult" && data.requestId === lastApplyRequest) {
        if (!data.ok) { report(data.error || uiText("Stylesheet export failed."), true); return; }
        downloadText("ladybird-site-appearance.css", data.text || "", "text/css");
        report(uiText("Site stylesheet exported."));
    }
});
