import { createRadialPreview } from "./radial-preview.js";

const DEFAULT_MOUSE = {
    version: 1,
    mode: "gestures",
    radial: {
        holdDelayMs: 220, quickClick: "native", selectionMode: "hybrid", includeChromeMenus: true,
        style: "web", layout: "petals", submenuLayout: "fan", radius: 110, nodeSize: 54, ringGap: 76, viewMode: "icons-labels", hoverRingLabels: true, showConnections: true,
        itemsPerRing: 8, startAngle: -90, clockwise: true, fanSweep: 150, submenuCurve: 0.55,
        submenuDistance: 150, submenuDelayMs: 160, deadZone: 26, hysteresis: 12,
        centerAction: "back", edgePolicy: "flow", nativePlacement: "mixed", showLabels: true,
        labelWidth: 148, showDisabled: true, dimOpacity: 0.12, menuOpacity: 0.98,
        motionEnabled: true, stiffness: 240, damping: 22, mass: 1, attraction: 0.22,
        repulsion: 0.15, hoverScale: 1.18, animatedHitTargets: false,
        respectReducedMotion: true, showCustomWhenPageSuppressesMenu: false,
        entries: [
            { id: "default-back", kind: "command", label: "Back", command: "COMMAND_PAGE_BACK", url: "", background: false, contexts: ["all"], children: [] },
            { id: "default-reload", kind: "command", label: "Reload", command: "COMMAND_PAGE_REFRESH", url: "", background: false, contexts: ["all"], children: [] },
            { id: "default-new-tab", kind: "command", label: "New tab", command: "COMMAND_NEW_TAB", url: "", background: false, contexts: ["all"], children: [] },
            { id: "default-settings", kind: "command", label: "Settings", command: "COMMAND_OPEN_SETTINGS", url: "", background: false, contexts: ["all"], children: [] },
            { id: "default-block-site", kind: "command", label: "Toggle site adblock", command: "COMMAND_SITE_TOGGLE_CONTENT_BLOCKER", url: "", background: false, contexts: ["all"], children: [] },
            { id: "default-screenshot", kind: "command", label: "Take screenshot", command: "COMMAND_PAGE_TAKE_SCREENSHOT", url: "", background: false, contexts: ["page"], children: [] },
            { id: "default-reset-zoom", kind: "command", label: "Reset zoom", command: "COMMAND_PAGE_ZOOM_RESET", url: "", background: false, contexts: ["all"], children: [] },
            { id: "default-quick-download", kind: "command", label: "Quick download", command: "COMMAND_QUICK_DOWNLOAD", url: "", background: false, contexts: ["page", "link", "image", "media"], children: [] },
            { id: "default-open-downloads", kind: "command", label: "Open downloads", command: "COMMAND_OPEN_DOWNLOADS", url: "", background: false, contexts: ["all"], children: [] },
            { id: "default-collect-selection", kind: "command", label: "Collect links from selection", command: "COMMAND_COLLECT_LINKS_FROM_SELECTION", url: "", background: false, contexts: ["selection"], children: [] },
            { id: "default-download-selection", kind: "command", label: "Download all files in selection", command: "COMMAND_DOWNLOAD_ALL_FILES_FROM_SELECTION", url: "", background: false, contexts: ["selection"], children: [] },
            { id: "default-download-media-selection", kind: "command", label: "Download all media in selection", command: "COMMAND_DOWNLOAD_ALL_MEDIA_FROM_SELECTION", url: "", background: false, contexts: ["selection"], children: [] },
            { id: "default-copy-links-selection", kind: "command", label: "Copy all links from selection", command: "COMMAND_COPY_ALL_LINKS_FROM_SELECTION", url: "", background: false, contexts: ["selection"], children: [] },
            { id: "default-copy-media-selection", kind: "command", label: "Copy all media URLs from selection", command: "COMMAND_COPY_ALL_MEDIA_URLS_FROM_SELECTION", url: "", background: false, contexts: ["selection"], children: [] },
            { id: "default-open-links-selection", kind: "command", label: "Open all links from selection", command: "COMMAND_OPEN_ALL_LINKS_FROM_SELECTION", url: "", background: false, contexts: ["selection"], children: [] },
        ],
    },
};

const CONTEXTS = ["all", "page", "link", "image", "media", "editable", "selection"];
const PREVIEW_HOMES = [
    { id: "preview-home-navigation", label: uiText("Navigation"), icon: "page-refresh.svg", entryIds: ["default-back", "default-reload"] },
    { id: "preview-home-context", label: uiText("Context"), icon: "browser-action.svg", entryIds: ["default-collect-selection", "default-download-selection", "default-copy-links-selection"] },
    { id: "preview-home-page", label: uiText("Page"), icon: "page-view-source.svg", entryIds: ["default-screenshot", "default-reset-zoom"] },
    { id: "preview-home-tabs", label: uiText("Tabs & stacks"), icon: "new-tab.svg", entryIds: ["default-new-tab"] },
    { id: "preview-home-site", label: uiText("Site controls"), icon: "page-toggle-force-dark.svg", entryIds: ["default-block-site"] },
    { id: "preview-home-tools", label: uiText("Tools"), icon: "open-settings.svg", entryIds: ["default-settings", "default-quick-download", "default-open-downloads"] },
    { id: "preview-home-shortcuts", label: uiText("Shortcuts"), icon: "folder.svg" },
];
const WEB_FOLDERS = [
    { id: "web-downloads", label: uiText("Downloads"), commands: ["COMMAND_OPEN_DOWNLOADS", "COMMAND_QUICK_DOWNLOAD", "COMMAND_COLLECT_LINKS_FROM_SELECTION", "COMMAND_DOWNLOAD_ALL_FILES_FROM_SELECTION", "COMMAND_DOWNLOAD_ALL_MEDIA_FROM_SELECTION", "COMMAND_DOWNLOAD_HOVERED_LINK", "COMMAND_SAVE_HOVERED_LINK_AS"] },
    { id: "web-bookmarks", label: uiText("Bookmarks"), commands: ["COMMAND_OPEN_BOOKMARKS", "COMMAND_PAGE_TOGGLE_BOOKMARK", "COMMAND_ADD_BOOKMARK_ALL_TABS", "COMMAND_TOGGLE_BOOKMARKS_BAR"] },
    { id: "web-zoom", label: uiText("Zoom"), commands: ["COMMAND_PAGE_ZOOM_IN", "COMMAND_PAGE_ZOOM_OUT", "COMMAND_PAGE_ZOOM_RESET"] },
    { id: "web-site", label: uiText("Site controls"), commands: ["COMMAND_PAGE_SITE_SETTINGS", "COMMAND_OPEN_PERMISSIONS_SETTINGS", "COMMAND_OPEN_BLOCKING_SETTINGS", "COMMAND_SITE_TOGGLE_CONTENT_BLOCKER"] },
    { id: "web-scripts", label: uiText("Scripts & styles"), commands: ["COMMAND_OPEN_CUSTOMIZATIONS", "COMMAND_SITE_TOGGLE_USERSCRIPTS", "COMMAND_SITE_TOGGLE_USER_STYLES"] },
    { id: "web-windows", label: uiText("Windows"), commands: ["COMMAND_OPEN_NEW_WINDOW", "COMMAND_OPEN_NEW_PRIVATE_WINDOW", "COMMAND_TOGGLE_FULLSCREEN", "COMMAND_TOGGLE_SIDEBAR", "COMMAND_TOGGLE_MENU_BAR"] },
    { id: "web-tools", label: uiText("Tools"), commands: ["COMMAND_OPEN_TASK_MANAGER", "COMMAND_TOGGLE_DEVTOOLS", "COMMAND_HIBERNATE_BACKGROUND_TABS"] },
    { id: "web-selection", label: uiText("Selection"), commands: ["COMMAND_COPY_ALL_LINKS_FROM_SELECTION", "COMMAND_COPY_ALL_MEDIA_URLS_FROM_SELECTION", "COMMAND_OPEN_ALL_LINKS_FROM_SELECTION"] },
];
const PREVIEW_HOME_BY_ID = new Map([...PREVIEW_HOMES, ...WEB_FOLDERS].map(home => [home.id, home]));
const SHORTCUTS_HOME_ID = "preview-home-shortcuts";
const BUILTIN_ALIAS_COMMANDS = new Map([
    ["default-back", "COMMAND_PAGE_BACK"],
    ["default-reload", "COMMAND_PAGE_REFRESH"],
    ["default-new-tab", "COMMAND_NEW_TAB"],
    ["default-settings", "COMMAND_OPEN_SETTINGS"],
    ["default-block-site", "COMMAND_SITE_TOGGLE_CONTENT_BLOCKER"],
    ["default-screenshot", "COMMAND_PAGE_TAKE_SCREENSHOT"],
    ["default-reset-zoom", "COMMAND_PAGE_ZOOM_RESET"],
    ["default-quick-download", "COMMAND_QUICK_DOWNLOAD"],
    ["default-open-downloads", "COMMAND_OPEN_DOWNLOADS"],
    ["default-collect-selection", "COMMAND_COLLECT_LINKS_FROM_SELECTION"],
    ["default-download-selection", "COMMAND_DOWNLOAD_ALL_FILES_FROM_SELECTION"],
    ["default-download-media-selection", "COMMAND_DOWNLOAD_ALL_MEDIA_FROM_SELECTION"],
    ["default-copy-links-selection", "COMMAND_COPY_ALL_LINKS_FROM_SELECTION"],
    ["default-copy-media-selection", "COMMAND_COPY_ALL_MEDIA_URLS_FROM_SELECTION"],
    ["default-open-links-selection", "COMMAND_OPEN_ALL_LINKS_FROM_SELECTION"],
]);
const NATIVE_ALIAS_STOCK_IDS = new Set(["default-back", "default-reload"]);
const NATIVE_HOME_SAMPLES = new Map([
    ["preview-home-navigation", [
        { id: "native-nav-back", aliasId: "default-back", contexts: ["page"], label: "Native sample · Back", icon: "page-back.svg" },
        { id: "native-nav-forward", contexts: ["page"], label: "Native sample · Forward", icon: "page-forward.svg" },
        { id: "native-nav-reload", aliasId: "default-reload", contexts: ["page"], label: "Native sample · Reload", icon: "page-refresh.svg" },
    ]],
    ["preview-home-page", [
        { id: "native-page-source", contexts: ["page"], label: "Native sample · View page source", icon: "page-view-source.svg" },
        { id: "native-page-report", contexts: ["page"], label: "Native sample · Report website issue", icon: "page-report-issue.svg" },
        { id: "native-page-screenshot", contexts: ["page"], label: "Native sample · Take screenshot", icon: "page-take-screenshot.svg" },
    ]],
    ["preview-home-tools", [
        { id: "native-tools-quick-download", contexts: ["page", "link", "image", "media"], label: "Native sample · Quick download", icon: "download-hovered-link.svg" },
        { id: "native-tools-open-downloads", label: "Native sample · Open downloads", icon: "open-downloads.svg" },
        { id: "native-tools-collect-selection", contexts: ["selection"], label: "Native sample · Collect links from selection", icon: "download-hovered-link.svg" },
        { id: "native-tools-download-selection", contexts: ["selection"], label: "Native sample · Download all files in selection", icon: "open-downloads.svg" },
        { id: "native-tools-download-media-selection", contexts: ["selection"], label: "Native sample · Download all media in selection", icon: "image-save.svg" },
        { id: "native-tools-copy-links-selection", contexts: ["selection"], label: "Native sample · Copy all links from selection", icon: "edit-copy.svg" },
        { id: "native-tools-copy-media-selection", contexts: ["selection"], label: "Native sample · Copy all media URLs from selection", icon: "image-copy.svg" },
        { id: "native-tools-open-links-selection", contexts: ["selection"], label: "Native sample · Open all links from selection", icon: "new-tab-link.svg" },
    ]],
    ["preview-home-site", [
        { id: "native-site-block-element", label: "Native sample · Block element", icon: "page-block-element.svg" },
        { id: "native-site-temporary-hide", label: "Native sample · Temporarily hide element", icon: "page-zap-element.svg" },
    ]],
]);
const FIELD_MENUS = [
    { id: "motion", title: uiText("Motion") },
    { id: "more", title: uiText("More"), open: true },
];
const FIELD_GROUPS = [
    { id: "activation", menu: "more", title: uiText("Activation and selection"), fields: ["holdDelayMs", "selectionMode", "includeChromeMenus"] },
    { id: "layout", menu: "more", title: uiText("Layout and placement"), fields: ["layout", "radius", "nodeSize", "itemsPerRing", "startAngle", "clockwise", "edgePolicy"] },
    { id: "submenus", menu: "more", title: uiText("Submenus and targeting"), fields: ["submenuLayout", "ringGap", "fanSweep", "submenuCurve", "submenuDistance", "submenuDelayMs", "deadZone", "hysteresis", "centerAction"] },
    { id: "motion", menu: "motion", title: uiText("Motion and gravity"), fields: ["motionEnabled", "stiffness", "damping", "mass", "attraction", "repulsion", "respectReducedMotion"] },
    { id: "advanced", menu: "more", title: uiText("Advanced"), fields: ["animatedHitTargets", "showCustomWhenPageSuppressesMenu"] },
];
const FIELDS = {
    holdDelayMs: { label: uiText("Hold before opening"), type: "range", min: 0, max: 1200, step: 10, unit: "ms", help: uiText("Shorter waits open the custom menu sooner; 0 opens on press.") },
    quickClick: { label: uiText("Quick right-click"), type: "select", values: ["native", "radial"], labels: [uiText("Use the native menu"), uiText("Open the radial menu")] , help: uiText("A quick click does not wait for the hold timer.") },
    selectionMode: { label: uiText("Choose an item"), type: "select", values: ["hybrid", "release", "click"], labels: [uiText("Hybrid: release a chosen item; click to keep open"), uiText("Release to choose"), uiText("Click to choose")] , help: uiText("Hybrid preserves fast release selection and supports deliberate submenu browsing.") },
    includeChromeMenus: { label: uiText("Include native page context actions"), type: "bool", help: uiText("Keeps page, link, image, media, selection, and editing actions in the radial hierarchy. Toolbar, tab, and stack menus remain conventional.") },
    style: { label: uiText("Menu style"), type: "select", values: ["web", "true-radial", "full-true-radial", "hex-radial"], labels: [uiText("Web"), uiText("True radial"), uiText("Full true radial"), uiText("Hex radial")], help: uiText("Web expands folders around their parent. True radial uses rings. Hex radial groups commands in honeycomb rings. Full true radial puts commands directly on the rings.") },
    layout: { label: uiText("Root layout"), type: "select", values: ["wheel", "petals", "curved", "spiral"], labels: [uiText("Wheel"), uiText("Petals"), uiText("Curved fan"), uiText("Spiral")], help: uiText("Changes root item placement in the preview and radial menu.") },
    submenuLayout: { label: uiText("Submenu layout"), type: "select", values: ["fan", "rings", "replace"], labels: [uiText("Fan outward"), uiText("Concentric rings"), uiText("Replace current items")], help: uiText("Controls how a folder's children are placed.") },
    radius: { label: uiText("Root radius"), type: "range", min: 48, max: 260, step: 1, unit: "px", help: uiText("Distance from the press origin to the first item ring.") },
    nodeSize: { label: uiText("Item size"), type: "range", min: 28, max: 100, step: 1, unit: "px", help: uiText("Larger targets are easier to hit but occupy more screen space.") },
    ringGap: { label: uiText("Ring spacing"), type: "range", min: 28, max: 160, step: 1, unit: "px", help: uiText("Distance between rings and submenu levels.") },
    itemsPerRing: { label: uiText("Items per ring"), type: "range", min: 4, max: 16, step: 1, unit: "items", integer: true, help: uiText("Additional entries continue onto another ring.") },
    startAngle: { label: uiText("Starting angle"), type: "range", min: -360, max: 360, step: 1, unit: "deg", help: uiText("Rotates the first item around the pointer origin.") },
    clockwise: { label: uiText("Arrange clockwise"), type: "bool", help: uiText("Turn off to arrange items counterclockwise.") },
    fanSweep: { label: uiText("Fan sweep"), type: "range", min: 45, max: 300, step: 1, unit: "deg", help: uiText("Angular spread of a curved fan or submenu.") },
    submenuCurve: { label: uiText("Submenu curve"), type: "range", min: -1, max: 1, step: 0.01, help: uiText("Bends child placement toward or away from the root path.") },
    submenuDistance: { label: uiText("Submenu distance"), type: "range", min: 48, max: 300, step: 1, unit: "px", help: uiText("Travel distance from a folder to its child menu.") },
    submenuDelayMs: { label: uiText("Open submenu after"), type: "range", min: 0, max: 1000, step: 10, unit: "ms", help: uiText("Dwell time before opening a submenu.") },
    deadZone: { label: uiText("Center dead zone"), type: "range", min: 8, max: 100, step: 1, unit: "px", help: uiText("Pointer radius around the origin that does not select an item.") },
    hysteresis: { label: uiText("Selection hysteresis"), type: "range", min: 0, max: 48, step: 1, unit: "px", help: uiText("Keeps a choice stable near item boundaries.") },
    centerAction: { label: uiText("Center action"), type: "select", values: ["back", "cancel"], labels: [uiText("Go back"), uiText("Cancel menu")], help: uiText("The center node remains a safe way to leave the current level.") },
    edgePolicy: { label: uiText("Near screen edges"), type: "select", values: ["flow", "fit", "clamp"], labels: [uiText("Soft space-filling flow"), uiText("Fit menu on screen"), uiText("Clamp the origin")], help: uiText("Flow packs full-size targets into available edge or corner space. Preview the origin at an edge or corner above.") },
    hoverRingLabels: { label: uiText("Reveal true radial labels on hover"), type: "bool", help: uiText("With icons and labels, show the label of the pointed or keyboard-focused action.") },
    viewMode: { label: uiText("Icon and label layout"), type: "select", values: ["icons-labels", "icons", "labels"], labels: [uiText("Icons and labels"), uiText("Icons only"), uiText("Labels only")], help: uiText("Controls how radial targets are presented. Native actions keep their own icon when available.") },
    showConnections: { label: uiText("Show radial connections"), type: "bool", help: uiText("Draw subtle connectors between the menu origin and its targets.") },
    labelWidth: { label: uiText("Maximum label width"), type: "range", min: 72, max: 240, step: 1, unit: "px", help: uiText("Wraps long names instead of clipping them.") },
    showDisabled: { label: uiText("Show unavailable actions"), type: "bool", help: uiText("Keep actions visible when their current context cannot use them.") },
    menuOpacity: { label: uiText("Menu opacity"), type: "range", min: 0.4, max: 1, step: 0.01, help: uiText("Controls menu surface transparency.") },
    motionEnabled: { label: uiText("Animate menu motion"), type: "bool", help: uiText("Use bounded spring motion when the menu opens and items change.") },
    stiffness: { label: uiText("Spring stiffness"), type: "range", min: 40, max: 700, step: 1, help: uiText("Higher values settle toward the target position faster.") },
    damping: { label: uiText("Spring damping"), type: "range", min: 1, max: 70, step: 1, help: uiText("Higher values reduce overshoot and bouncing.") },
    mass: { label: uiText("Motion mass"), type: "range", min: 0.2, max: 4, step: 0.1, help: uiText("Heavier motion accelerates more slowly.") },
    attraction: { label: uiText("Attraction"), type: "range", min: 0, max: 1, step: 0.01, help: uiText("Strength of preview attraction toward the active pointer/selection.") },
    repulsion: { label: uiText("Repulsion"), type: "range", min: 0, max: 1, step: 0.01, help: uiText("Separates items that approach each other during spring motion.") },
    hoverScale: { label: uiText("Hover scale"), type: "range", min: 1, max: 1.6, step: 0.01, help: uiText("Size multiplier for the currently highlighted item.") },
    animatedHitTargets: { label: uiText("Move hit targets with animation (experimental)"), type: "bool", help: uiText("By default hit targets stay in logical positions while artwork animates.") },
    respectReducedMotion: { label: uiText("Respect reduced-motion preference"), type: "bool", help: uiText("Uses static menu placement when the system requests reduced motion.") },
    showCustomWhenPageSuppressesMenu: { label: uiText("Show shortcuts if the page suppresses its menu"), type: "bool", help: uiText("Opt-in shortcuts-only fallback; it never fabricates page resource actions.") },
};

const clone = value => JSON.parse(JSON.stringify(value));
const modeInputs = [...document.querySelectorAll("input[name='mouse-mode']")];
const modeStatus = document.querySelector("#mouse-mode-status");
const radialStatus = document.querySelector("#mouse-radial-status");
const applyStatus = document.querySelector("#mouse-apply-status");
const fieldsRoot = document.querySelector("#mouse-radial-fields");
const entryTree = document.querySelector("#mouse-entry-tree");
const entryInspector = document.querySelector("#mouse-entry-inspector");
const previewSvg = document.querySelector("#mouse-radial-preview");
const jsonEditor = document.querySelector("#mouse-json");
const applyButton = document.querySelector("#mouse-apply");
const modeApplyButton = document.querySelector("#mouse-mode-apply");
const quickRadialToggle = document.querySelector("#mouse-quick-radial");
const previewAnchor = document.querySelector("#mouse-preview-anchor");
const previewFlowNote = document.querySelector("#mouse-preview-flow-note");
const commandSelect = document.querySelector("#mouse-add-command-select");
const inspectorCommand = document.querySelector("#mouse-entry-command");
const inspectorLabel = document.querySelector("#mouse-entry-label");
const inspectorUrl = document.querySelector("#mouse-entry-url");
const inspectorBackground = document.querySelector("#mouse-entry-background");
const inspectorContexts = document.querySelector("#mouse-entry-contexts");
const folderTarget = document.querySelector("#mouse-entry-target-folder");
const previewContext = document.querySelector("#mouse-preview-context");
const playground = document.querySelector("#mouse-playground");
const floatingMenu = document.querySelector("#mouse-floating-menu");
const dragHandle = document.querySelector("#mouse-preview-drag-handle");
const libraryDetails = document.querySelector("#mouse-library-details");

let saved = clone(DEFAULT_MOUSE);
let draft = clone(DEFAULT_MOUSE);
let dirty = false;
let hasLoaded = false;
let pendingRevision = null;
let pendingConfiguration = null;
let revision = 0;
let catalog = [];
let catalogById = new Map();
let selectedEntryId = "default-back";
let selectedParentId = null;
let previewParentId = null;
let previewHomeId = null;
let pendingDeleteId = null;
const fieldInputs = new Map();

const preview = createRadialPreview(previewSvg, {
    select: id => { selectedEntryId = id; libraryDetails.open = true; renderEditor(); },
    reorder: reorderEntries,
    pageChanged: updatePreviewFlowNote,
    enter: id => enterPreviewBranch(id),
    back: () => leaveFolder(),
    cancel: () => { previewParentId = null; previewHomeId = null; selectedEntryId = null; renderEditor(); setStatus(uiText("Preview closed. No browser command was run.")); },
});

function updatePreviewFlowNote()
{
    const total = Number(previewSvg.dataset.flowTotalEntries) || 0;
    const canvasCount = Number(previewSvg.dataset.flowCanvasEntries) || 0;
    const canvasSummary = canvasCount === total
        ? uiText`The preview lays out all ${total} visible entries.`
        : uiText`The preview lays out ${canvasCount} entries; all ${total} remain available through the preview pages and shortcut tree.`;
    const style = draft.radial.style ?? "web";
    const flatStyle = style === "full-true-radial";
    const ringStyle = style === "hex-radial" || style === "true-radial" || style === "full-true-radial";
    const flatNote = flatStyle ? uiText("Full true radial shows every command directly.") : style === "hex-radial" ? uiText("Hex radial groups commands in honeycomb rings.") : uiText("True radial uses circular rings.")
    if (ringStyle) {
        previewFlowNote.textContent = uiText`${flatNote} The wheel fits on one page. ${canvasSummary}`;
        return;
    }
    previewFlowNote.textContent = uiText`Web keeps commands around the pointer. Open a folder to see its actions. ${canvasSummary}`;
}

const sample = document.querySelector("#radial-sample");
sample.addEventListener("toggle", renderPreview);

function renderPreview()
{
    if (!sample.open || !hasLoaded) {
        preview.stop();
        return;
    }
    preview.render(draft.radial, currentPreviewEntries(), null, previewContext.value, previewParentId !== null || previewHomeId !== null, previewAnchor.value, true);
    updatePreviewFlowNote();
}

function setStatus(message, isError = false)
{
    for (const status of [applyStatus, radialStatus]) {
        status.setAttribute("role", isError ? "alert" : "status");
        status.textContent = message;
    }
}

function contextMatches(entry, context)
{
    return !Array.isArray(entry.contexts) || entry.contexts.includes("all") || entry.contexts.includes(context);
}

function findEntry(id, nodes = draft.radial.entries, parent = null, depth = 1)
{
    for (let index = 0; index < nodes.length; ++index) {
        const entry = nodes[index];
        if (entry.id === id)
            return { entry, siblings: nodes, index, parent, depth };
        if (entry.kind === "submenu") {
            const found = findEntry(id, entry.children ?? [], entry, depth + 1);
            if (found)
                return found;
        }
    }
    return null;
}

function walkEntries(nodes, visitor, parent = null, depth = 1)
{
    for (const entry of nodes) {
        visitor(entry, parent, depth);
        if (entry.kind === "submenu")
            walkEntries(entry.children ?? [], visitor, entry, depth + 1);
    }
}

function descendantsOf(id)
{
    const found = findEntry(id);
    const result = new Set([id]);
    if (!found || found.entry.kind !== "submenu")
        return result;
    walkEntries(found.entry.children ?? [], entry => result.add(entry.id));
    return result;
}

function parentEntries(parentId)
{
    if (parentId === null)
        return draft.radial.entries;
    const parent = findEntry(parentId)?.entry;
    return parent?.kind === "submenu" ? parent.children : null;
}

let generatedIdSequence = 0;

function newId()
{
    let randomSuffix = null;
    try {
        const getRandomValues = globalThis.crypto?.getRandomValues;
        if (typeof getRandomValues === "function") {
            const words = getRandomValues.call(globalThis.crypto, new Uint32Array(2));
            randomSuffix = [...words].map(word => word.toString(36)).join("-");
        }
    } catch {
        // These IDs are local tree keys, not security tokens; use the collision-checked fallback below.
    }
    let id;
    do {
        const suffix = randomSuffix ?? `${Date.now().toString(36)}-${(++generatedIdSequence).toString(36)}`;
        id = `mouse-${suffix}`;
        randomSuffix = null;
    } while (findEntry(id));
    return id;
}

function numberOfEntries(nodes = draft.radial.entries)
{
    return nodes.reduce((sum, entry) => sum + 1 + (entry.kind === "submenu" ? numberOfEntries(entry.children ?? []) : 0), 0);
}

function validateEntry(entry, ids, depth, count)
{
    if (!entry || typeof entry !== "object" || Array.isArray(entry))
        return uiText("A shortcut entry is malformed.");
    count.value++;
    if (count.value > 128 || depth > 8)
        return uiText("The shortcut tree is limited to 128 items and 8 levels.");
    if (typeof entry.id !== "string" || !/^[A-Za-z0-9_-]{1,64}$/.test(entry.id) || new TextEncoder().encode(entry.id).byteLength > 64 || ids.has(entry.id))
        return uiText("Shortcut IDs must be unique and contain 1–64 letters, numbers, underscores, or hyphens.");
    ids.add(entry.id);
    if (!["command", "url", "submenu"].includes(entry.kind))
        return uiText`Shortcut ${entry.id} has an unsupported item type.`;
    if (typeof entry.label !== "string" || new TextEncoder().encode(entry.label).byteLength > 80)
        return uiText`Shortcut ${entry.id} has a label longer than 80 UTF-8 bytes.`;
    if (typeof entry.background !== "boolean")
        return uiText`Shortcut ${entry.id} has an invalid background-tab setting.`;
    if (!Array.isArray(entry.contexts) || entry.contexts.length === 0 || entry.contexts.length > CONTEXTS.length || entry.contexts.some(context => !CONTEXTS.includes(context)) || new Set(entry.contexts).size !== entry.contexts.length || (entry.contexts.includes("all") && entry.contexts.length !== 1))
        return uiText`Shortcut ${entry.id} has invalid context choices. Choose one or more contexts, or All by itself.`;
    if (entry.kind === "command") {
        if (typeof entry.command !== "string" || !/^[A-Z0-9_]{1,128}$/.test(entry.command) || entry.url !== "" || !Array.isArray(entry.children) || entry.children.length !== 0)
            return uiText`Shortcut ${entry.id} has an invalid command payload.`;
    } else if (entry.kind === "url") {
        if (typeof entry.url !== "string" || new TextEncoder().encode(entry.url).byteLength > 2048 || entry.command !== "" || !Array.isArray(entry.children) || entry.children.length !== 0)
            return uiText`Shortcut ${entry.id} has an invalid URL payload.`;
        try {
            const url = new URL(entry.url);
            if (!["http:", "https:", "about:"].includes(url.protocol) || (["http:", "https:"].includes(url.protocol) && (!url.hostname || url.username || url.password)))
                return uiText`Shortcut ${entry.id} must use an http, https, or about URL without credentials.`;
        } catch {
            return uiText`Shortcut ${entry.id} must use a valid http, https, or about URL.`;
        }
    } else {
        if (entry.command !== "" || entry.url !== "" || !Array.isArray(entry.children))
            return uiText`Folder ${entry.label || entry.id} has invalid command, URL, or child fields.`;
        for (const child of entry.children) {
            const error = validateEntry(child, ids, depth + 1, count);
            if (error)
                return error;
        }
    }
    return null;
}

function normalizeDecodedEntry(entry)
{
    if (!entry || typeof entry !== "object" || Array.isArray(entry))
        return;
    if (!Object.hasOwn(entry, "background")) entry.background = false;
    if (!Object.hasOwn(entry, "contexts")) entry.contexts = ["all"];
    if (!Object.hasOwn(entry, "command")) entry.command = "";
    if (!Object.hasOwn(entry, "url")) entry.url = "";
    if (!Object.hasOwn(entry, "children")) entry.children = [];
    if (Array.isArray(entry.children))
        entry.children.forEach(normalizeDecodedEntry);
}

function normalizeConfiguration(configuration)
{
    const config = clone(configuration);
    if (!config || typeof config !== "object" || !config.radial || typeof config.radial !== "object")
        return config;
    const radial = config.radial;
    if (!Object.hasOwn(radial, "style") || radial.style === "full-web")
        radial.style = "web";
    if (!Object.hasOwn(radial, "viewMode"))
        radial.viewMode = radial.showLabels === false ? "icons" : "icons-labels";
    if (!Object.hasOwn(radial, "hoverRingLabels"))
        radial.hoverRingLabels = true;
    if (!Object.hasOwn(radial, "showConnections"))
        radial.showConnections = true;
    radial.showLabels = radial.viewMode !== "icons";
    if (!Number.isFinite(radial.dimOpacity))
        radial.dimOpacity = DEFAULT_MOUSE.radial.dimOpacity ?? 0.12;
    return config;
}

function validateConfiguration(config)
{
    if (!config || typeof config !== "object" || Array.isArray(config) || config.version !== 1 || !["native", "gestures", "radial", "combined"].includes(config.mode))
        return uiText("Mouse settings have an unsupported version or mode.");
    const radial = config.radial;
    if (!radial || typeof radial !== "object" || Array.isArray(radial))
        return uiText("Mouse radial settings are missing.");
    if (Object.hasOwn(radial, "nativePlacement") && !["mixed", "branch"].includes(radial.nativePlacement))
        return uiText("Legacy native action placement has an unsupported choice.");
    for (const [key, definition] of Object.entries(FIELDS)) {
        const value = radial[key];
        if (definition.type === "bool") {
            if (typeof value !== "boolean")
                return uiText`${definition.label} must be on or off.`;
        } else if (definition.type === "select") {
            if (!definition.values.includes(value))
                return uiText`${definition.label} has an unsupported choice.`;
        } else if (typeof value !== "number" || !Number.isFinite(value) || value < definition.min || value > definition.max || (definition.integer && !Number.isInteger(value))) {
            return uiText`${definition.label} must be between ${definition.min} and ${definition.max}${definition.unit ? ` ${definition.unit}` : ""}.`;
        }
    }
    if (typeof radial.dimOpacity !== "number" || !Number.isFinite(radial.dimOpacity) || radial.dimOpacity < 0 || radial.dimOpacity > 0.65)
        return uiText("The retained legacy background-dim value must be between 0 and 0.65.");
    if (!Array.isArray(radial.entries))
        return uiText("The shortcut tree must be a list.");
    const ids = new Set();
    const count = { value: 0 };
    for (const entry of radial.entries) {
        const error = validateEntry(entry, ids, 1, count);
        if (error)
            return error;
    }
    if (new TextEncoder().encode(JSON.stringify(config)).byteLength > 64 * 1024)
        return uiText("Mouse settings exceed 64 KiB.");
    return null;
}

function updateApplyButton()
{
    const error = validateConfiguration(draft);
    const disabled = !hasLoaded || pendingRevision !== null || !dirty || error !== null;
    applyButton.disabled = disabled;
    modeApplyButton.disabled = disabled;
    if (error && dirty)
        setStatus(error, true);
}

function markDirty(message = uiText("Mouse changes are a draft until Apply."))
{
    draft.radial.showLabels = draft.radial.viewMode !== "icons";
    dirty = JSON.stringify(draft) !== JSON.stringify(saved);
    updateApplyButton();
    if (!validateConfiguration(draft))
        setStatus(dirty ? message : uiText("Draft matches saved Mouse settings."));
    renderModeStatus();
    renderPreview();
}

function renderModeStatus()
{
    for (const input of modeInputs)
        input.checked = input.value === draft.mode;
    quickRadialToggle.checked = draft.radial.quickClick === "radial";
    quickRadialToggle.disabled = draft.mode !== "radial";
    const web = draft.radial.style === "web";
    previewAnchor.disabled = !web;
    for (const key of ["submenuLayout", "edgePolicy"]) {
        const input = fieldInputs.get(key)?.primary;
        if (input) {
            input.disabled = web;
            input.value = web ? (key === "edgePolicy" ? "flow" : "fan") : draft.radial[key];
        }
    }
    const label = draft.mode === "radial" ? uiText("Radial menu") : draft.mode === "native" ? uiText("Native context menus") : draft.mode === "combined" ? uiText("Combined gestures and radial menu") : uiText("Mouse gestures");
    modeStatus.textContent = uiText`Selected mode: ${label}. Gesture bindings stay saved and available when you switch modes.`;
    const note = draft.mode === "combined"
        ? uiText("Combined uses a quick tap for the native menu, a hold for Radial, and movement during the hold for a gesture. Shift + right-click always opens the native menu.")
        : draft.mode === "radial"
            ? uiText("Radial mode uses the quick-click option above. Shift + right-click bypasses the radial menu and opens the native context menu.")
            : uiText("Switching modes does not delete or rewrite saved gesture mappings.");
    document.querySelector("#mouse-mode-note").textContent = note;
}

function createFieldControl(key, definition, container)
{
    const row = document.createElement("div");
    row.className = "mouse-field-row";
    row.dataset.field = key;
    const label = document.createElement("label");
    label.htmlFor = `mouse-field-${key}`;
    label.textContent = definition.label;
    const help = document.createElement("p");
    help.className = "description mouse-field-help";
    help.id = `mouse-field-help-${key}`;
    help.textContent = definition.help;
    row.append(label);

    let primary;
    if (definition.type === "bool") {
        const input = document.createElement("input");
        input.type = "checkbox";
        input.setAttribute("switch", "");
        input.id = `mouse-field-${key}`;
        primary = input;
        row.append(input);
    } else if (definition.type === "select") {
        const select = document.createElement("select");
        select.id = `mouse-field-${key}`;
        definition.values.forEach((value, index) => {
            const option = document.createElement("option");
            option.value = value;
            option.textContent = definition.labels[index];
            select.append(option);
        });
        primary = select;
        row.append(select);
    } else {
        const controls = document.createElement("div");
        controls.className = "mouse-range-controls";
        const range = document.createElement("input");
        range.type = "range";
        range.id = `mouse-range-${key}`;
        range.min = String(definition.min);
        range.max = String(definition.max);
        range.step = String(definition.step);
        range.setAttribute("aria-label", uiText`${definition.label} slider`);
        const number = document.createElement("input");
        number.type = "number";
        number.id = `mouse-field-${key}`;
        number.min = String(definition.min);
        number.max = String(definition.max);
        number.step = String(definition.step);
        number.setAttribute("aria-describedby", help.id);
        const unit = document.createElement("span");
        unit.className = "mouse-value-unit";
        unit.textContent = definition.unit ?? "";
        controls.append(range, number, unit);
        primary = number;
        row.append(controls);
        fieldInputs.set(key, { primary: number, range });
        range.addEventListener("input", () => updateNumericField(key, Number(range.value), true));
        number.addEventListener("change", () => updateNumericField(key, Number(number.value), false));
    }
    primary.setAttribute("aria-describedby", help.id);
    if (!fieldInputs.has(key))
        fieldInputs.set(key, { primary });
    if (definition.type === "bool") {
        primary.addEventListener("change", () => { draft.radial[key] = primary.checked; markDirty(); });
    } else if (definition.type === "select") {
        primary.addEventListener("change", () => {
            draft.radial[key] = primary.value;
            if (key === "style") {
                previewParentId = null;
                previewHomeId = null;
            }
            markDirty();
        });
    }
    row.append(help);
    container.append(row);
}

function buildFields()
{
    const appearance = document.querySelector("#mouse-radial-appearance-fields");
    for (const key of ["style", "viewMode", "hoverRingLabels", "showConnections", "labelWidth", "showDisabled", "menuOpacity", "hoverScale"])
        createFieldControl(key, FIELDS[key], appearance);

    const menus = new Map();
    for (const menu of FIELD_MENUS) {
        const details = document.createElement("details");
        details.className = "mouse-field-menu";
        details.id = `mouse-field-menu-${menu.id}`;
        details.open = menu.open === true;
        const summary = document.createElement("summary");
        summary.textContent = menu.title;
        const contents = document.createElement("div");
        contents.className = "mouse-field-menu-content";
        details.append(summary, contents);
        fieldsRoot.append(details);
        menus.set(menu.id, contents);
    }
    for (const group of FIELD_GROUPS) {
        const section = document.createElement("section");
        section.className = "mouse-field-group";
        section.setAttribute("aria-labelledby", `mouse-field-group-title-${group.id}`);
        const heading = document.createElement("h4");
        heading.id = `mouse-field-group-title-${group.id}`;
        heading.textContent = group.title;
        const list = document.createElement("div");
        list.id = `mouse-field-group-${group.id}`;
        list.className = "mouse-field-list";
        section.append(heading, list);
        menus.get(group.menu).append(section);
        for (const key of group.fields)
            createFieldControl(key, FIELDS[key], list);
    }
}

function updateNumericField(key, value, fromRange)
{
    const definition = FIELDS[key];
    const controls = fieldInputs.get(key);
    if (!Number.isFinite(value)) {
        if (!fromRange)
            controls.primary.value = String(draft.radial[key]);
        return;
    }
    draft.radial[key] = value;
    controls.primary.value = String(value);
    if (controls.range)
        controls.range.value = String(value);
    markDirty(uiText`${definition.label} updated in the draft.`);
}

function syncFieldControls()
{
    for (const [key, control] of fieldInputs) {
        const value = draft.radial[key];
        if (control.primary.type === "checkbox")
            control.primary.checked = !!value;
        else
            control.primary.value = String(value);
        if (control.range)
            control.range.value = String(value);
    }
}

function commandTitle(commandId)
{
    return catalogById.has(commandId) ? uiText(catalogById.get(commandId).label) : uiText`Unavailable command (${commandId || uiText("missing ID")})`;
}

function fillCommandSelect(select, selected)
{
    select.replaceChildren();
    for (const command of catalog) {
        const option = document.createElement("option");
        option.value = command.id;
        option.textContent = `${uiText(command.category)} · ${uiText(command.label)}`;
        select.append(option);
    }
    if (selected && !catalogById.has(selected)) {
        const option = document.createElement("option");
        option.value = selected;
        option.textContent = uiText`Unavailable command (${selected}); preserved`;
        option.disabled = true;
        select.append(option);
    }
    select.value = selected;
}

function renderEntryTree()
{
    entryTree.replaceChildren();
    const buildList = (nodes, depth = 1) => {
        const list = document.createElement("ol");
        list.setAttribute("role", depth === 1 ? "group" : "group");
        for (const entry of nodes) {
            const item = document.createElement("li");
            item.setAttribute("role", "treeitem");
            item.setAttribute("aria-level", String(depth));
            item.setAttribute("aria-selected", String(entry.id === selectedEntryId));
            item.dataset.entryId = entry.id;
            const button = document.createElement("button");
            button.type = "button";
            button.className = "mouse-entry-row";
            button.setAttribute("aria-current", entry.id === selectedEntryId ? "true" : "false");
            button.dataset.entryId = entry.id;
            const title = document.createElement("span");
            title.className = "mouse-entry-row-title";
            title.textContent = entry.label || (entry.kind === "command" ? commandTitle(entry.command) : uiText("Untitled item"));
            const kind = document.createElement("small");
            kind.textContent = entry.kind === "command" ? (catalogById.has(entry.command) ? uiText("Command") : uiText`Unavailable · ${entry.command}`) : entry.kind === "url" ? uiText("URL shortcut") : uiText`${entry.children?.length ?? 0} child items`;
            button.append(title, kind);
            button.addEventListener("click", () => { libraryDetails.open = true; selectedEntryId = entry.id; renderEditor(); });
            item.append(button);
            if (entry.kind === "submenu" && entry.children?.length)
                item.append(buildList(entry.children, depth + 1));
            list.append(item);
        }
        return list;
    };
    entryTree.append(buildList(draft.radial.entries));
}

function renderInspector()
{
    const found = selectedEntryId ? findEntry(selectedEntryId) : null;
    const entry = found?.entry;
    const disabled = !entry;
    for (const control of entryInspector.querySelectorAll("input,select,button"))
        control.disabled = disabled;
    document.querySelector("#mouse-entry-empty").hidden = !disabled;
    document.querySelector("#mouse-entry-fields").hidden = disabled;
    document.querySelector("#mouse-entry-kind-label").textContent = entry ? `${entry.kind === "submenu" ? uiText("Folder") : entry.kind === "url" ? uiText("URL shortcut") : uiText("Browser command")}` : uiText("No item selected");
    if (!entry)
        return;
    inspectorLabel.value = entry.label;
    inspectorUrl.value = entry.url;
    inspectorUrl.closest(".mouse-inspector-field").hidden = entry.kind !== "url";
    inspectorCommand.closest(".mouse-inspector-field").hidden = entry.kind !== "command";
    inspectorBackground.checked = entry.background;
    fillCommandSelect(inspectorCommand, entry.command);
    const parentSelect = folderTarget;
    parentSelect.replaceChildren();
    const rootOption = document.createElement("option");
    rootOption.value = "";
    rootOption.textContent = uiText("Top level");
    parentSelect.append(rootOption);
    const blocked = descendantsOf(entry.id);
    walkEntries(draft.radial.entries, (candidate, _parent, depth) => {
        if (candidate.kind !== "submenu" || blocked.has(candidate.id))
            return;
        const option = document.createElement("option");
        option.value = candidate.id;
        option.textContent = `${"· ".repeat(depth)}${candidate.label || uiText("Untitled folder")}`;
        parentSelect.append(option);
    });
    parentSelect.value = found.parent?.id ?? "";
    inspectorContexts.replaceChildren();
    const contextLegend = document.createElement("span");
    contextLegend.className = "mouse-context-legend";
    contextLegend.textContent = uiText("Choose where this shortcut appears. New shortcuts use the selected sample context.");
    inspectorContexts.append(contextLegend);
    for (const context of CONTEXTS) {
        const label = document.createElement("label");
        label.className = "mouse-context-choice";
        const checkbox = document.createElement("input");
        checkbox.type = "checkbox";
        checkbox.value = context;
        checkbox.checked = entry.contexts.includes(context);
        checkbox.disabled = disabled;
        checkbox.addEventListener("change", () => {
            if (checkbox.checked) {
                if (context === "all")
                    entry.contexts = ["all"];
                else {
                    entry.contexts = entry.contexts.filter(item => item !== "all");
                    entry.contexts = [...new Set([...entry.contexts, context])];
                }
            } else {
                entry.contexts = entry.contexts.filter(item => item !== context);
            }
            renderInspector();
            markDirty(uiText("Shortcut contexts updated in the draft."));
        });
        const text = document.createElement("span");
        text.textContent = context === "all" ? uiText("All contexts") : context[0].toUpperCase() + context.slice(1);
        label.append(checkbox, text);
        inspectorContexts.append(label);
    }
    document.querySelector("#mouse-entry-move-up").disabled = found.index === 0;
    document.querySelector("#mouse-entry-move-down").disabled = found.index === found.siblings.length - 1;
    document.querySelector("#mouse-entry-open-folder").disabled = entry.kind !== "submenu";
    document.querySelector("#mouse-entry-delete").disabled = false;
    document.querySelector("#mouse-entry-move-to-folder").disabled = false;
    document.querySelector("#mouse-entry-unavailable").hidden = !(entry.kind === "command" && !catalogById.has(entry.command));
}

function nativeSample(id, label, icon)
{
    return {
        id,
        kind: "command",
        label,
        icon,
        previewOnly: true,
        available: true,
        previewDescription: uiText("Representative native menu action; actual availability and state depend on the browser context."),
    };
}

function nativeContextPreviewEntries(context)
{
    const labels = {
        link: [["native-context-open-link", "Native sample · Open link in new tab", "new-tab-link.svg"], ["native-context-copy-link", "Native sample · Copy link URL", "copy-hovered-link-url.svg"], ["native-context-download-link", "Native sample · Download linked file", "download-hovered-link.svg"], ["native-context-save-link", "Native sample · Save link as", "save-hovered-link-as.svg"]],
        image: [["native-context-open-image-tab", "Native sample · Open image in new tab", "new-tab-link.svg"], ["native-context-open-image", "Native sample · Open image", "image-open.svg"], ["native-context-copy-image", "Native sample · Copy image", "image-copy.svg"], ["native-context-copy-image-url", "Native sample · Copy image address", "page-copy-url.svg"], ["native-context-save-image", "Native sample · Save image as", "image-save.svg"]],
        media: [["native-context-play-media", "Native sample · Play media", "media-play.svg"], ["native-context-mute-media", "Native sample · Mute media", "media-mute.svg"], ["native-context-media-controls", "Native sample · Show media controls", "media-pause.svg"]],
        editable: [["native-context-cut", "Native sample · Cut", "edit-cut.svg"], ["native-context-copy", "Native sample · Copy", "edit-copy.svg"], ["native-context-paste", "Native sample · Paste", "edit-paste.svg"], ["native-context-select-all", "Native sample · Select all", "edit-copy.svg"]],
        selection: [["native-context-copy-selection", "Native sample · Copy selection", "edit-copy.svg"], ["native-context-search-selection", "Native sample · Search selected text", "page-find.svg"], ["native-context-copy-links", "Native sample · Copy all links", "edit-copy.svg"], ["native-context-download-selection", "Native sample · Download all files", "open-downloads.svg"], ["native-context-open-links", "Native sample · Open all links", "new-tab-link.svg"]],
    }[context] ?? [];
    return labels.map(([id, label, icon]) => nativeSample(id, label, icon));
}

function nativeRootPreviewEntries(context)
{
    if (!draft.radial.includeChromeMenus)
        return [];

    // These are read-only examples of native actions. The real radial menu keeps
    // each QAction at root in source order; this preview never invents category
    // or whole-menu wrappers for them.
    const samplesFor = homeId => (NATIVE_HOME_SAMPLES.get(homeId) ?? [])
        .filter(sample => !sample.contexts || sample.contexts.includes(context))
        .map(nativeHomeSample);
    const entries = [];
    if (context === "page")
        entries.push(...samplesFor("preview-home-navigation"));
    entries.push(...nativeContextPreviewEntries(context));
    if (["page", "link", "editable", "selection"].includes(context))
        entries.push(...samplesFor("preview-home-site"));
    if (context === "page")
        entries.push(...samplesFor("preview-home-page"));
    if (context === "page" || context === "selection" || context === "link" || context === "image" || context === "media")
        entries.push(...samplesFor("preview-home-tools"));
    if (context === "page")
        entries.push(nativeSample("native-page-inspect", "Native sample · Inspect element", "page-zap-element.svg"));
    entries.push(nativeSample("native-page-copy-url", "Native sample · Copy page URL", "page-copy-url.svg"));
    return entries;
}

function availablePreviewEntry(entry)
{
    const available = entry.kind !== "command" || catalogById.has(entry.command);
    return { ...entry, available };
}

function isStockAlias(entry)
{
    return !!entry && entry.kind === "command" && BUILTIN_ALIAS_COMMANDS.has(entry.id) && BUILTIN_ALIAS_COMMANDS.get(entry.id) === entry.command;
}

function nativeHomeSample(sample)
{
    return { ...nativeSample(sample.id, sample.label, sample.icon), aliasId: sample.aliasId };
}

// Read-only samples mirror RadialMenuWidget's built-in Web shortcuts.
const BROWSER_ACTIONS = [
    ["COMMAND_OPEN_DOWNLOADS", uiText("Downloads")],
    ["COMMAND_QUICK_DOWNLOAD", uiText("Quick download")],
    ["COMMAND_PAGE_FIND", uiText("Find in page")],
    ["COMMAND_PAGE_TOGGLE_BOOKMARK", uiText("Toggle bookmark")],
    ["COMMAND_OPEN_HISTORY", uiText("History")],
    ["COMMAND_OPEN_BOOKMARKS", uiText("Bookmarks")],
    ["COMMAND_PAGE_ZOOM_IN", uiText("Zoom in")],
    ["COMMAND_PAGE_ZOOM_OUT", uiText("Zoom out")],
    ["COMMAND_OPEN_CUSTOMIZATIONS", uiText("Scripts & styles")],
    ["COMMAND_OPEN_TASK_MANAGER", uiText("Task manager")],
    ["COMMAND_OPEN_NEW_WINDOW", uiText("New window")],
    ["COMMAND_OPEN_NEW_PRIVATE_WINDOW", uiText("Private window")],
    ["COMMAND_OPEN_MAGIC_BOX", uiText("Magic box")],
    ["COMMAND_PAGE_TOGGLE_FORCE_DARK", uiText("Force dark mode")],
    ["COMMAND_OPEN_BLOCKING_SETTINGS", uiText("Ad blocking")],
    ["COMMAND_SITE_TOGGLE_CONTENT_BLOCKER", uiText("Toggle blocker")],
    ["COMMAND_SITE_TOGGLE_USERSCRIPTS", uiText("Toggle scripts")],
    ["COMMAND_SITE_TOGGLE_USER_STYLES", uiText("Toggle styles")],
    ["COMMAND_PAGE_ZOOM_RESET", uiText("Reset zoom")],
    ["COMMAND_ADD_BOOKMARK_ALL_TABS", uiText("Bookmark all tabs")],
    ["COMMAND_TOGGLE_BOOKMARKS_BAR", uiText("Bookmarks bar")],
    ["COMMAND_OPEN_SETTINGS", uiText("Settings")],
    ["COMMAND_OPEN_PERMISSIONS_SETTINGS", uiText("Permissions")],
    ["COMMAND_PAGE_SITE_SETTINGS", uiText("Site settings")],
    ["COMMAND_TOGGLE_FULLSCREEN", uiText("Fullscreen")],
    ["COMMAND_TOGGLE_DEVTOOLS", uiText("Developer tools")],
    ["COMMAND_HIBERNATE_BACKGROUND_TABS", uiText("Hibernate others")],
    ["COMMAND_TOGGLE_SIDEBAR", uiText("Sidebar")],
    ["COMMAND_TOGGLE_MENU_BAR", uiText("Menu bar")],
    ["COMMAND_COLLECT_LINKS_FROM_SELECTION", uiText("Collect links"), "selection"],
    ["COMMAND_DOWNLOAD_ALL_FILES_FROM_SELECTION", uiText("Download files"), "selection"],
    ["COMMAND_DOWNLOAD_ALL_MEDIA_FROM_SELECTION", uiText("Download media"), "selection"],
    ["COMMAND_COPY_ALL_LINKS_FROM_SELECTION", uiText("Copy links"), "selection"],
    ["COMMAND_COPY_ALL_MEDIA_URLS_FROM_SELECTION", uiText("Copy media URLs"), "selection"],
    ["COMMAND_OPEN_ALL_LINKS_FROM_SELECTION", uiText("Open links"), "selection"],
    ["COMMAND_DOWNLOAD_HOVERED_LINK", uiText("Download link"), "link"],
    ["COMMAND_SAVE_HOVERED_LINK_AS", uiText("Save link as"), "link"],
];
const TAB_ACTIONS = [
    ["COMMAND_NEW_TAB", uiText("New tab")],
    ["COMMAND_TAB_REOPEN_RECENTLY_CLOSED", uiText("Reopen closed tab")],
    ["COMMAND_TAB_DUPLICATE", uiText("Duplicate tab")],
    ["COMMAND_TAB_TOGGLE_PIN", uiText("Toggle pin")],
    ["COMMAND_TAB_TOGGLE_MUTE", uiText("Toggle mute")],
    ["COMMAND_TAB_RENAME", uiText("Rename tab")],
    ["COMMAND_TAB_CREATE_STACK", uiText("Create stack")],
];

function webSamples(actions)
{
    return actions.filter(([command, , context]) => (!context || context === previewContext.value) && !draft.radial.entries.some(entry => entry.command === command && contextMatches(entry, previewContext.value)))
        .map(([command, label]) => ({ command, ...nativeSample(`web-${command}`, label, command.slice(8).toLowerCase().replaceAll("_", "-") + ".svg") }));
}

function previewHomeEntries(homeId)
{
    if (homeId === SHORTCUTS_HOME_ID) {
        return draft.radial.entries
            .filter(entry => !isStockAlias(entry) && contextMatches(entry, previewContext.value))
            .filter(entry => draft.radial.showDisabled || entry.kind !== "command" || catalogById.has(entry.command))
            .map(availablePreviewEntry);
    }

    const home = PREVIEW_HOME_BY_ID.get(homeId);
    if (home?.commands)
        return currentPreviewEntries(true).find(entry => entry.id === homeId)?.children ?? [];
    if (!home)
        return [];
    const entries = [];
    for (const id of home.entryIds ?? []) {
        const entry = draft.radial.entries.find(candidate => candidate.id === id);
        if (!entry || !isStockAlias(entry) || !contextMatches(entry, previewContext.value))
            continue;
        // Back and Reload are already represented by their native QAction at root.
        // Keep the stored rows editable in the tree but do not show a duplicate.
        if (draft.radial.includeChromeMenus && NATIVE_ALIAS_STOCK_IDS.has(entry.id)
            && nativeRootPreviewEntries(previewContext.value).some(sample => sample.aliasId === entry.id))
            continue;
        const available = entry.kind !== "command" || catalogById.has(entry.command);
        if (draft.radial.showDisabled || available)
            entries.push(availablePreviewEntry(entry));
    }
    if (homeId === "preview-home-tabs" && (entries.length || draft.radial.includeChromeMenus))
        entries.push(...webSamples(TAB_ACTIONS));
    return entries;
}

function currentPreviewEntries(rootOnly = false)
{
    if (previewParentId !== null) {
        const nodes = parentEntries(previewParentId) ?? [];
        return nodes.filter(entry => contextMatches(entry, previewContext.value))
            .filter(entry => draft.radial.showDisabled || entry.kind !== "command" || catalogById.has(entry.command))
            .map(availablePreviewEntry);
    }
    if (!rootOnly && previewHomeId !== null)
        return previewHomeEntries(previewHomeId);

    const roots = nativeRootPreviewEntries(previewContext.value);
    for (const home of PREVIEW_HOMES) {
        const children = previewHomeEntries(home.id);
        if (children.length === 0)
            continue;
        if (["web", "hex-radial"].includes(draft.radial.style) && home.id !== "preview-home-tabs") {
            roots.push(...children);
            continue;
        }
        roots.push({
            id: home.id,
            kind: "submenu",
            label: home.label,
            children,
            icon: home.icon,
            previewOnly: true,
            previewHome: true,
            previewDescription: uiText`Open the configured ${home.label} shortcuts.`,
        });
    }
    if (draft.radial.includeChromeMenus)
        roots.push(nativeSample("main-menu", uiText("Main menu"), "toggle-menu-bar.svg"), ...webSamples(BROWSER_ACTIONS));
    if (["web", "hex-radial"].includes(draft.radial.style) && draft.radial.includeChromeMenus) {
        for (const folder of WEB_FOLDERS) {
            const children = folder.commands.map(command => roots.find(entry => entry.command === command && (entry.previewOnly || isStockAlias(entry)))).filter(Boolean);
            if (children.length < 2)
                continue;
            for (const child of children)
                roots.splice(roots.indexOf(child), 1);
            const icon = folder.commands[0].slice(8).toLowerCase().replaceAll("_", "-") + ".svg";
            roots.push({ ...nativeSample(folder.id, folder.label, icon), kind: "submenu", previewHome: true, children });
        }
    }
    return roots;
}

function updateBreadcrumb()
{
    const names = [];
    if (previewHomeId)
        names.push(PREVIEW_HOME_BY_ID.get(previewHomeId)?.label ?? uiText("Preview home"));
    if (previewParentId) {
        let parent = previewParentId;
        while (parent) {
            const found = findEntry(parent);
            if (!found)
                break;
            names.unshift(found.entry.label || uiText("Untitled folder"));
            parent = found.parent?.id ?? null;
        }
        if (!findEntry(previewParentId)?.parent)
            names.unshift(uiText("Shortcuts"));
    }
    const contextLabel = previewContext.options[previewContext.selectedIndex]?.textContent ?? uiText("Page background");
    document.querySelector("#mouse-preview-breadcrumb").textContent = names.length
        ? uiText`Preview · ${contextLabel} · ${names.join(" / ")}`
        : uiText`Preview · ${contextLabel} · Native actions and configured shortcuts`;
    document.querySelector("#mouse-preview-back").disabled = previewParentId === null && previewHomeId === null;
}

function renderEditor()
{
    renderModeStatus();
    syncFieldControls();
    renderEntryTree();
    renderInspector();
    updateBreadcrumb();
    renderPreview();
}

function markDirtyTree(message)
{
    renderEditor();
    markDirty(message);
}

function reorderEntries(sourceId, targetId)
{
    if (sourceId === targetId)
        return;
    const source = findEntry(sourceId);
    const target = findEntry(targetId);
    if (!source || !target || source.parent?.id !== target.parent?.id)
        return;
    const [entry] = source.siblings.splice(source.index, 1);
    const nextTarget = source.siblings.findIndex(item => item.id === targetId);
    source.siblings.splice(nextTarget < 0 ? source.siblings.length : nextTarget, 0, entry);
    markDirtyTree(uiText("Shortcut order changed in the draft."));
}

function moveSelected(delta)
{
    const found = findEntry(selectedEntryId);
    if (!found)
        return;
    const next = found.index + delta;
    if (next < 0 || next >= found.siblings.length)
        return;
    [found.siblings[found.index], found.siblings[next]] = [found.siblings[next], found.siblings[found.index]];
    markDirtyTree(uiText("Shortcut order changed in the draft."));
}

function addEntry(entry, parentId)
{
    if (numberOfEntries() >= 128) {
        setStatus(uiText("The shortcut tree limit of 128 items has been reached."), true);
        return false;
    }
    const target = parentEntries(parentId);
    if (!target) {
        setStatus(uiText("Select a valid parent folder first."), true);
        return false;
    }
    const depth = parentId ? (findEntry(parentId)?.depth ?? 8) + 1 : 1;
    if (depth > 8) {
        setStatus(uiText("The shortcut tree is limited to 8 levels."), true);
        return false;
    }
    target.push(entry);
    libraryDetails.open = true;
    document.querySelector("#mouse-add-menu").open = false;
    selectedEntryId = entry.id;
    selectedParentId = parentId;
    markDirtyTree(uiText("Shortcut added to the draft."));
    return true;
}

function defaultEntryContexts()
{
    return [previewContext.value || "page"];
}

function destinationParent()
{
    const selected = findEntry(selectedEntryId);
    if (selected)
        return selected.entry.kind === "submenu" ? selected.entry.id : (selected.parent?.id ?? null);
    const previewParent = findEntry(previewParentId);
    return previewParent?.entry.kind === "submenu" ? previewParent.entry.id : null;
}

function enterPreviewBranch(id)
{
    if (PREVIEW_HOME_BY_ID.has(id)) {
        if (previewHomeEntries(id).length === 0)
            return;
        previewHomeId = id;
        previewParentId = null;
        selectedEntryId = null;
        renderEditor();
        preview.centerView();
        return;
    }
    enterFolder(id);
}

function enterFolder(id)
{
    const found = findEntry(id);
    if (!found || found.entry.kind !== "submenu")
        return;
    previewHomeId = SHORTCUTS_HOME_ID;
    previewParentId = id;
    selectedEntryId = id;
    renderEditor();
    preview.centerView();
}

function leaveFolder()
{
    if (previewParentId) {
        const found = findEntry(previewParentId);
        previewParentId = found?.parent?.id ?? null;
        if (previewParentId === null)
            previewHomeId = SHORTCUTS_HOME_ID;
    } else if (previewHomeId) {
        previewHomeId = null;
    } else {
        return;
    }
    renderEditor();
    preview.centerView();
}

function removeSelected()
{
    const found = findEntry(selectedEntryId);
    if (!found)
        return;
    found.siblings.splice(found.index, 1);
    selectedEntryId = found.siblings[Math.min(found.index, found.siblings.length - 1)]?.id ?? found.parent?.id ?? null;
    if (previewParentId === found.entry.id)
        previewParentId = found.parent?.id ?? null;
    markDirtyTree(uiText("Shortcut removed from the draft."));
}

function updateEntryFromInspector()
{
    const found = findEntry(selectedEntryId);
    if (!found)
        return;
    const entry = found.entry;
    entry.label = inspectorLabel.value;
    entry.background = inspectorBackground.checked;
    if (entry.kind === "url")
        entry.url = inspectorUrl.value;
    if (entry.kind === "command")
        entry.command = inspectorCommand.value;
    renderPreview();
    markDirty(uiText("Shortcut details updated in the draft."));
}

function renderCommandCatalog(data)
{
    if (!data || !Array.isArray(data.commands))
        return;
    catalog = data.commands.filter(command => command && typeof command.id === "string" && /^[A-Z0-9_]{1,128}$/.test(command.id));
    catalogById = new Map(catalog.map(command => [command.id, command]));
    fillCommandSelect(commandSelect, commandSelect.value || "COMMAND_PAGE_BACK");
    document.querySelector("#mouse-command-catalog-status").textContent = uiText`${catalog.length} native commands available. Unknown saved IDs remain unavailable and are preserved.`;
    renderEditor();
}

function loadMouseSettings(configuration)
{
    configuration = normalizeConfiguration(configuration);
    const error = validateConfiguration(configuration);
    if (error) {
        setStatus(uiText`Stored Mouse settings could not be loaded: ${error}`, true);
        hasLoaded = false;
        updateApplyButton();
        return;
    }
    const encoded = JSON.stringify(configuration);
    if (hasLoaded && encoded === JSON.stringify(saved))
        return;
    saved = clone(configuration);
    hasLoaded = true;
    if (pendingConfiguration && encoded === JSON.stringify(pendingConfiguration))
        return;
    if (!dirty && pendingRevision === null) {
        draft = clone(configuration);
        selectedEntryId = draft.radial.entries[0]?.id ?? null;
        selectedParentId = null;
        previewParentId = null;
        previewHomeId = null;
        renderEditor();
        preview.centerView();
        setStatus(uiText("Mouse settings loaded."));
    } else {
        setStatus(uiText("Saved Mouse settings changed elsewhere; your current draft is preserved. Review before Apply."), true);
    }
    updateApplyButton();
}

function importConfiguration(text)
{
    if (new TextEncoder().encode(text).byteLength > 64 * 1024) {
        setStatus(uiText("Mouse JSON exceeds 64 KiB."), true);
        return;
    }
    let candidate;
    try { candidate = JSON.parse(text); }
    catch { setStatus(uiText("Could not parse Mouse settings JSON."), true); return; }
    candidate = normalizeConfiguration(candidate);
    if (candidate && typeof candidate === "object" && candidate.radial && Array.isArray(candidate.radial.entries))
        candidate.radial.entries.forEach(normalizeDecodedEntry);
    const error = validateConfiguration(candidate);
    if (error) {
        setStatus(error, true);
        return;
    }
    draft = clone(candidate);
    dirty = JSON.stringify(draft) !== JSON.stringify(saved);
    selectedEntryId = draft.radial.entries[0]?.id ?? null;
    previewParentId = null;
    previewHomeId = null;
    renderEditor();
    updateApplyButton();
    setStatus(uiText("Imported to the Mouse draft. Select Apply to save."));
}

function applyDraft()
{
    draft.radial.showLabels = draft.radial.viewMode !== "icons";
    const error = validateConfiguration(draft);
    if (error) {
        setStatus(error, true);
        updateApplyButton();
        return;
    }
    pendingRevision = ++revision;
    pendingConfiguration = clone(draft);
    updateApplyButton();
    setStatus(uiText("Applying Mouse settings…"));
    ladybird.sendMessage("setMouseSettings", { revision: pendingRevision, settings: pendingConfiguration });
}

buildFields();
fillCommandSelect(commandSelect, "COMMAND_PAGE_BACK");
for (const input of modeInputs) {
    input.addEventListener("change", () => {
        if (!input.checked)
            return;
        draft.mode = input.value;
        markDirty(uiText`Mode changed to ${input.value}; saved gesture bindings remain unchanged.`);
    });
}
document.querySelector("#mouse-preset-snappy").addEventListener("click", () => {
    Object.assign(draft.radial, { holdDelayMs: 140, stiffness: 360, damping: 32, mass: 0.75, attraction: 0.38, repulsion: 0.22, hoverScale: 1.1, motionEnabled: true });
    syncFieldControls();
    markDirty(uiText("Snappy motion preset applied to the draft; the shortcut tree was kept."));
});
document.querySelector("#mouse-preset-bouncy").addEventListener("click", () => {
    Object.assign(draft.radial, { holdDelayMs: 220, stiffness: 300, damping: 10, mass: 1.2, attraction: 0.3, repulsion: 0.18, hoverScale: 1.32, motionEnabled: true });
    syncFieldControls();
    markDirty(uiText("Bouncy motion preset applied to the draft; the shortcut tree was kept."));
});
document.querySelector("#mouse-preset-floaty").addEventListener("click", () => {
    Object.assign(draft.radial, { holdDelayMs: 300, stiffness: 120, damping: 20, mass: 1.8, attraction: 0.2, repulsion: 0.2, hoverScale: 1.24, motionEnabled: true });
    syncFieldControls();
    markDirty(uiText("Floaty motion preset applied to the draft; the shortcut tree was kept."));
});
document.querySelector("#mouse-reset-tuning").addEventListener("click", () => {
    const entries = draft.radial.entries;
    const mode = draft.mode;
    draft = clone(DEFAULT_MOUSE);
    draft.mode = mode;
    draft.radial.entries = entries;
    selectedEntryId = entries[0]?.id ?? null;
    previewParentId = null;
    previewHomeId = null;
    syncFieldControls();
    renderEditor();
    markDirty(uiText("Default layout and motion values restored; your shortcut tree and active mode were kept."));
});
document.querySelector("#mouse-reset-defaults").addEventListener("click", () => document.querySelector("#mouse-reset-dialog").showModal());
document.querySelector("#mouse-reset-cancel").addEventListener("click", () => document.querySelector("#mouse-reset-dialog").close());
document.querySelector("#mouse-reset-confirm").addEventListener("click", () => {
    draft = clone(DEFAULT_MOUSE);
    selectedEntryId = draft.radial.entries[0]?.id ?? null;
    selectedParentId = null;
    previewParentId = null;
    previewHomeId = null;
    document.querySelector("#mouse-reset-dialog").close();
    renderEditor();
    markDirty(uiText("Built-in Mouse defaults restored to the draft. Select Apply to save."));
});
document.querySelector("#mouse-add-folder").addEventListener("click", () => {
    addEntry({ id: newId(), kind: "submenu", label: "New folder", command: "", url: "", background: false, contexts: defaultEntryContexts(), children: [] }, destinationParent());
});
document.querySelector("#mouse-add-command").addEventListener("click", () => {
    const command = commandSelect.value;
    if (!catalogById.has(command)) {
        setStatus(uiText("Choose an available native command first."), true);
        return;
    }
    addEntry({ id: newId(), kind: "command", label: catalogById.get(command).label, command, url: "", background: false, contexts: defaultEntryContexts(), children: [] }, destinationParent());
});
document.querySelector("#mouse-add-url").addEventListener("click", () => {
    const label = document.querySelector("#mouse-new-url-label").value.trim();
    const url = document.querySelector("#mouse-new-url").value.trim();
    const candidate = { id: newId(), kind: "url", label, command: "", url, background: document.querySelector("#mouse-new-url-background").checked, contexts: document.querySelector("#mouse-url-all-contexts").checked ? ["all"] : defaultEntryContexts(), children: [] };
    const error = validateEntry(candidate, new Set(), 1, { value: 0 });
    if (error) {
        setStatus(error, true);
        return;
    }
    if (addEntry(candidate, destinationParent())) {
        document.querySelector("#mouse-new-url-label").value = "";
        document.querySelector("#mouse-new-url").value = "";
    }
});
document.querySelector("#mouse-entry-delete").addEventListener("click", () => {
    if (!findEntry(selectedEntryId))
        return;
    pendingDeleteId = selectedEntryId;
    const entry = findEntry(selectedEntryId).entry;
    document.querySelector("#mouse-delete-entry-description").textContent = entry.kind === "submenu" && entry.children.length
        ? uiText`Remove “${entry.label || uiText("Untitled folder")}” and its ${entry.children.length} child item(s) from the draft?`
        : uiText`Remove “${entry.label || commandTitle(entry.command)}” from the draft?`;
    document.querySelector("#mouse-delete-dialog").showModal();
});
document.querySelector("#mouse-delete-cancel").addEventListener("click", () => { pendingDeleteId = null; document.querySelector("#mouse-delete-dialog").close(); });
document.querySelector("#mouse-delete-confirm").addEventListener("click", () => {
    if (selectedEntryId === pendingDeleteId)
        removeSelected();
    pendingDeleteId = null;
    document.querySelector("#mouse-delete-dialog").close();
});
document.querySelector("#mouse-entry-move-up").addEventListener("click", () => moveSelected(-1));
document.querySelector("#mouse-entry-move-down").addEventListener("click", () => moveSelected(1));
document.querySelector("#mouse-entry-open-folder").addEventListener("click", () => enterFolder(selectedEntryId));
document.querySelector("#mouse-preview-back").addEventListener("click", leaveFolder);
document.querySelector("#mouse-entry-move-to-folder").addEventListener("click", () => {
    const found = findEntry(selectedEntryId);
    if (!found)
        return;
    const targetId = folderTarget.value || null;
    if (targetId && descendantsOf(selectedEntryId).has(targetId)) {
        setStatus(uiText("A folder cannot be moved into itself or one of its children."), true);
        return;
    }
    const destination = parentEntries(targetId);
    const depth = targetId ? (findEntry(targetId)?.depth ?? 8) + 1 : 1;
    const subtreeDepth = entry => entry.kind === "submenu" ? 1 + Math.max(0, ...entry.children.map(subtreeDepth)) : 1;
    if (!destination || depth + subtreeDepth(found.entry) - 1 > 8) {
        setStatus(uiText("Moving this item would exceed the 8-level tree limit."), true);
        return;
    }
    found.siblings.splice(found.index, 1);
    destination.push(found.entry);
    selectedParentId = targetId;
    markDirtyTree(uiText("Shortcut moved to another level in the draft."));
});
document.querySelector("#mouse-entry-inspector").addEventListener("change", event => {
    if (event.target === inspectorContexts || inspectorContexts.contains(event.target))
        return;
    updateEntryFromInspector();
});
function selectSampleContext(context)
{
    if (!CONTEXTS.includes(context) || context === "all")
        return;
    const changed = previewContext.value !== context;
    previewContext.value = context;
    for (const sample of document.querySelectorAll("[data-mouse-sample-context]"))
        sample.setAttribute("aria-current", String(sample.dataset.mouseSampleContext === context));
    if (changed)
        renderPreview();
}

previewContext.addEventListener("change", () => {
    for (const sample of document.querySelectorAll("[data-mouse-sample-context]"))
        sample.setAttribute("aria-current", String(sample.dataset.mouseSampleContext === previewContext.value));
    renderPreview();
});

let menuDrag = null;

function contextAtMenuHub()
{
    const hub = previewSvg.getBoundingClientRect();
    const x = hub.left + hub.width / 2;
    const y = hub.top + hub.height / 2;
    const candidates = [...playground.querySelectorAll("[data-mouse-sample-context]")]
        .filter(sample => {
            const rect = sample.getBoundingClientRect();
            return rect.width > 0 && rect.height > 0 && x >= rect.left && x <= rect.right && y >= rect.top && y <= rect.bottom;
        })
        .sort((left, right) => {
            const a = left.getBoundingClientRect();
            const b = right.getBoundingClientRect();
            return a.width * a.height - b.width * b.height;
        });
    if (candidates.length)
        selectSampleContext(candidates[0].dataset.mouseSampleContext);
}

function clampFloatingMenu(left, top)
{
    const inset = 6;
    const maxLeft = Math.max(inset, playground.clientWidth - floatingMenu.offsetWidth - inset);
    const maxTop = Math.max(inset, playground.clientHeight - floatingMenu.offsetHeight - inset);
    floatingMenu.style.left = `${Math.max(inset, Math.min(maxLeft, left))}px`;
    floatingMenu.style.top = `${Math.max(inset, Math.min(maxTop, top))}px`;
    floatingMenu.style.transform = "none";
}

dragHandle.addEventListener("pointerdown", event => {
    if (event.button !== 0 || menuDrag)
        return;
    const scene = playground.getBoundingClientRect();
    const menu = floatingMenu.getBoundingClientRect();
    menuDrag = {
        pointerId: event.pointerId,
        startX: event.clientX,
        startY: event.clientY,
        left: menu.left - scene.left,
        top: menu.top - scene.top,
        context: previewContext.value,
    };
    dragHandle.setPointerCapture(event.pointerId);
    dragHandle.classList.add("is-dragging");
    event.preventDefault();
});
dragHandle.addEventListener("pointermove", event => {
    if (!menuDrag || event.pointerId !== menuDrag.pointerId)
        return;
    clampFloatingMenu(menuDrag.left + event.clientX - menuDrag.startX, menuDrag.top + event.clientY - menuDrag.startY);
    contextAtMenuHub();
    event.preventDefault();
});
function finishMenuDrag(event, cancelled = false)
{
    if (!menuDrag || (event && event.pointerId !== menuDrag.pointerId))
        return;
    const state = menuDrag;
    menuDrag = null;
    dragHandle.classList.remove("is-dragging");
    if (cancelled) {
        clampFloatingMenu(state.left, state.top);
        selectSampleContext(state.context);
    }
    if (event && dragHandle.hasPointerCapture?.(event.pointerId))
        dragHandle.releasePointerCapture(event.pointerId);
}
dragHandle.addEventListener("pointerup", event => finishMenuDrag(event));
dragHandle.addEventListener("pointercancel", event => finishMenuDrag(event, true));
dragHandle.addEventListener("lostpointercapture", event => finishMenuDrag(event, true));
dragHandle.addEventListener("keydown", event => {
    if (event.key === "Escape" && menuDrag) {
        event.preventDefault();
        finishMenuDrag(null, true);
        return;
    }
    const offsets = { ArrowLeft: [-12, 0], ArrowRight: [12, 0], ArrowUp: [0, -12], ArrowDown: [0, 12] };
    const offset = offsets[event.key];
    if (!offset)
        return;
    event.preventDefault();
    const scene = playground.getBoundingClientRect();
    const menu = floatingMenu.getBoundingClientRect();
    clampFloatingMenu(menu.left - scene.left + offset[0], menu.top - scene.top + offset[1]);
    contextAtMenuHub();
});
window.addEventListener("resize", () => {
    if (!playground || !floatingMenu)
        return;
    const scene = playground.getBoundingClientRect();
    const menu = floatingMenu.getBoundingClientRect();
    clampFloatingMenu(menu.left - scene.left, menu.top - scene.top);
});
playground.addEventListener("focusin", event => {
    const sample = event.target.closest?.("[data-mouse-sample-context]");
    if (sample)
        selectSampleContext(sample.dataset.mouseSampleContext);
});
playground.addEventListener("click", event => {
    const sample = event.target.closest?.("[data-mouse-sample-context]");
    if (!sample)
        return;
    if (sample instanceof HTMLAnchorElement)
        event.preventDefault();
    selectSampleContext(sample.dataset.mouseSampleContext);
});
document.querySelector("#mouse-export").addEventListener("click", () => {
    const error = validateConfiguration(draft);
    if (error) { setStatus(error, true); return; }
    jsonEditor.value = JSON.stringify(draft, null, 2);
    jsonEditor.focus();
    setStatus(uiText("Complete Mouse configuration copied into the JSON field."));
});
document.querySelector("#mouse-import").addEventListener("click", () => importConfiguration(jsonEditor.value));
document.querySelector("#mouse-apply").addEventListener("click", applyDraft);
modeApplyButton.addEventListener("click", applyDraft);
quickRadialToggle.addEventListener("change", () => {
    draft.radial.quickClick = quickRadialToggle.checked ? "radial" : "native";
    syncFieldControls();
    markDirty(quickRadialToggle.checked
        ? uiText("A regular right-click opens the radial menu immediately when Radial mode is active.")
        : uiText("A regular right-click uses the native menu when Radial mode is active."));
});
previewAnchor.addEventListener("change", () => { preview.centerView(); renderPreview(); });
document.addEventListener("WebUIMessage", event => {
    if (event.detail.name === "browserCommands")
        renderCommandCatalog(event.detail.data);
    else if (event.detail.name === "loadSettings" && Object.hasOwn(event.detail.data, "mouse"))
        loadMouseSettings(event.detail.data.mouse);
    else if (event.detail.name === "mouseSettingsResult") {
        const result = event.detail.data;
        if (result.revision !== pendingRevision)
            return;
        pendingRevision = null;
        if (result.success) {
            saved = pendingConfiguration;
            dirty = JSON.stringify(draft) !== JSON.stringify(saved);
            setStatus(dirty ? uiText("Applied. Additional Mouse edits are still unsaved.") : uiText(result.message) || uiText("Mouse settings applied."));
        } else {
            dirty = JSON.stringify(draft) !== JSON.stringify(saved);
            setStatus(uiText(result.message) || uiText("Mouse settings could not be applied."), true);
        }
        pendingConfiguration = null;
        updateApplyButton();
    }
});

renderModeStatus();
renderEditor();
setStatus(uiText("Loading Mouse settings…"));
