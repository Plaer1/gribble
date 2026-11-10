const enabledInput = document.querySelector("#gesture-enabled");
const rightButtonInput = document.querySelector("#gesture-right-enabled");
const altLeftInput = document.querySelector("#gesture-alt-left-enabled");
const rockerInput = document.querySelector("#gesture-rocker-enabled");
const thresholdInput = document.querySelector("#gesture-threshold");
const timeoutInput = document.querySelector("#gesture-timeout");
const bindingList = document.querySelector("#gesture-binding-list");
const jsonInput = document.querySelector("#gesture-json");
const importFileInput = document.querySelector("#gesture-import-file");
const status = document.querySelector("#gesture-status");
const applyButton = document.querySelector("#gesture-apply");

const MAX_CONFIG_BYTES = 64 * 1024;
const MAX_BINDINGS = 256;
const MAX_SEQUENCE_LENGTH = 16;
const IMPLEMENTED_COMMANDS = new Map([
    ["COMMAND_PAGE_BACK", "Back"], ["COMMAND_PAGE_FORWARD", "Forward"],
    ["COMMAND_PAGE_REFRESH", "Reload"], ["COMMAND_STOP_PAGE", "Stop loading"],
    ["COMMAND_CLOSE_TAB", "Close tab"], ["COMMAND_TAB_REOPEN_RECENTLY_CLOSED", "Reopen closed tab"],
    ["COMMAND_NEW_TAB", "New tab"], ["COMMAND_NEW_BACKGROUND_TAB", "New background tab"],
    ["COMMAND_NEW_TAB_LINK", "Open link in new tab"], ["COMMAND_NEW_BACKGROUND_TAB_LINK", "Open link in background tab"],
    ["COMMAND_PAGE_REWIND", "Rewind to first page of site"], ["COMMAND_PAGE_FAST_FORWARD", "Fast forward to next page"],
    ["COMMAND_TAB_NEXT", "Next tab"], ["COMMAND_TAB_PREVIOUS", "Previous tab"],
    ["COMMAND_HIBERNATE_BACKGROUND_TABS", "Hibernate background tabs"],
]);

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
let revision = 0;
let pendingRevision = null;
let pendingConfig = null;
let dirty = false;
let hasLoadedSettings = false;

function showStatus(message, isError = false)
{
    status.textContent = message;
    status.setAttribute("role", isError ? "alert" : "status");
}

function validateConfig(config)
{
    if (!config || typeof config !== "object" || Array.isArray(config))
        return "Gesture settings must be a JSON object.";
    if (config.version !== 1)
        return "Unsupported gesture settings version.";
    for (const key of ["enabled", "rightButtonEnabled", "altLeftEnabled", "rockerEnabled"]) {
        if (typeof config[key] !== "boolean")
            return `The ${key} setting must be a boolean.`;
    }
    if (!Number.isFinite(config.threshold) || config.threshold < 1 || config.threshold > 256)
        return "Movement threshold must be between 1 and 256.";
    if (!Number.isInteger(config.timeoutMs) || config.timeoutMs < 1 || config.timeoutMs > 10000)
        return "Gesture timeout must be between 1 and 10000 milliseconds.";
    if (!Array.isArray(config.bindings) || config.bindings.length > MAX_BINDINGS)
        return "Gesture settings must contain at most 256 bindings.";

    const seen = new Set();
    for (let index = 0; index < config.bindings.length; ++index) {
        const binding = config.bindings[index];
        if (!binding || typeof binding !== "object")
            return `Binding ${index + 1} is malformed.`;
        if (!["stroke", "rocker", "wheel"].includes(binding.trigger))
            return `Binding ${index + 1} has an unknown trigger.`;
        if (typeof binding.sequence !== "string" || !binding.sequence || binding.sequence.length > MAX_SEQUENCE_LENGTH)
            return `Binding ${index + 1} has an invalid sequence.`;
        if (typeof binding.overLink !== "boolean")
            return `Binding ${index + 1} must specify whether it applies over links.`;
        if (typeof binding.command !== "string" || !/^[A-Z0-9_]{1,128}$/.test(binding.command))
            return `Binding ${index + 1} has an invalid command name.`;

        if (binding.trigger === "stroke" && !/^[RDLU]+$/.test(binding.sequence))
            return `Stroke binding ${index + 1} must use only R, D, L, and U.`;
        if (binding.trigger === "rocker" && (!["RL", "LR"].includes(binding.sequence) || binding.overLink))
            return `Rocker binding ${index + 1} must be RL or LR and cannot be link-specific.`;
        if (binding.trigger === "wheel" && !["wheel_up", "wheel_down", "wheel_left", "wheel_right"].includes(binding.sequence))
            return `Wheel binding ${index + 1} has an invalid direction.`;

        const key = `${binding.trigger}\u0000${binding.sequence}\u0000${binding.overLink}`;
        if (seen.has(key))
            return `Binding ${index + 1} conflicts with an earlier binding.`;
        seen.add(key);
    }
    return null;
}

function markDirty()
{
    dirty = true;
    updateApplyButton();
}

function updateApplyButton()
{
    applyButton.disabled = pendingRevision !== null || !dirty || validateConfig(draft) !== null;
}

function updateDraftFromInputs()
{
    draft.enabled = enabledInput.checked;
    draft.rightButtonEnabled = rightButtonInput.checked;
    draft.altLeftEnabled = altLeftInput.checked;
    draft.rockerEnabled = rockerInput.checked;
    draft.threshold = Number(thresholdInput.value);
    draft.timeoutMs = Number(timeoutInput.value);
    markDirty();
    showStatus(validateConfig(draft) ?? "Unsaved gesture changes.", validateConfig(draft) !== null);
}

function renderBindings()
{
    bindingList.replaceChildren();
    draft.bindings.forEach((binding, index) => {
        const row = document.createElement("div");
        row.className = "gesture-binding-row";

        const triggerLabel = document.createElement("label");
        triggerLabel.textContent = `Binding ${index + 1} trigger`;
        const trigger = document.createElement("select");
        trigger.setAttribute("aria-label", `Binding ${index + 1} trigger`);
        for (const [value, label] of [["stroke", "Stroke"], ["rocker", "Rocker"], ["wheel", "Wheel"]]) {
            const option = document.createElement("option");
            option.value = value;
            option.textContent = label;
            trigger.appendChild(option);
        }
        trigger.value = binding.trigger;
        trigger.addEventListener("change", () => {
            binding.trigger = trigger.value;
            binding.sequence = binding.trigger === "wheel" ? "wheel_up" : binding.trigger === "rocker" ? "RL" : "R";
            markDirty();
            showStatus(validateConfig(draft) ?? "Unsaved gesture changes.", validateConfig(draft) !== null);
            renderBindings();
        });
        triggerLabel.appendChild(trigger);
        row.appendChild(triggerLabel);

        const sequenceLabel = document.createElement("label");
        sequenceLabel.textContent = `Binding ${index + 1} sequence`;
        const sequence = document.createElement("select");
        sequence.setAttribute("aria-label", `Binding ${index + 1} sequence`);
        const choices = binding.trigger === "wheel" ? [["wheel_up", "Wheel up"], ["wheel_down", "Wheel down"], ["wheel_left", "Wheel left"], ["wheel_right", "Wheel right"]]
            : binding.trigger === "rocker" ? [["RL", "Right then left"], ["LR", "Left then right"]]
                : [["R", "Right"], ["L", "Left"], ["U", "Up"], ["D", "Down"], ["RU", "Right, up"], ["RD", "Right, down"], ["LU", "Left, up"], ["LD", "Left, down"], ["UR", "Up, right"], ["UD", "Up, down"], ["DR", "Down, right"], ["DU", "Down, up"]];
        for (const [value, label] of choices) {
            const option = document.createElement("option");
            option.value = value;
            option.textContent = label;
            sequence.appendChild(option);
        }
        sequence.value = binding.sequence;
        sequence.setAttribute("aria-label", `Binding ${index + 1} sequence`);
        sequence.addEventListener("change", () => {
            binding.sequence = sequence.value;
            markDirty();
            showStatus(validateConfig(draft) ?? "Unsaved gesture changes.", validateConfig(draft) !== null);
        });
        sequenceLabel.appendChild(sequence);
        row.appendChild(sequenceLabel);

        const record = document.createElement("button");
        record.type = "button";
        record.className = "secondary-button";
        record.textContent = "Record with left-button drag";
        record.setAttribute("aria-label", `Record a stroke for binding ${index + 1} using a left-button drag`);
        record.title = "Use only this pad; right-button browser gestures are not recorded here.";
        record.disabled = binding.trigger !== "stroke";
        let pointerStart = null;
        let pointerAnchor = null;
        let recorded = "";
        const finishRecording = (event, apply = true) => {
            if (pointerStart === null || event.pointerId !== pointerStart.pointerId)
                return;
            event.preventDefault();
            try {
                record.releasePointerCapture(event.pointerId);
            } catch { }
            pointerStart = null;
            pointerAnchor = null;
            if (apply && recorded) {
                binding.sequence = recorded;
                sequence.value = recorded;
                markDirty();
                showStatus(`Recorded ${recorded} for binding ${index + 1}.`);
            } else {
                showStatus("Move farther than the threshold to record a direction.", true);
            }
        };
        record.addEventListener("pointerdown", event => {
            if (event.button !== 0 || binding.trigger !== "stroke")
                return;
            event.preventDefault();
            pointerStart = { pointerId: event.pointerId };
            pointerAnchor = { x: event.clientX, y: event.clientY };
            recorded = "";
            record.setPointerCapture(event.pointerId);
            showStatus("Recording. Drag with the left mouse button, then release.");
        });
        record.addEventListener("pointermove", event => {
            if (pointerStart === null || event.pointerId !== pointerStart.pointerId || !(event.buttons & 1))
                return;
            const dx = event.clientX - pointerAnchor.x;
            const dy = event.clientY - pointerAnchor.y;
            if (Math.hypot(dx, dy) < draft.threshold)
                return;
            const direction = Math.abs(dx) >= Math.abs(dy) ? (dx >= 0 ? "R" : "L") : (dy >= 0 ? "D" : "U");
            if (!recorded.endsWith(direction) && recorded.length < MAX_SEQUENCE_LENGTH)
                recorded += direction;
            pointerAnchor = { x: event.clientX, y: event.clientY };
        });
        record.addEventListener("pointerup", event => finishRecording(event));
        record.addEventListener("pointercancel", event => finishRecording(event, false));
        record.addEventListener("keydown", event => {
            if (event.key === "Escape" && pointerStart !== null) {
                event.preventDefault();
                finishRecording({ pointerId: pointerStart.pointerId, preventDefault() {} }, false);
                showStatus("Recording discarded.");
            }
        });
        row.appendChild(record);

        const overLinkLabel = document.createElement("label");
        overLinkLabel.textContent = "Over links";
        const overLink = document.createElement("input");
        overLink.type = "checkbox";
        overLink.checked = binding.overLink;
        overLink.setAttribute("aria-label", `Binding ${index + 1} applies over links`);
        overLink.addEventListener("change", () => {
            binding.overLink = overLink.checked;
            markDirty();
            showStatus(validateConfig(draft) ?? "Unsaved gesture changes.", validateConfig(draft) !== null);
        });
        overLinkLabel.appendChild(overLink);
        row.appendChild(overLinkLabel);

        const commandLabel = document.createElement("label");
        commandLabel.textContent = `Binding ${index + 1} command`;
        const command = document.createElement("select");
        command.setAttribute("aria-label", `Binding ${index + 1} command`);
        for (const [value, label] of IMPLEMENTED_COMMANDS) {
            const option = document.createElement("option");
            option.value = value;
            option.textContent = label;
            command.appendChild(option);
        }
        const isImplemented = IMPLEMENTED_COMMANDS.has(binding.command);
        if (!isImplemented) {
            const option = document.createElement("option");
            option.value = binding.command;
            option.textContent = `Unsupported; retained: ${binding.command}`;
            option.disabled = true;
            command.appendChild(option);
        }
        command.value = binding.command;
        command.addEventListener("change", () => {
            binding.command = command.value;
            markDirty();
            showStatus(validateConfig(draft) ?? "Unsaved gesture changes.", validateConfig(draft) !== null);
        });
        commandLabel.appendChild(command);
        row.appendChild(commandLabel);

        const remove = document.createElement("button");
        remove.type = "button";
        remove.className = "secondary-button";
        remove.textContent = "Remove";
        remove.setAttribute("aria-label", `Remove binding ${index + 1}`);
        remove.addEventListener("click", () => {
            draft.bindings.splice(index, 1);
            markDirty();
            renderBindings();
            showStatus("Unsaved gesture changes.");
        });
        row.appendChild(remove);
        bindingList.appendChild(row);
    });
}

function renderConfig()
{
    enabledInput.checked = draft.enabled;
    rightButtonInput.checked = draft.rightButtonEnabled;
    altLeftInput.checked = draft.altLeftEnabled;
    rockerInput.checked = draft.rockerEnabled;
    thresholdInput.value = draft.threshold;
    timeoutInput.value = draft.timeoutMs;
    renderBindings();
    updateApplyButton();
}

function loadGestureSettings(config)
{
    const error = validateConfig(config);
    if (error) {
        showStatus(`Stored gesture settings are invalid: ${error}`, true);
        return;
    }
    const firstLoad = !hasLoadedSettings;
    const changed = JSON.stringify(savedConfig) !== JSON.stringify(config);
    savedConfig = cloneConfig(config);
    hasLoadedSettings = true;
    // Settings broadcasts can follow the save acknowledgement. An identical
    // snapshot must not replace its status or rebuild focused editor controls.
    if (!dirty && pendingRevision === null && (firstLoad || changed)) {
        draft = cloneConfig(config);
        renderConfig();
        showStatus(firstLoad ? "Gesture settings loaded." : "Gesture settings updated.");
    }
}

function importConfig(text)
{
    if (new TextEncoder().encode(text).byteLength > MAX_CONFIG_BYTES) {
        showStatus("Gesture settings JSON exceeds 64 KiB.", true);
        return;
    }
    let config;
    try {
        config = JSON.parse(text);
    } catch {
        showStatus("Could not parse gesture settings JSON.", true);
        return;
    }
    const error = validateConfig(config);
    if (error) {
        showStatus(error, true);
        return;
    }
    draft = cloneConfig(config);
    dirty = true;
    renderConfig();
    showStatus("Imported to the draft. Select Apply to save.");
}

for (const input of [enabledInput, rightButtonInput, altLeftInput, rockerInput, thresholdInput, timeoutInput])
    input.addEventListener("change", updateDraftFromInputs);

document.querySelector("#gesture-add-binding").addEventListener("click", () => {
    draft.bindings.push({ trigger: "stroke", sequence: "R", overLink: false, command: "COMMAND_PAGE_BACK" });
    markDirty();
    renderBindings();
    showStatus("Unsaved gesture changes.");
});

document.querySelector("#gesture-reset").addEventListener("click", () => {
    draft = cloneConfig(DEFAULT_GESTURES);
    dirty = true;
    renderConfig();
    showStatus("Default settings are in the draft. Select Apply to save.");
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
    showStatus("Exported JSON to the text field. Copy it to save a file.");
});

document.querySelector("#gesture-import").addEventListener("click", () => importConfig(jsonInput.value));
document.querySelector("#gesture-select-file").addEventListener("click", () => importFileInput.click());
importFileInput.addEventListener("change", async () => {
    const file = importFileInput.files?.[0];
    importFileInput.value = "";
    if (!file)
        return;
    if (file.size > MAX_CONFIG_BYTES) {
        showStatus("Gesture settings JSON exceeds 64 KiB.", true);
        return;
    }
    importConfig(await file.text());
});

applyButton.addEventListener("click", () => {
    const error = validateConfig(draft);
    if (error) {
        showStatus(error, true);
        updateApplyButton();
        return;
    }
    pendingRevision = ++revision;
    pendingConfig = cloneConfig(draft);
    updateApplyButton();
    showStatus("Applying gesture settings…");
    ladybird.sendMessage("setGestureSettings", { revision: pendingRevision, settings: pendingConfig });
});

document.addEventListener("WebUIMessage", event => {
    if (event.detail.name === "loadSettings" && Object.hasOwn(event.detail.data, "gestures"))
        loadGestureSettings(event.detail.data.gestures);
    else if (event.detail.name === "gestureSettingsResult") {
        const result = event.detail.data;
        if (result.revision !== pendingRevision)
            return;
        pendingRevision = null;
        if (result.success) {
            savedConfig = pendingConfig;
            dirty = JSON.stringify(draft) !== JSON.stringify(savedConfig);
            showStatus(dirty ? "Applied. Additional edits are still unsaved." : result.message || "Gesture settings applied.");
        } else {
            showStatus(result.message || "Could not apply gesture settings.", true);
        }
        pendingConfig = null;
        updateApplyButton();
    }
});

renderConfig();
