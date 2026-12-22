const enabledInput = document.querySelector("#gesture-enabled");
const rightButtonInput = document.querySelector("#gesture-right-enabled");
const altLeftInput = document.querySelector("#gesture-alt-left-enabled");
const rockerInput = document.querySelector("#gesture-rocker-enabled");
const thresholdInput = document.querySelector("#gesture-threshold");
const thresholdSlider = document.querySelector("#gesture-threshold-slider");
const thresholdValue = document.querySelector("#gesture-threshold-value");
const timeoutInput = document.querySelector("#gesture-timeout");
const bindingList = document.querySelector("#gesture-binding-list");
const wheelBindingList = document.querySelector("#gesture-wheel-list");
const advancedDetails = document.querySelector("#gesture-advanced");
const mappingOptions = document.querySelector("#gesture-mapping-options");
const bindingCommand = document.querySelector("#gesture-binding-command");
const bindingTrigger = document.querySelector("#gesture-binding-trigger");
const bindingSequence = document.querySelector("#gesture-binding-sequence");
const bindingOverLink = document.querySelector("#gesture-binding-over-link");
const previewPath = document.querySelector("#gesture-preview-path");
const previewDescription = document.querySelector("#gesture-preview-description");
const rockerLeft = document.querySelector("#gesture-rocker-left-command");
const rockerRight = document.querySelector("#gesture-rocker-right-command");
const jsonInput = document.querySelector("#gesture-json");
const importFileInput = document.querySelector("#gesture-import-file");
const status = document.querySelector("#gesture-status");
const applyButton = document.querySelector("#gesture-apply");
const recordPad = document.querySelector("#gesture-record-pad");
const recordPreview = document.querySelector("#gesture-record-preview");
const recordSave = document.querySelector("#gesture-record-save");
const resetDialog = document.querySelector("#gesture-reset-dialog");
const commandPicker = document.querySelector("#gesture-command-picker");
const commandSearch = document.querySelector("#gesture-command-search");
const commandList = document.querySelector("#gesture-command-list");
const commandStatus = document.querySelector("#gesture-command-status");
const commandDetail = document.querySelector("#gesture-command-detail");
const addBindingButton = document.querySelector("#gesture-add-binding");
const recordOpen = document.querySelector("#gesture-record-open");
const recordCancel = document.querySelector("#gesture-record-cancel");
const recordHint = document.querySelector("#gesture-record-hint");
const liveTrail = document.querySelector("#gesture-live-trail");

const MAX_CONFIG_BYTES = 64 * 1024;
const MAX_BINDINGS = 256;
const MAX_SEQUENCE_LENGTH = 16;
const DEFAULT_GESTURES = {
    version: 1,
    enabled: true,
    rightButtonEnabled: true,
    altLeftEnabled: false,
    rockerEnabled: true,
    threshold: 20,
    timeoutMs: 10000,
    bindings: [
        { trigger: "stroke", sequence: "L", overLink: false, command: "COMMAND_PAGE_BACK" },
        { trigger: "stroke", sequence: "R", overLink: false, command: "COMMAND_PAGE_FORWARD" },
        { trigger: "stroke", sequence: "D", overLink: false, command: "COMMAND_NEW_TAB" },
        { trigger: "stroke", sequence: "DU", overLink: false, command: "COMMAND_NEW_BACKGROUND_TAB" },
        { trigger: "stroke", sequence: "D", overLink: true, command: "COMMAND_NEW_TAB_LINK" },
        { trigger: "stroke", sequence: "DU", overLink: true, command: "COMMAND_NEW_BACKGROUND_TAB_LINK" },
        { trigger: "stroke", sequence: "DR", overLink: false, command: "COMMAND_CLOSE_TAB" },
        { trigger: "stroke", sequence: "UD", overLink: false, command: "COMMAND_PAGE_REFRESH" },
        { trigger: "stroke", sequence: "U", overLink: false, command: "COMMAND_STOP_PAGE" },
        { trigger: "stroke", sequence: "UR", overLink: false, command: "COMMAND_TAB_REOPEN_RECENTLY_CLOSED" },
        { trigger: "stroke", sequence: "LD", overLink: false, command: "COMMAND_PAGE_REWIND" },
        { trigger: "stroke", sequence: "RU", overLink: false, command: "COMMAND_PAGE_FAST_FORWARD" },
        { trigger: "rocker", sequence: "RL", overLink: false, command: "COMMAND_PAGE_BACK" },
        { trigger: "rocker", sequence: "LR", overLink: false, command: "COMMAND_PAGE_FORWARD" },
    ],
};

const cloneConfig = config => ({ ...config, bindings: config.bindings.map(binding => ({ ...binding })) });
let savedConfig = cloneConfig(DEFAULT_GESTURES);
let draft = cloneConfig(DEFAULT_GESTURES);
let selectedIndex = 0;
let revision = 0;
let pendingRevision = null;
let pendingConfig = null;
let dirty = false;
let hasLoadedSettings = false;
let recordPointerId = null;
let recordAnchor = null;
let recordedSequence = "";
let recordingIndex = null;
let recordingTarget = null;
let pendingNewMapping = null;
let commandCatalog = [];
let commandCatalogById = new Map();
let selectedCommandId = "";
let commandCatalogLoaded = false;
let recordArmed = false;
let recordPathPoints = [];

function showStatus(message, isError = false)
{
    status.textContent = message;
    status.setAttribute("role", isError ? "alert" : "status");
}

function validateConfig(config)
{
    if (!config || typeof config !== "object" || Array.isArray(config))
        return uiText("Gesture settings must be a JSON object.");
    if (config.version !== 1)
        return uiText("Unsupported gesture settings version.");
    for (const key of ["enabled", "rightButtonEnabled", "altLeftEnabled", "rockerEnabled"]) {
        if (typeof config[key] !== "boolean")
            return uiText`The ${key} setting must be a boolean.`;
    }
    if (!Number.isFinite(config.threshold) || config.threshold < 1 || config.threshold > 256)
        return uiText("Movement threshold must be between 1 and 256 logical pixels.");
    if (!Number.isInteger(config.timeoutMs) || config.timeoutMs < 1 || config.timeoutMs > 10000)
        return uiText("Gesture timeout must be between 1 and 10000 milliseconds.");
    if (!Array.isArray(config.bindings) || config.bindings.length > MAX_BINDINGS)
        return uiText("Gesture settings must contain at most 256 bindings.");

    const seen = new Set();
    for (let index = 0; index < config.bindings.length; ++index) {
        const binding = config.bindings[index];
        if (!binding || typeof binding !== "object")
            return uiText`Mapping ${index + 1} is malformed.`;
        if (!["stroke", "rocker", "wheel"].includes(binding.trigger))
            return uiText`Mapping ${index + 1} has an unknown trigger.`;
        if (typeof binding.sequence !== "string" || !binding.sequence || binding.sequence.length > MAX_SEQUENCE_LENGTH)
            return uiText`Mapping ${index + 1} has an invalid sequence.`;
        if (typeof binding.overLink !== "boolean")
            return uiText`Mapping ${index + 1} must specify whether it applies over links.`;
        if (typeof binding.command !== "string" || !/^[A-Z0-9_]{1,128}$/.test(binding.command))
            return uiText`Mapping ${index + 1} has an invalid command name.`;
        if (binding.trigger === "stroke" && !/^[RDLU]+$/.test(binding.sequence))
            return uiText`Stroke mapping ${index + 1} must use only R, D, L, and U.`;
        if (binding.trigger === "rocker" && (!["RL", "LR"].includes(binding.sequence) || binding.overLink))
            return uiText`Rocker mapping ${index + 1} must use a button order and cannot be link-specific.`;
        if (binding.trigger === "wheel" && !["wheel_up", "wheel_down", "wheel_left", "wheel_right"].includes(binding.sequence))
            return uiText`Wheel mapping ${index + 1} has an invalid direction.`;

        const key = `${binding.trigger}\u0000${binding.sequence}\u0000${binding.overLink}`;
        if (seen.has(key))
            return uiText`Mapping ${index + 1} conflicts with an earlier mapping.`;
        seen.add(key);
    }
    return null;
}

function markDirty(message = uiText("Unsaved gesture changes."))
{
    dirty = true;
    updateApplyButton();
    showStatus(validateConfig(draft) ?? message, validateConfig(draft) !== null);
}

function updateApplyButton()
{
    applyButton.disabled = pendingRevision !== null || !dirty || validateConfig(draft) !== null;
}

function commandLabel(command)
{
    return commandCatalogById.get(command)?.label ?? uiText`Unavailable command (${command})`;
}

function commandContextSummary(contexts)
{
    return contexts.map(context => context.replaceAll("-", " ")).join(" · ");
}

function renderCommandCatalog()
{
    commandList.replaceChildren();
    const terms = commandSearch.value.trim().toLocaleLowerCase().split(/\s+/).filter(Boolean);
    const matches = commandCatalog.filter(command => {
        const searchable = [command.id, command.label, command.category, command.description, ...command.contexts]
            .join(" ").toLocaleLowerCase();
        return terms.every(term => searchable.includes(term));
    });
    if (!matches.length) {
        const empty = document.createElement("p");
        empty.className = "description";
        empty.textContent = commandCatalogLoaded ? uiText("No commands match this search.") : uiText("Waiting for the browser command catalog…");
        commandList.appendChild(empty);
    }
    for (const command of matches) {
        const option = document.createElement("button");
        option.type = "button";
        option.className = "gesture-command-option";
        option.dataset.commandId = command.id;
        option.setAttribute("role", "option");
        option.setAttribute("aria-selected", String(command.id === selectedCommandId));
        option.disabled = recordingIndex !== null;
        const label = document.createElement("strong");
        label.textContent = command.label;
        const category = document.createElement("small");
        category.textContent = command.category;
        const context = document.createElement("span");
        context.className = "gesture-command-context";
        context.textContent = command.contexts.length ? uiText`Needs: ${commandContextSummary(command.contexts)}` : uiText("No additional page input");
        option.append(label, category, context);
        option.addEventListener("click", () => {
            selectedCommandId = command.id;
            if (commandPicker.open) {
                addBindingForCommand(command.id);
                return;
            }
            const context = command.contexts.length ? uiText` Needs: ${commandContextSummary(command.contexts)}.` : "";
            commandDetail.textContent = `${command.description}${context}`;
            renderCommandCatalog();
            showStatus(uiText`${command.label} selected.`);
        });
        commandList.appendChild(option);
    }
    addBindingButton.disabled = !commandCatalogLoaded || recordingIndex !== null;
    if (commandCatalogLoaded)
        commandStatus.textContent = uiText`${commandCatalog.length} available commands. Saved unknown commands remain visible and are not executable.`;
}

function loadBrowserCommands(data)
{
    if (!data || !Array.isArray(data.commands) || data.commands.length > 512) {
        commandCatalogLoaded = false;
        commandStatus.textContent = uiText("The browser command catalog could not be loaded.");
        renderCommandCatalog();
        return;
    }
    const next = [];
    const seen = new Set();
    for (const item of data.commands) {
        if (!item || typeof item.id !== "string" || !/^[A-Z0-9_]{1,128}$/.test(item.id)
            || typeof item.label !== "string" || item.label.length > 200
            || typeof item.category !== "string" || item.category.length > 100
            || typeof item.description !== "string" || item.description.length > 1000
            || !Array.isArray(item.contexts) || item.contexts.length > 16
            || item.contexts.some(context => typeof context !== "string" || context.length > 80)
            || seen.has(item.id))
            continue;
        seen.add(item.id);
        next.push({ id: item.id, label: uiText(item.label), category: uiText(item.category), description: uiText(item.description), contexts: [...item.contexts] });
    }
    commandCatalog = next;
    commandCatalogById = new Map(next.map(command => [command.id, command]));
    commandCatalogLoaded = true;
    if (!selectedCommandId || !commandCatalogById.has(selectedCommandId)) {
        const existing = draft.bindings[selectedIndex]?.command;
        selectedCommandId = commandCatalogById.has(existing) ? existing : next[0]?.id ?? "";
    }
    renderBindings();
    renderCommandCatalog();
}

function makeCommandOptions(select, selected)
{
    select.replaceChildren();
    for (const command of commandCatalog) {
        const option = document.createElement("option");
        option.value = command.id;
        option.textContent = `${command.category} · ${command.label}`;
        select.appendChild(option);
    }
    if (!commandCatalogById.has(selected)) {
        const option = document.createElement("option");
        option.value = selected;
        option.textContent = uiText`Unavailable; retained: ${selected}`;
        option.disabled = true;
        select.appendChild(option);
    }
    select.value = selected;
}

function triggerLabel(binding)
{
    if (binding.trigger === "rocker")
        return binding.sequence === "RL" ? uiText("Right then left") : uiText("Left then right");
    if (binding.trigger === "wheel")
        return uiText(binding.sequence.replace("wheel_", "Wheel "));
    return [...binding.sequence].map(direction => ({ R: uiText("Right"), L: uiText("Left"), U: uiText("Up"), D: uiText("Down") })[direction]).join(uiText(" then "));
}

function renderPath(target, binding)
{
    target.replaceChildren();
    const description = `${triggerLabel(binding)}${binding.overLink ? uiText(", over links") : ""}`;
    target.setAttribute("aria-label", description);
    if (binding.trigger !== "stroke") {
        const item = document.createElement("li");
        item.className = "gesture-preview-token gesture-preview-token-label";
        item.textContent = description;
        target.appendChild(item);
        return;
    }
    for (const direction of binding.sequence) {
        const item = document.createElement("li");
        item.className = "gesture-preview-token";
        item.textContent = ({ R: "→", L: "←", U: "↑", D: "↓" })[direction];
        item.setAttribute("aria-label", ({ R: uiText("Right"), L: uiText("Left"), U: uiText("Up"), D: uiText("Down") })[direction]);
        target.appendChild(item);
    }
}

function bindingSummary(binding)
{
    return `${commandLabel(binding.command)} — ${triggerLabel(binding)}${binding.overLink ? uiText(" (over links)") : ""}`;
}

function updateRockerBindings()
{
    if (cancelRecorderBeforeDraftMutation())
        return;
    for (const [sequence, command] of [["RL", rockerLeft.value], ["LR", rockerRight.value]]) {
        let binding = draft.bindings.find(item => item.trigger === "rocker" && item.sequence === sequence);
        if (!binding) {
            binding = { trigger: "rocker", sequence, overLink: false, command };
            draft.bindings.push(binding);
        } else {
            binding.command = command;
        }
    }
    markDirty();
    renderBindings();
}

function syncRockerControls()
{
    const left = draft.bindings.find(binding => binding.trigger === "rocker" && binding.sequence === "RL");
    const right = draft.bindings.find(binding => binding.trigger === "rocker" && binding.sequence === "LR");
    makeCommandOptions(rockerLeft, left?.command ?? "COMMAND_PAGE_BACK");
    makeCommandOptions(rockerRight, right?.command ?? "COMMAND_PAGE_FORWARD");
    rockerLeft.disabled = !rockerInput.checked;
    rockerRight.disabled = !rockerInput.checked;
}

function renderBindings()
{
    bindingList.replaceChildren();
    wheelBindingList.replaceChildren();
    if (draft.bindings.length === 0) {
        const empty = document.createElement("p");
        empty.className = "description";
        empty.textContent = uiText("No gesture mappings. Add one to begin.");
        bindingList.appendChild(empty);
        selectedIndex = -1;
        renderSelectedBinding();
        return;
    }
    selectedIndex = Math.max(0, Math.min(selectedIndex, draft.bindings.length - 1));
    if (!draft.bindings.some(binding => binding.trigger !== "wheel")) {
        const empty = document.createElement("p");
        empty.className = "description";
        empty.textContent = uiText("No stroke or rocker mappings. Add one to begin.");
        bindingList.appendChild(empty);
    }
    if (!draft.bindings.some(binding => binding.trigger === "wheel")) {
        const empty = document.createElement("p");
        empty.className = "description";
        empty.textContent = uiText("No wheel mappings. Add one here to configure a wheel command.");
        wheelBindingList.appendChild(empty);
    }
    draft.bindings.forEach((binding, index) => {
        const button = document.createElement("button");
        button.type = "button";
        button.className = "gesture-map-option";
        button.setAttribute("role", "option");
        button.setAttribute("aria-selected", String(index === selectedIndex));
        button.setAttribute("aria-label", bindingSummary(binding));
        const command = document.createElement("strong");
        command.textContent = commandLabel(binding.command);
        const sequence = document.createElement("span");
        sequence.className = "gesture-map-sequence";
        sequence.textContent = triggerLabel(binding) + (binding.overLink ? uiText(" · links") : "");
        button.append(command, sequence);
        button.addEventListener("click", () => {
            if (recordingIndex !== null) {
                closeRecorder(true);
                showStatus(uiText("Recording cancelled because a different mapping was selected."));
            }
            selectedIndex = index;
            selectedCommandId = binding.command;
            if (binding.trigger === "wheel")
                advancedDetails.open = true;
            renderBindings();
            showStatus(uiText("Mapping selected. Changes remain a draft until Apply."));
        });
        (binding.trigger === "wheel" ? wheelBindingList : bindingList).appendChild(button);
    });
    renderSelectedBinding();
    renderCommandCatalog();
}

function renderSelectedBinding()
{
    const binding = draft.bindings[selectedIndex];
    if (binding?.trigger === "wheel")
        advancedDetails.open = true;
    if (binding && binding.trigger !== "stroke")
        mappingOptions.open = true;
    const empty = !binding;
    for (const control of [bindingCommand, bindingTrigger, bindingSequence, bindingOverLink, recordOpen, recordCancel, document.querySelector("#gesture-mapping-remove")])
        control.disabled = empty;
    if (empty) {
        bindingCommand.replaceChildren();
        bindingSequence.replaceChildren();
        previewPath.replaceChildren();
        previewPath.dataset.sequence = "";
        previewDescription.textContent = uiText("Choose a mapping to preview its path.");
        recordPreview.textContent = uiText("Select a stroke gesture to preview its path.");
        recordHint.textContent = uiText("Select a stroke mapping to preview or edit its path");
        updateLiveTrail();
        commandDetail.textContent = selectedCommandId ? uiText("Selected command will be used for the next mapping.") : uiText("Choose a command from the list.");
        recordOpen.disabled = true;
        recordCancel.disabled = true;
        addBindingButton.disabled = !commandCatalogLoaded || recordingIndex !== null;
        renderCommandCatalog();
        return;
    }
    selectedCommandId = binding.command;
    makeCommandOptions(bindingCommand, binding.command);
    const descriptor = commandCatalogById.get(binding.command);
    commandDetail.textContent = descriptor
        ? `${descriptor.description}${descriptor.contexts.length ? uiText` Needs: ${commandContextSummary(descriptor.contexts)}.` : ""}`
        : uiText`This saved command is unavailable in this browser version and will be preserved but cannot be assigned or run.`;
    document.querySelector("#gesture-mapping-remove").disabled = false;
    bindingTrigger.value = binding.trigger;
    bindingOverLink.checked = binding.overLink;
    bindingSequence.replaceChildren();
    if (binding.trigger === "stroke") {
        bindingSequence.hidden = true;
    } else {
        bindingSequence.hidden = false;
        const values = binding.trigger === "rocker" ? [["RL", uiText("Right then left")], ["LR", uiText("Left then right")]]
            : [["wheel_up", uiText("Wheel up")], ["wheel_down", uiText("Wheel down")], ["wheel_left", uiText("Wheel left")], ["wheel_right", uiText("Wheel right")]];
        for (const [value, label] of values) {
            const option = document.createElement("option");
            option.value = value;
            option.textContent = label;
            bindingSequence.appendChild(option);
        }
        bindingSequence.value = binding.sequence;
    }
    renderPath(previewPath, binding);
    previewPath.dataset.sequence = binding.sequence;
    previewDescription.textContent = bindingSummary(binding);
    recordPreview.textContent = binding.trigger === "stroke"
        ? uiText`Previewing ${directionName(binding.sequence)}.`
        : uiText("Only stroke gestures have a drawable path preview.");
    recordHint.textContent = binding.trigger === "stroke" ? uiText("Selected path · use Edit path to redraw") : triggerLabel(binding);
    updateLiveTrail();
    recordOpen.disabled = binding.trigger !== "stroke";
    recordCancel.disabled = !recordArmed && !recordedSequence;
    syncRockerControls();
    renderCommandCatalog();
}

function renderConfig()
{
    enabledInput.checked = draft.enabled;
    rightButtonInput.checked = draft.rightButtonEnabled;
    altLeftInput.checked = draft.altLeftEnabled;
    rockerInput.checked = draft.rockerEnabled;
    thresholdInput.value = String(draft.threshold);
    thresholdSlider.value = String(draft.threshold);
    thresholdValue.textContent = String(draft.threshold);
    timeoutInput.value = String(draft.timeoutMs);
    renderBindings();
    syncRockerControls();
    updateApplyButton();
}

function loadGestureSettings(config)
{
    const error = validateConfig(config);
    if (error) {
        showStatus(uiText`Stored gesture settings are invalid: ${error}`, true);
        return;
    }
    const firstLoad = !hasLoadedSettings;
    const changed = JSON.stringify(savedConfig) !== JSON.stringify(config);
    savedConfig = cloneConfig(config);
    hasLoadedSettings = true;
    if (!dirty && pendingRevision === null && (firstLoad || changed)) {
        if (recordingIndex !== null)
            closeRecorder(true);
        draft = cloneConfig(config);
        renderConfig();
        showStatus(firstLoad ? uiText("Gesture settings loaded.") : uiText("Gesture settings updated."));
    }
}

function importConfig(text)
{
    if (cancelRecorderBeforeDraftMutation())
        return;
    if (new TextEncoder().encode(text).byteLength > MAX_CONFIG_BYTES) {
        showStatus(uiText("Gesture settings JSON exceeds 64 KiB."), true);
        return;
    }
    let config;
    try {
        config = JSON.parse(text);
    } catch {
        showStatus(uiText("Could not parse gesture settings JSON."), true);
        return;
    }
    const error = validateConfig(config);
    if (error) {
        showStatus(error, true);
        return;
    }
    draft = cloneConfig(config);
    selectedIndex = 0;
    dirty = true;
    renderConfig();
    showStatus(uiText("Imported to the draft. Select Apply to save."));
}

function updateBasicInputs()
{
    if (cancelRecorderBeforeDraftMutation())
        return;
    draft.enabled = enabledInput.checked;
    draft.rightButtonEnabled = rightButtonInput.checked;
    draft.altLeftEnabled = altLeftInput.checked;
    draft.rockerEnabled = rockerInput.checked;
    markDirty();
    syncRockerControls();
}

function updateThreshold(value)
{
    if (cancelRecorderBeforeDraftMutation())
        return;
    const number = Number(value);
    thresholdSlider.value = String(Math.max(1, Math.min(256, Number.isFinite(number) ? number : 20)));
    thresholdInput.value = value;
    thresholdValue.textContent = Number.isFinite(number) ? String(number) : "—";
    draft.threshold = number;
    markDirty();
}

function freeStrokeSequence()
{
    for (let length = 1; length <= 3; ++length) {
        const limit = 4 ** length;
        for (let index = 0; index < limit; ++index) {
            let value = index;
            let sequence = "";
            for (let digit = 0; digit < length; ++digit) {
                sequence = "RDLU"[value % 4] + sequence;
                value = Math.floor(value / 4);
            }
            if (!draft.bindings.some(binding => binding.trigger === "stroke" && binding.sequence === sequence && !binding.overLink))
                return sequence;
        }
    }
    return null;
}

function directionName(sequence)
{
    if (!sequence)
        return uiText("No path recorded yet");
    return [...sequence].map(direction => ({ R: uiText("Right"), L: uiText("Left"), U: uiText("Up"), D: uiText("Down") })[direction]).join(uiText(" then "));
}

function recordPointFromClient(clientX, clientY)
{
    const bounds = liveTrail.ownerSVGElement.getBoundingClientRect();
    if (!bounds.width || !bounds.height)
        return { x: 0, y: 0 };
    return {
        x: Math.max(0, Math.min(1000, Math.round((clientX - bounds.left) / bounds.width * 1000))),
        y: Math.max(0, Math.min(1000, Math.round((clientY - bounds.top) / bounds.height * 1000))),
    };
}

function pointsForSequence(sequence)
{
    const positions = [{ x: 0, y: 0 }];
    const delta = { R: [1, 0], L: [-1, 0], D: [0, 1], U: [0, -1] };
    for (const direction of sequence) {
        const [dx, dy] = delta[direction];
        const previous = positions.at(-1);
        positions.push({ x: previous.x + dx, y: previous.y + dy });
    }
    const xs = positions.map(point => point.x);
    const ys = positions.map(point => point.y);
    const minX = Math.min(...xs), maxX = Math.max(...xs);
    const minY = Math.min(...ys), maxY = Math.max(...ys);
    const span = Math.max(maxX - minX, maxY - minY, 1);
    const scale = 640 / span;
    return positions.map(point => ({
        x: Math.round(500 + (point.x - (minX + maxX) / 2) * scale),
        y: Math.round(500 + (point.y - (minY + maxY) / 2) * scale),
    }));
}

function updateLiveTrail()
{
    const binding = draft.bindings[selectedIndex];
    const points = recordingIndex !== null
        ? recordPathPoints
        : binding?.trigger === "stroke" ? pointsForSequence(binding.sequence) : [];
    liveTrail.setAttribute("points", points.map(point => `${point.x},${point.y}`).join(" "));
}

function endRecording(event, apply = true)
{
    if (recordPointerId === null || event.pointerId !== recordPointerId)
        return;
    event.preventDefault();
    try {
        recordPad.releasePointerCapture(event.pointerId);
    } catch { }
    recordPointerId = null;
    recordAnchor = null;
    recordArmed = false;
    recordPad.dataset.armed = "false";
    recordOpen.textContent = uiText("Edit path");
    recordOpen.disabled = false;
    recordHint.textContent = recordedSequence ? uiText("Path captured. Use it or cancel this draft.") : uiText("No direction reached the sensitivity threshold.");
    recordCancel.disabled = false;
    if (apply && recordedSequence) {
        recordPreview.textContent = `${recordedSequence} · ${directionName(recordedSequence)}`;
        recordSave.disabled = false;
        showStatus(uiText("Path recorded in the draft. Select Use this path or cancel it."));
    } else if (apply) {
        recordPreview.textContent = uiText("No path recorded yet");
        recordSave.disabled = true;
        showStatus(uiText("Move at least the sensitivity distance to record a direction."), true);
    } else {
        recordedSequence = "";
        recordPathPoints = [];
        updateLiveTrail();
        recordPreview.textContent = uiText("Recording cancelled.");
        recordSave.disabled = true;
        recordHint.textContent = uiText("Path discarded. Start again or cancel the draft.");
    }
}

function openRecorder(newMapping = null)
{
    if (selectedIndex < 0 || draft.bindings[selectedIndex]?.trigger !== "stroke")
        return;
    if (newMapping && Array.isArray(newMapping.previousDraft?.bindings)
        && typeof newMapping.previousDirty === "boolean" && Number.isInteger(newMapping.previousSelection))
        pendingNewMapping = newMapping;
    else if (recordingIndex === null)
        pendingNewMapping = null;
    recordingIndex = selectedIndex;
    recordingTarget = draft.bindings[recordingIndex];
    recordedSequence = "";
    recordPathPoints = [];
    updateLiveTrail();
    recordAnchor = null;
    recordPointerId = null;
    recordArmed = true;
    recordPad.dataset.armed = "true";
    recordHint.textContent = uiText("Drag with the left button. Escape or Cancel discards the draft.");
    recordOpen.textContent = uiText("Recording…");
    recordOpen.disabled = true;
    recordCancel.disabled = false;
    recordSave.disabled = true;
    recordPreview.textContent = uiText("Waiting for a left-button drag…");
    renderCommandCatalog();
    recordPad.focus();
}

function closeRecorder(cancelled = false)
{
    if (recordPointerId !== null) {
        try {
            recordPad.releasePointerCapture(recordPointerId);
        } catch { }
    }
    recordPointerId = null;
    recordAnchor = null;
    recordArmed = false;
    recordPathPoints = [];
    updateLiveTrail();
    recordPad.dataset.armed = "false";
    recordOpen.textContent = uiText("Edit path");
    recordSave.disabled = true;
    recordCancel.disabled = true;
    recordingIndex = null;
    recordingTarget = null;
    if (cancelled && pendingNewMapping) {
        draft = pendingNewMapping.previousDraft;
        dirty = pendingNewMapping.previousDirty;
        selectedIndex = pendingNewMapping.previousSelection;
        renderConfig();
    }
    pendingNewMapping = null;
    recordedSequence = "";
    renderCommandCatalog();
}

function cancelRecorderBeforeDraftMutation()
{
    if (recordingIndex === null)
        return false;
    closeRecorder(true);
    renderConfig();
    showStatus(uiText("Recording cancelled before the setting changed. Try the edit again."));
    return true;
}

for (const input of [enabledInput, rightButtonInput, altLeftInput, rockerInput])
    input.addEventListener("change", updateBasicInputs);

commandSearch.addEventListener("input", renderCommandCatalog);
bindingCommand.addEventListener("change", () => {
    if (cancelRecorderBeforeDraftMutation())
        return;
    if (selectedIndex < 0 || !draft.bindings[selectedIndex])
        return;
    const chosen = commandCatalogById.get(bindingCommand.value);
    if (!chosen)
        return;
    selectedCommandId = chosen.id;
    draft.bindings[selectedIndex].command = chosen.id;
    commandDetail.textContent = chosen.description;
    markDirty();
    renderBindings();
});


thresholdSlider.addEventListener("input", () => updateThreshold(thresholdSlider.value));
thresholdInput.addEventListener("change", () => updateThreshold(thresholdInput.value));
timeoutInput.addEventListener("change", () => {
    if (cancelRecorderBeforeDraftMutation())
        return;
    draft.timeoutMs = Number(timeoutInput.value);
    markDirty();
});
function firstUnusedSequence(trigger, overLink, excludingIndex)
{
    const sequences = trigger === "rocker" ? ["RL", "LR"]
        : trigger === "wheel" ? ["wheel_up", "wheel_down", "wheel_left", "wheel_right"]
            : ["R", "L", "U", "D", "RR", "LL", "UU", "DD", "RL", "RD", "LD", "LU"];
    return sequences.find(sequence => !draft.bindings.some((binding, index) => index !== excludingIndex
        && binding.trigger === trigger && binding.sequence === sequence && binding.overLink === overLink)) ?? null;
}

bindingTrigger.addEventListener("change", () => {
    if (cancelRecorderBeforeDraftMutation())
        return;
    const binding = draft.bindings[selectedIndex];
    const nextTrigger = bindingTrigger.value;
    const nextOverLink = nextTrigger === "rocker" ? false : binding.overLink;
    const nextSequence = firstUnusedSequence(nextTrigger, nextOverLink, selectedIndex);
    if (!nextSequence) {
        bindingTrigger.value = binding.trigger;
        showStatus(uiText("Every mapping for that gesture type is already in use. Remove or edit one first."), true);
        return;
    }
    binding.trigger = nextTrigger;
    binding.sequence = nextSequence;
    binding.overLink = nextOverLink;
    markDirty();
    renderBindings();
});
bindingSequence.addEventListener("change", () => {
    if (cancelRecorderBeforeDraftMutation())
        return;
    const binding = draft.bindings[selectedIndex];
    if (draft.bindings.some((other, index) => index !== selectedIndex && other.trigger === binding.trigger && other.sequence === bindingSequence.value && other.overLink === binding.overLink)) {
        bindingSequence.value = binding.sequence;
        showStatus(uiText("That direction is already assigned to another mapping."), true);
        return;
    }
    binding.sequence = bindingSequence.value;
    markDirty();
    renderBindings();
});
bindingOverLink.addEventListener("change", () => {
    if (cancelRecorderBeforeDraftMutation())
        return;
    const binding = draft.bindings[selectedIndex];
    if (draft.bindings.some((other, index) => index !== selectedIndex && other.trigger === binding.trigger && other.sequence === binding.sequence && other.overLink === bindingOverLink.checked)) {
        bindingOverLink.checked = binding.overLink;
        showStatus(uiText("That link-specific mapping conflicts with another mapping."), true);
        return;
    }
    binding.overLink = bindingOverLink.checked;
    markDirty();
    renderBindings();
});
rockerLeft.addEventListener("change", updateRockerBindings);
rockerRight.addEventListener("change", updateRockerBindings);

function addBindingForCommand(commandId)
{
    if (cancelRecorderBeforeDraftMutation())
        return;
    if (!commandCatalogById.has(commandId)) {
        showStatus(uiText("Choose an available browser command first."), true);
        return;
    }
    if (draft.bindings.length >= MAX_BINDINGS) {
        showStatus(uiText("The gesture mapping limit has been reached."), true);
        commandPicker.close();
        return;
    }
    const sequence = freeStrokeSequence();
    if (!sequence) {
        showStatus(uiText("No unused short stroke is available. Edit or remove a mapping first."), true);
        commandPicker.close();
        return;
    }
    const previousDraft = cloneConfig(draft);
    const previousDirty = dirty;
    const previousSelection = selectedIndex;
    draft.bindings.push({ trigger: "stroke", sequence, overLink: false, command: commandId });
    selectedIndex = draft.bindings.length - 1;
    dirty = true;
    commandPicker.close();
    renderConfig();
    openRecorder({ previousDraft, previousDirty, previousSelection });
}

addBindingButton.addEventListener("click", () => {
    if (recordingIndex !== null)
        return;
    if (!commandCatalogLoaded) {
        showStatus(uiText("The browser command catalog is not available yet."), true);
        return;
    }
    commandSearch.value = "";
    renderCommandCatalog();
    commandPicker.showModal();
    commandSearch.focus();
});
document.querySelector("#gesture-command-picker-close").addEventListener("click", () => commandPicker.close());

document.querySelector("#gesture-add-wheel-binding").addEventListener("click", () => {
    if (cancelRecorderBeforeDraftMutation())
        return;
    if (draft.bindings.length >= MAX_BINDINGS) {
        showStatus(uiText("The gesture mapping limit has been reached."), true);
        return;
    }
    const sequence = firstUnusedSequence("wheel", false, -1);
    if (!sequence) {
        showStatus(uiText("All wheel directions already have mappings."), true);
        return;
    }
    const command = commandCatalogById.has(selectedCommandId) ? selectedCommandId : commandCatalog[0]?.id;
    if (!command) {
        showStatus(uiText("The browser command catalog is not available yet."), true);
        return;
    }
    draft.bindings.push({ trigger: "wheel", sequence, overLink: false, command });
    selectedIndex = draft.bindings.length - 1;
    dirty = true;
    advancedDetails.open = true;
    renderConfig();
    showStatus(uiText("Wheel mapping added to the draft. Select a command and Apply to save."));
});

document.querySelector("#gesture-mapping-remove").addEventListener("click", () => {
    if (cancelRecorderBeforeDraftMutation())
        return;
    if (selectedIndex < 0)
        return;
    draft.bindings.splice(selectedIndex, 1);
    selectedIndex = Math.max(0, selectedIndex - 1);
    dirty = true;
    renderConfig();
    showStatus(uiText("Mapping removed from the draft. Select Apply to save."));
});

recordOpen.addEventListener("click", () => openRecorder());
recordCancel.addEventListener("click", () => {
    closeRecorder(true);
    renderBindings();
    showStatus(uiText("Recording cancelled. The selected mapping is unchanged."));
});
recordPad.addEventListener("contextmenu", event => event.preventDefault());
recordPad.addEventListener("pointerdown", event => {
    if (event.button !== 0 || event.altKey || event.ctrlKey || event.metaKey || event.shiftKey || !recordArmed)
        return;
    event.preventDefault();
    recordPointerId = event.pointerId;
    recordAnchor = { x: event.clientX, y: event.clientY };
    recordPathPoints = [recordPointFromClient(event.clientX, event.clientY)];
    recordedSequence = "";
    recordSave.disabled = true;
    recordPreview.textContent = uiText("Recording…");
    recordPad.setPointerCapture(event.pointerId);
    updateLiveTrail();
});
recordPad.addEventListener("pointermove", event => {
    if (recordPointerId !== event.pointerId || !(event.buttons & 1) || !recordAnchor)
        return;
    if (event.altKey || event.ctrlKey || event.metaKey || event.shiftKey) {
        endRecording(event, false);
        recordPreview.textContent = uiText("Modified drags are not recorded. Start again with an unmodified left drag.");
        return;
    }
    const dx = event.clientX - recordAnchor.x;
    const dy = event.clientY - recordAnchor.y;
    if (recordPathPoints.length < 128) {
        recordPathPoints.push(recordPointFromClient(event.clientX, event.clientY));
        updateLiveTrail();
    }
    if (Math.hypot(dx, dy) < draft.threshold)
        return;
    const direction = Math.abs(dx) >= Math.abs(dy) ? (dx >= 0 ? "R" : "L") : (dy >= 0 ? "D" : "U");
    if (recordedSequence.length < MAX_SEQUENCE_LENGTH && !recordedSequence.endsWith(direction))
        recordedSequence += direction;
    recordAnchor = { x: event.clientX, y: event.clientY };
    recordPreview.textContent = recordedSequence ? `${recordedSequence} · ${directionName(recordedSequence)}` : uiText("Recording…");
});
recordPad.addEventListener("pointerup", event => endRecording(event));
recordPad.addEventListener("pointercancel", event => endRecording(event, false));
recordPad.addEventListener("lostpointercapture", event => {
    if (recordPointerId === event.pointerId)
        endRecording(event, false);
});
recordPad.addEventListener("keydown", event => {
    if (event.key === "Escape") {
        event.preventDefault();
        closeRecorder(true);
        renderBindings();
        showStatus(uiText("Recording cancelled. The selected mapping is unchanged."));
    }
});
document.addEventListener("keydown", event => {
    if (event.key !== "Escape" || recordingIndex === null)
        return;
    event.preventDefault();
    closeRecorder(true);
    renderBindings();
    showStatus(uiText("Recording cancelled. The selected mapping is unchanged."));
});
recordSave.addEventListener("click", () => {
    const target = recordingIndex === null ? null : draft.bindings[recordingIndex];
    if (!target || target !== recordingTarget || recordingIndex !== selectedIndex || target.trigger !== "stroke" || !recordedSequence) {
        closeRecorder(true);
        renderBindings();
        showStatus(uiText("The selected stroke changed while recording. The path was discarded."), true);
        return;
    }
    const next = cloneConfig(draft);
    next.bindings[recordingIndex].sequence = recordedSequence;
    const error = validateConfig(next);
    if (error) {
        showStatus(uiText`Recording conflicts with another mapping: ${error}`, true);
        return;
    }
    draft = next;
    selectedIndex = recordingIndex;
    closeRecorder(false);
    dirty = true;
    renderConfig();
    showStatus(uiText("Recorded path added to the draft. Select Apply to save."));
});

document.querySelector("#gesture-restore-mappings").addEventListener("click", () => {
    if (cancelRecorderBeforeDraftMutation())
        return;
    const defaultBindings = cloneConfig(DEFAULT_GESTURES).bindings;
    draft.bindings = defaultBindings;
    selectedIndex = 0;
    dirty = true;
    renderConfig();
    showStatus(uiText("Default mappings are in the draft. Other mouse settings were preserved; select Apply to save."));
});
document.querySelector("#gesture-reset-all").addEventListener("click", () => {
    if (cancelRecorderBeforeDraftMutation())
        return;
    resetDialog.showModal();
});
document.querySelector("#gesture-reset-cancel").addEventListener("click", () => resetDialog.close());
document.querySelector("#gesture-reset-confirm").addEventListener("click", () => {
    if (cancelRecorderBeforeDraftMutation())
        return;
    draft = cloneConfig(DEFAULT_GESTURES);
    selectedIndex = 0;
    dirty = true;
    renderConfig();
    resetDialog.close();
    showStatus(uiText("All Mouse gesture defaults are in the draft. Select Apply to save."));
});

document.querySelector("#gesture-export").addEventListener("click", () => {
    const error = validateConfig(draft);
    if (error) {
        showStatus(error, true);
        return;
    }
    jsonInput.value = JSON.stringify(draft, null, 2);
    jsonInput.focus();
    jsonInput.select();
    showStatus(uiText("JSON copied into the Advanced field. Copy it to save a file."));
});
document.querySelector("#gesture-import").addEventListener("click", () => importConfig(jsonInput.value));
document.querySelector("#gesture-select-file").addEventListener("click", () => importFileInput.click());
importFileInput.addEventListener("change", async () => {
    const file = importFileInput.files?.[0];
    importFileInput.value = "";
    if (!file)
        return;
    if (file.size > MAX_CONFIG_BYTES) {
        showStatus(uiText("Gesture settings JSON exceeds 64 KiB."), true);
        return;
    }
    importConfig(await file.text());
});

applyButton.addEventListener("click", () => {
    if (cancelRecorderBeforeDraftMutation())
        return;
    const error = validateConfig(draft);
    if (error) {
        showStatus(error, true);
        updateApplyButton();
        return;
    }
    pendingRevision = ++revision;
    pendingConfig = cloneConfig(draft);
    updateApplyButton();
    showStatus(uiText("Applying gesture settings…"));
    ladybird.sendMessage("setGestureSettings", { revision: pendingRevision, settings: pendingConfig });
});

document.addEventListener("WebUIMessage", event => {
    if (event.detail.name === "browserCommands")
        loadBrowserCommands(event.detail.data);
    else if (event.detail.name === "loadSettings" && Object.hasOwn(event.detail.data, "gestures"))
        loadGestureSettings(event.detail.data.gestures);
    else if (event.detail.name === "gestureSettingsResult") {
        const result = event.detail.data;
        if (result.revision !== pendingRevision)
            return;
        const cancelledRecording = recordingIndex !== null;
        if (cancelledRecording) {
            closeRecorder(true);
            renderBindings();
        }
        pendingRevision = null;
        if (result.success) {
            savedConfig = pendingConfig;
            dirty = JSON.stringify(draft) !== JSON.stringify(savedConfig);
            showStatus(cancelledRecording
                ? uiText("Settings response received; the active recording was cancelled. Start it again if needed.")
                : dirty ? uiText("Applied. Additional edits are still unsaved.") : uiText(result.message) || uiText("Gesture settings applied."));
        } else {
            showStatus(cancelledRecording
                ? uiText`${uiText(result.message) || uiText("Could not apply gesture settings.")} The active recording was cancelled.`
                : uiText(result.message) || uiText("Could not apply gesture settings."), true);
        }
        pendingConfig = null;
        updateApplyButton();
    }
});

renderConfig();
recordPad.dataset.armed = "false";
renderCommandCatalog();
