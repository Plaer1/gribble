// The Hub owns preferences. Stage edits in this tab and send just the changed
// fields on an explicit click, so a concurrent picker cannot lose other edits.
const panel = document.getElementById("tab-downloads");
const status = document.getElementById("download-settings-status");
const apply = document.getElementById("download-settings-apply");
const discard = document.getElementById("download-settings-discard");
const fields = new Map();
const folders = new Map();
const defaults = {};
const tr = value => typeof uiText === "function" ? uiText(value) : value;
const send = (action, data = {}) => ladybird.sendMessage("downloadPreferences", { action, ...data });
let saved, catalog, systemFolder, draft, privateSession, pending = false;

function add(parent, tag, text = "", className = "") {
    const node = document.createElement(tag);
    if (className) node.className = className;
    if (text) node.textContent = tr(text);
    parent.append(node);
    return node;
}

function button(parent, text, click) {
    const control = add(parent, "button", text, "secondary-button");
    control.type = "button";
    control.addEventListener("click", click);
    return control;
}

function group(title) {
    add(panel, "h3", title, "card-title");
    return add(panel, "div", "", "card card-body");
}

function card(parent, title, description) {
    const row = add(parent, "div", "", "card-group");
    add(row, "strong", title);
    if (description) add(row, "p", description, "description");
    return row;
}

function report(text, failure = false) {
    status.textContent = tr(text);
    status.toggleAttribute("data-error", failure);
}

function setDirty() {
    if (!saved) return;
    apply.disabled = pending;
    discard.disabled = pending;
    importButton.disabled = true;
    exportButton.disabled = true;
    report(privateSession ? "Unsaved changes for this private session" : "Unsaved changes");
}

// Build input rows once so the existing Settings search can index them.
function field(parent, key, title, value, help = "", options = {}) {
    const row = add(parent, "div", "", "card-group inline-container");
    const label = add(row, "label", title);
    if (help) add(label, "p", help, "description");
    const control = add(row, options.choices ? "select" : "input");
    control.id = "download-" + key;
    label.htmlFor = control.id;
    if (options.choices) {
        for (const [id, name] of Object.entries(options.choices))
            add(control, "option", name).value = id;
    } else if (typeof value === "boolean") {
        control.type = "checkbox";
        control.setAttribute("switch", "");
    } else if (typeof value === "number") {
        Object.assign(control, { type: "number", min: options.min ?? 0, max: options.max, step: options.step ?? 1, required: true });
    } else {
        control.type = "text";
        control.maxLength = options.max ?? 512;
        control.spellcheck = false;
    }
    defaults[key] = value;
    fields.set(key, { control, options });
    control.disabled = true;
    control.addEventListener("input", () => {
        if (key === "torrentUpload" || key === "torrentSeed") updateSeeding();
        setDirty();
    });
    return control;
}

function folder(parent, key, title, description) {
    const row = card(parent, title, description);
    const output = add(row, "output", "", "download-path");
    const actions = add(row, "div", "", "download-actions");
    button(actions, "Choose folder…", () => send("choose", { key }));
    button(actions, "Open", () => send("open", { key, reset: !draft[key], inherit: !draft.saveDirectory }));
    button(actions, key === "saveDirectory" ? "Use system folder" : "Use main folder", () => {
        draft[key] = "";
        showFolders();
        setDirty();
    });
    folders.set(key, output);
    defaults[key] = "";
}

function showFolders() {
    for (const [key, output] of folders)
        output.textContent = draft[key] || draft.saveDirectory || systemFolder;
}

const saving = group("Saving files");
folder(saving, "saveDirectory", "Default download folder", "Applies to new downloads. Existing files stay where they are.");
field(saving, "askWhereToSave", "Ask where to save each file", false, "Save As and torrent selections always ask.");
field(saving, "rememberDirectory", "Remember the last save folder", false, "Use your latest choice for the next save.");
field(saving, "conflict", "When a batch filename already exists", "uniquify", "", {
    choices: { uniquify: "Add a number", skip: "Skip the file", overwrite: "Confirm before replacing" }
});
field(saving, "completionNotifications", "Notify when downloads finish", true);
field(saving, "soundNotifications", "Play a completion sound", false);

const queue = group("DownThemAll · Queue");
field(queue, "globalLimit", "Active downloads", 4, "Counts jobs, including a torrent as one job.", { min: 1, max: 16 });
field(queue, "perHostLimit", "Active downloads per domain", 2, "Subdomains share the same limit.", { min: 1, max: 8 });
const hosts = card(queue, "Domain overrides", "Set 1–8 active downloads for each domain. Remove a row to use the standard limit.");
const hostRows = add(hosts, "div");
button(hosts, "Add domain", () => { addHost("", 2).focus(); setDirty(); });
field(queue, "retryCount", "Retries per segment", 5, "Zero disables retries. Permanent errors are not retried.", { max: 10 });
field(queue, "retryDelayMs", "Initial retry delay (ms)", 1000, "Server retry instructions still apply.", { min: 100, max: 60000 });
field(queue, "startPaused", "Start new batches paused", false);
field(queue, "openManagerOnQueue", "Open the manager after adding a batch", true);
field(queue, "removeMissingOnStart", "Remove missing downloads on startup", false, "Only removes records from the queue.");
// The file downloader reads these global values directly, including in
// private windows. Keep them out of the per-session Hub preferences.
const connections = group("Parallel connections");
card(connections, "Browser-wide settings", "These settings apply to every window. To change them, use a regular window. Eligible range downloads start at 8 MiB with a minimum segment size of 2 MiB.");
const connectionSettings = new Map();
let stagedConnections = [];
field(connections, "maximum_connections_per_download", "Maximum connections per download", 4, "Set to 1 for single-connection downloads.", { global: true, min: 1, max: 16 });
field(connections, "restart_stalled_connections", "Restart stalled download connections", true, "Request the rest of a stalled range over a new connection.", { global: true });
field(connections, "split_without_validators", "Split downloads without server validators", false, "Risk of file corruption. Without ETag or Last-Modified, the browser cannot check if each connection receives the same file.", { global: true });

const picker = group("DownThemAll · File picker");
folder(picker, "directory", "Batch folder", "Use a separate destination for the download picker.");
field(picker, "subfolder", "Subfolder", "", "Relative to the batch folder.", { max: 4096 });
field(picker, "mask", "Filename mask", "*name*.*ext*", "For example, *name*.*ext* keeps the original name and extension.", { max: 2048 });
const recent = card(picker, "Recent choices");
const historyText = add(recent, "p", "", "description");
const historyActions = add(recent, "div", "", "download-actions");
button(historyActions, "Clear recent folders", () => { draft.recentDirectories = []; showHistory(); setDirty(); });
button(historyActions, "Clear recent masks", () => { draft.recentMasks = []; showHistory(); setDirty(); });
field(picker, "scope", "Collect from", "current", "", { choices: { current: "Current tab", selection: "Selection", all: "All tabs" } });
field(picker, "includeLinks", "Include links", true);
field(picker, "includeMedia", "Include media", true);
field(picker, "includeText", "Include URLs in text", true);
field(picker, "query", "Default filter", "");
field(picker, "queryMode", "Filter type", "text", "", { choices: { text: "Text", glob: "Wildcard", regex: "Regular expression" } });
field(picker, "inverted", "Invert filter", false);
const types = card(picker, "File types", "Choose filters to enable by default. Expand a file type to edit it.");
const presetRows = add(types, "div");
const typeActions = add(types, "div", "", "download-actions");
button(typeActions, "Add file type", () => {
    let n = 1;
    while (draft.presets.some(item => item.id === "custom-" + n)) ++n;
    const preset = { id: "custom-" + n, label: tr("New file type"), extensions: [], mimeTypes: [], types: ["link", "media", "text"] };
    draft.presets.push(preset);
    const editor = addPreset(preset);
    editor.open = true;
    editor.querySelector("input[type=text]").select();
    setDirty();
});
const restoreButton = button(typeActions, "Restore built-in file types", restoreTypes);

const manager = group("Manager and toolbar");
field(manager, "showURL", "Show source URLs", true);
field(manager, "showTooltips", "Show detail tooltips", true);
field(manager, "toolbarPopoverHeight", "Toolbar preview height (px)", 0, "Zero fits up to four rows. Custom heights range from 150 to 1200.", { max: 1200 });
const columns = card(manager, "Manager columns", "Reorder or hide columns and set widths in pixels. Leave a width blank to fit automatically.");
const columnRows = add(columns, "div");
const columnTitles = { file: "File", status: "Status", transferred: "Transferred", speed: "Speed", eta: "Time left", destination: "Destination", source: "Source" };
const standardLayout = () => ({ version: 1, order: Object.keys(columnTitles), hidden: [], widths: {} });
button(columns, "Reset columns", () => { draft.tableLayout = standardLayout(); showColumns(); setDirty(); });

const torrents = group("Torrents and magnet links");
field(torrents, "torrentEnabled", "Handle torrents in Downloads", true, "Review magnet links before connecting. Turning this off pauses active torrent transfers. You can still save a .torrent file.");
const associations = card(torrents, "Default apps", "Your operating system chooses which app opens .torrent files and magnet links from outside Gribble.");
const associationNames = add(associations, "p", "Check associations in your system settings.", "description");
const checkAssociations = button(associations, "Check default apps", () => send("associations"));
checkAssociations.hidden = true;
folder(torrents, "torrentDirectory", "Torrent folder", "Only the files you select in the picker will be saved here.");
field(torrents, "torrentStartPaused", "Start torrents paused", false);
field(torrents, "torrentResume", "Resume torrents when Gribble starts", false, "Transfers stop when Gribble exits. Previously active jobs can reconnect to peers after restart.");
field(torrents, "torrentActive", "Active torrents", 2, "Also subject to the global download limit.", { min: 1, max: 16 });
field(torrents, "torrentPeers", "Peer limit", 50, "", { min: 1, max: 1000 });
field(torrents, "torrentDownloadKiB", "Download limit (KiB/s)", 0, "Zero means unlimited.", { max: 4194303 });
card(torrents, "Checking files", "Partial files are verified before resuming. Removing a queue record keeps downloaded files.");

const sharing = group("Uploading and seeding");
const upload = field(sharing, "torrentUpload", "Allow uploading pieces to peers", false, "Other peers may receive parts of the files you download.");
const uploadRate = field(sharing, "torrentUploadKiB", "Upload limit (KiB/s)", 0, "Zero means unlimited when uploads are enabled.", { max: 4194303 });
const seed = field(sharing, "torrentSeed", "Keep sharing after completion", false, "Seeding stops at the first limit reached. Set both limits to zero to stop manually.");
const ratio = field(sharing, "torrentRatio", "Stop at share ratio", 1, "Uploaded bytes divided by downloaded bytes. Zero disables this limit.", { max: 1000, step: "any" });
const minutes = field(sharing, "torrentMinutes", "Stop after (minutes)", 60, "Zero disables this limit.", { max: 525600 });
function updateSeeding() {
    if (!upload.checked) seed.checked = false;
    seed.disabled = uploadRate.disabled = !upload.checked;
    ratio.disabled = minutes.disabled = !seed.checked;
}

const network = group("Torrent connections");
card(network, "Network visibility", "Peers and trackers can see your IP address and torrent identifier, even with uploads off or in private browsing. Magnet links can contact peers to retrieve file details before you select files.");
field(network, "torrentTrackers", "Use trackers", true);
field(network, "torrentDHT", "Find peers with distributed hash tables (DHT)", true, "Public lookups disclose the torrent identifier.");
field(network, "torrentPEX", "Peer exchange (PEX)", false, "Exchange peer addresses with connected peers.");
field(network, "torrentLSD", "Local network discovery", false, "Advertise torrents to other devices on the local network.");
field(network, "torrentIPv4Only", "Use IPv4 only", false);
field(network, "torrentPort", "Incoming port", 0, "Zero turns incoming connections off.", { max: 65535 });
field(network, "torrentTCP", "TCP", true, "Required for peer transfers in this build.", { fixed: true });
field(network, "torrentUTP", "uTP", false, "This build supports TCP peer transfers only.", { fixed: true });
field(network, "torrentUPnP", "Automatic port mapping (UPnP)", false, "Gribble does not configure your router in this build.", { fixed: true });
field(network, "torrentInterface", "Bind to network interface", "", "Interface binding is unavailable in this build.", { fixed: true });
field(network, "torrentProxy", "Torrent proxy", "", "Proxy routing for all peer and discovery traffic is unavailable in this build.", { fixed: true });

const transfer = group("Manage download settings");
const tools = card(transfer, "Import, export or reset", "Review imported settings before applying them. Local folders and private credentials stay on this device.");
const actions = add(tools, "div", "", "download-actions");
const importButton = button(actions, "Import…", () => send("import"));
const exportButton = button(actions, "Export…", () => send("export"));
button(actions, "Reset download settings", () => {
    render({ ...saved, ...defaults, hostLimits: {}, tableLayout: standardLayout(), recentDirectories: [], recentMasks: [] });
    if (!restoreButton.disabled) restoreTypes();
    else setDirty();
    report("Review the defaults and apply to reset.");
});

function addHost(host, limit) {
    const row = add(hostRows, "div", "", "download-actions");
    const domain = add(row, "input");
    Object.assign(domain, { type: "text", placeholder: "example.org", maxLength: 253, value: host, required: true });
    domain.setAttribute("aria-label", tr("Domain"));
    const count = add(row, "input");
    Object.assign(count, { type: "number", min: 1, max: 8, value: limit, required: true });
    count.setAttribute("aria-label", tr("Active downloads"));
    row.addEventListener("input", setDirty);
    button(row, "Remove", () => { row.remove(); setDirty(); });
    return domain;
}

function showHistory() {
    historyText.textContent = tr("Folders") + " · " + draft.recentDirectories.length + "    " +
        tr("Masks") + " · " + draft.recentMasks.length + "    " +
        tr("Current batch") + " · " + draft.currentBatch + "    " + tr("Next batch") + " · " + draft.nextBatch;
}

function addPreset(preset) {
    const editor = add(presetRows, "details", "", "download-file-type");
    const summary = add(editor, "summary");
    const enabled = add(summary, "input");
    enabled.type = "checkbox";
    enabled.setAttribute("aria-label", tr("Enable file type") + " " + preset.label);
    enabled.checked = draft.enabledPresetIds.includes(preset.id);
    const title = add(summary, "span");
    title.textContent = preset.label;
    function disable() {
        draft.enabledPresetIds = draft.enabledPresetIds.filter(id => id !== preset.id);
    }
    enabled.addEventListener("change", () => {
        disable();
        if (enabled.checked) draft.enabledPresetIds.push(preset.id);
        setDirty();
    });
    for (const [key, name] of Object.entries({ label: "Name", extensions: "Extensions", mimeTypes: "MIME types", types: "Sources (link, media, text)", expression: "Regular expression" })) {
        const label = add(editor, "label", name, "inline-container");
        const input = add(label, "input");
        input.type = "text";
        const list = ["extensions", "mimeTypes", "types"].includes(key);
        input.value = list ? (preset[key] ?? []).join(", ") : preset[key] ?? "";
        if (list) input.placeholder = tr("Comma separated");
        else input.maxLength = key === "label" ? 128 : 256;
        input.required = key === "label";
        input.addEventListener("input", () => {
            preset[key] = list ? input.value.split(",").map(s => s.trim()).filter(Boolean) : input.value;
            if (key === "label") title.textContent = input.value;
            setDirty();
        });
    }
    button(editor, "Remove file type", () => {
        disable();
        draft.presets = draft.presets.filter(item => item !== preset);
        editor.remove();
        setDirty();
    });
    return editor;
}

const copy = data => JSON.parse(JSON.stringify(data));

function restoreTypes() {
    draft.presets = copy(catalog.presets);
    draft.enabledPresetIds = draft.presets.filter(item => item.active).map(item => item.id);
    presetRows.replaceChildren();
    draft.presets.forEach(addPreset);
    setDirty();
}

function showColumns() {
    columnRows.replaceChildren();
    const { order, widths, hidden } = draft.tableLayout;
    order.forEach((key, index) => {
        const row = add(columnRows, "div", "", "download-actions");
        const label = add(row, "label");
        const visible = add(label, "input");
        visible.type = "checkbox";
        visible.checked = !hidden.includes(key);
        visible.disabled = key === "file" || key === "status";
        visible.addEventListener("change", () => {
            if (visible.checked) hidden.splice(hidden.indexOf(key), 1);
            else hidden.push(key);
            setDirty();
        });
        add(label, "span", columnTitles[key]);
        const width = add(row, "input");
        Object.assign(width, { type: "number", min: 40, max: 1600, placeholder: tr("Auto"), value: widths[key] ?? "" });
        width.setAttribute("aria-label", tr(columnTitles[key]) + " " + tr("width"));
        width.addEventListener("input", () => {
            if (width.value) widths[key] = Number(width.value);
            else delete widths[key];
            setDirty();
        });
        for (const offset of [-1, 1]) {
            const target = index + offset;
            const move = button(row, offset < 0 ? "↑" : "↓", () => {
                [order[index], order[target]] = [order[target], order[index]];
                showColumns();
                setDirty();
            });
            move.disabled = target < 0 || target >= order.length;
            move.setAttribute("aria-label", tr(offset < 0 ? "Move up" : "Move down") + " " + tr(columnTitles[key]));
        }
    });
}

function render(preferences) {
    draft = copy(preferences);
    for (const [key, { control, options }] of fields) {
        if (options.global && privateSession) draft[key] = connectionSettings.get(key);
        if (control.type === "checkbox") control.checked = draft[key];
        else control.value = draft[key];
        control.disabled = !!options.fixed || (options.global && (privateSession || !connectionSettings.has(key)));
    }
    updateSeeding();
    showFolders();
    showHistory();
    hostRows.replaceChildren();
    for (const [domain, count] of Object.entries(draft.hostLimits)) addHost(domain, count);
    presetRows.replaceChildren();
    draft.presets.forEach(addPreset);
    showColumns();
}

function busy(value) {
    pending = value;
    for (const child of panel.querySelectorAll(".card")) child.toggleAttribute("inert", value);
    apply.disabled = discard.disabled = value;
}

busy(true);
discard.addEventListener("click", () => {
    busy(true);
    send("load");
});

apply.addEventListener("click", () => {
    for (const field of panel.querySelectorAll("input")) {
        if (field.disabled || field.checkValidity()) continue;
        const details = field.closest("details");
        if (details) details.open = true;
        report("Check the highlighted value and try again.", true);
        field.reportValidity();
        return;
    }
    const patch = {};
    for (const [key, { control, options }] of fields) {
        if (options.fixed) continue;
        draft[key] = control.type === "checkbox" ? control.checked : control.type === "number" ? Number(control.value) : control.value;
    }
    const limits = Object.create(null);
    for (const row of hostRows.children) {
        const [control, count] = row.querySelectorAll("input");
        const host = control.value.trim().toLowerCase();
        if (!host || Object.hasOwn(limits, host)) {
            report("Enter a unique domain for each override.", true);
            control.focus();
            return;
        }
        limits[host] = Number(count.value);
    }
    const changes = Object.create(null);
    for (const host of new Set([...Object.keys(saved.hostLimits), ...Object.keys(limits)]))
        if (limits[host] !== saved.hostLimits[host]) changes[host] = limits[host] ?? 0;
    if (Object.keys(changes).length) patch.hostLimits = changes;
    for (const key of [...Object.keys(defaults), "presets", "enabledPresetIds", "recentDirectories", "recentMasks", "tableLayout"]) {
        if (JSON.stringify(draft[key]) === JSON.stringify(saved[key])) continue;
        if (fields.get(key)?.options.global) {
            if (!privateSession && connectionSettings.has(key))
                stagedConnections.push({ name: "downloads." + key, value: draft[key] });
        } else patch[key] = draft[key];
    }
    busy(true);
    if (Object.keys(patch).length) send("apply", { preferences: patch });
    else send("load");
});

document.addEventListener("WebUIMessage", event => {
    const { name, data } = event.detail;
    if (name === "loadSettings" && data.configVariableDefinitions) {
        for (const { name, value } of data.configVariableDefinitions) {
            if (!name.startsWith("downloads.")) continue;
            const key = name.slice("downloads.".length);
            const field = fields.get(key);
            if (!field?.options.global) continue;
            const effective = typeof value === "number" ? Math.min(16, Math.max(1, value)) : value;
            connectionSettings.set(key, effective);
            if (saved && apply.disabled && !pending) {
                saved[key] = draft[key] = effective;
                field.control.disabled = privateSession;
                if (field.control.type === "checkbox") field.control.checked = effective;
                else field.control.value = effective;
            }
        }
    } else if (name === "loadFeatures" && !saved) {
        if (data.downloadPreferences) send("load");
        else {
            for (const child of panel.querySelectorAll(".card, .card-title")) child.hidden = true;
            report("Manage downloads in your browser’s download manager.");
        }
    } else if (name === "downloadAssociations") {
        associationNames.textContent = ".torrent · " + (data.torrent || tr("No default")) + "    " + tr("Magnet links") + " · " + (data.magnet || tr("No default"));
    } else if (name === "downloadFolderChosen" && folders.has(data.key)) {
        draft[data.key] = data.folder;
        showFolders();
        setDirty();
    } else if (name === "downloadPreferencesError") {
        stagedConnections = [];
        if (saved) busy(false);
        else discard.disabled = false;
        report(data, true);
    } else if (name === "downloadPreferencesStatus") {
        report(data);
    } else if (name === "downloadPreferences") {
        if (data.external && (pending || !apply.disabled)) {
            report("Downloads changed elsewhere. Discard to refresh, or apply your edited fields.");
            return;
        }
        if (data.canCheckAssociations) checkAssociations.hidden = false;
        catalog = data.catalog ?? catalog;
        restoreButton.disabled = !Array.isArray(catalog?.presets);
        systemFolder = data.defaultFolder;
        privateSession = data.private;
        // Only commit global edits after the Hub has accepted this submission.
        for (const setting of stagedConnections) {
            connectionSettings.set(setting.name.slice("downloads.".length), setting.value);
            ladybird.sendMessage("setConfigVariable", setting);
        }
        stagedConnections = [];
        saved = { ...defaults, presets: catalog?.presets ?? [], ...data.preferences, ...Object.fromEntries(connectionSettings) };
        render(saved);
        busy(false);
        apply.disabled = discard.disabled = true;
        importButton.disabled = exportButton.disabled = false;
        report(privateSession ? "Private session only" : "Torrent changes can affect active transfers");
    }
});
