// about:devtools — the in-app DevTools panel. Talks to the browser's DevTools bridge
// (window.ladybird) which drives the same delegate the remote DevTools protocol uses.

const $ = id => document.getElementById(id);

const state = {
    boundTab: null,
    selectedNodeId: null,
    nextEvalRequestId: 1,
    nextWatchRequestId: 1,
    computedStyles: [],
    appliedRules: [],
    layout: null,
    treeFilter: "",
    consoleFilter: "",
    consoleLevels: new Set(["error", "warn", "info", "log", "debug", "assert", "trace", "groupEnd", "count", "countReset", "dir", "dirxml", "table", "timeEnd", "timeLog"]),
    sources: [],
    resources: [],
    selectedSource: null,
    sourceFilter: "",
    breakpoints: new Map(), // key `${documentId}:${scriptId}:${line}` -> {documentId, scriptId, line}
    paused: null,
    selectedFrameId: null,
    watchExpressions: [],
    styleSheets: [],
    selectedSheet: null,
    manifestLoaded: false,
    cookiesLoaded: false,
    storageLoaded: new Set(),
    indexedDbLoaded: false,
    debuggerAttached: false,
};

// The debugger surface (threads, watch, breakpoints, scope, call stack, step controls) is intentionally
// dormant pending the user's go-ahead; the delegate plumbing stays in place behind this flag.
const SHOW_DEBUGGER_UI = false;

function send(name, data) {
    if (window.ladybird)
        ladybird.sendMessage(name, { ...data, targetGeneration: state.boundTab?.generation });
}

function setStatus(text, isError = false) {
    const status = $("status");
    status.title = status.textContent = text;
    status.classList.toggle("error", isError);
}

// The tab picker is primed synchronously from the page URL so the first paint already shows the bound
// tab; the authoritative tab list replaces this placeholder when the bridge answers (see "tabs" below).
(function primeTabPickerFromUrl() {
    const params = new URLSearchParams(location.search);
    const tabId = Number(params.get("tab"));
    const hasId = Number.isFinite(tabId) && tabId > 0;
    const title = params.get("title");
    if (!title && !hasId)
        return;
    const option = document.createElement("option");
    option.value = hasId ? String(tabId) : "";
    option.textContent = title || uiText`Tab ${tabId}`;
    $("tab-picker").append(option);
    $("tab-picker").value = option.value;
})();

function escapeText(value) {
    return String(value ?? "");
}

function formatArgument(argument) {
    if (argument === null || argument === undefined)
        return String(argument);
    if (typeof argument !== "object")
        return String(argument);
    if (argument.type === "string")
        return argument.text ?? "";
    return argument.text ?? JSON.stringify(argument);
}

function formatValue(value) {
    if (!value)
        return "\u2014";
    if (value.type === "object")
        return value.text || `${value.objectClass || "Object"} {id ${value.objectId}}`;
    return value.type === "string" ? value.text : value.text || String(value.numberValue ?? value.booleanValue ?? value.type);
}

function bytesLabel(text) {
    return typeof text === "string" ? text : String(text ?? "");
}

// -- Tool tab navigation --------------------------------------------------------

function updateRails() {
    const panel = document.querySelector(".tool-panel.active");
    const hidden = panel.classList.contains("rails-off");
    const toggle = $("rail-toggle");
    toggle.hidden = panel.id === "panel-console";
    toggle.textContent = hidden ? uiText("Show sidebar") : uiText("Hide sidebar");
    toggle.setAttribute("aria-pressed", String(hidden));
}

$("rail-toggle").onclick = () => {
    document.querySelector(".tool-panel.active").classList.toggle("rails-off");
    updateRails();
};

for (const selector of [".tool-tab", ".side-tab", ".app-section-button"]) {
    const buttons = Array.from(document.querySelectorAll(selector));
    buttons.forEach((button, index) => {
        button.setAttribute("aria-selected", String(button.classList.contains("active")));
        button.addEventListener("click", () => {
            for (const other of buttons)
                other.setAttribute("aria-selected", String(button === other));
        });
        button.addEventListener("keydown", event => {
            const vertical = selector === ".app-section-button";
            const keys = vertical ? ["ArrowUp", "ArrowDown"] : ["ArrowLeft", "ArrowRight"];
            if (!keys.includes(event.key)) return;
            event.preventDefault();
            const next = buttons[(index + (event.key === keys[0] ? -1 : 1) + buttons.length) % buttons.length];
            next.focus();
            next.click();
        });
    });
}

for (const tab of document.querySelectorAll(".tool-tab")) {
    tab.addEventListener("click", () => {
        for (const other of document.querySelectorAll(".tool-tab"))
            other.classList.toggle("active", other === tab);
        for (const panel of document.querySelectorAll(".tool-panel"))
            panel.classList.toggle("active", panel.id === `panel-${tab.dataset.panel}`);

        updateRails();
        // Lazy per-panel loading.
        if (tab.dataset.panel === "application")
            loadApplicationPanel();
        else if (tab.dataset.panel === "styles")
            loadStyleSheetsPanel();
        else if (tab.dataset.panel === "sources")
            loadSourcesPanel();
    });
}

for (const tab of document.querySelectorAll(".side-tab")) {
    tab.addEventListener("click", () => {
        for (const other of document.querySelectorAll(".side-tab"))
            other.classList.toggle("active", other === tab);
        for (const panel of document.querySelectorAll(".side-panel"))
            panel.classList.toggle("active", panel.id === `side-${tab.dataset.side}`);
    });
}

// -- Inspector: DOM tree --------------------------------------------------------

// Structure operations use the inspector bridge so the inspected page never
// gets an injected script. Keep one reversible transaction per bound target.
const treeExpansion = new Map();
let domRequest = 0;
let pendingDomAction = null;
let domHistory = null;
let domBusy = false;
let domEpoch = 0;
let restoreTreeFocus = false;

// The browser coalesces mutation notifications until the next snapshot.
// Request it only while the inspector is visible and no editor owns the tree.
let treeDirty = false;
let treeTimer;
function treeEditing() {
    return domBusy || $("dom-actions") || document.querySelector("#dom-tree textarea, #style-rules textarea, #style-rules input:focus, #box-model input:focus");
}

function flushTreeChanges() {
    if (!treeDirty || treeTimer || document.hidden || !$("panel-inspector").classList.contains("active"))
        return;
    treeTimer = setTimeout(() => {
        treeTimer = null;
        if (!treeDirty || document.hidden || !$("panel-inspector").classList.contains("active"))
            return;
        if (treeEditing())
            return;
        treeDirty = false;
        send("refreshDom");
    }, 250);
}

document.addEventListener("visibilitychange", flushTreeChanges);
document.querySelector('[data-panel="inspector"]').addEventListener("click", flushTreeChanges);
document.addEventListener("focusout", flushTreeChanges);
// Removing the focused editor or menu need not dispatch focusout.
$("dom-tree").addEventListener("focusin", flushTreeChanges);

function resetDomActions() {
    clearTimeout(treeTimer);
    treeTimer = null;
    treeDirty = false;
    ++domEpoch;
    treeExpansion.clear();
    state.treeFilter = $("tree-filter").value = "";
    $("tree-results").textContent = "";
    domHistory = null;
    domBusy = false;
    restoreTreeFocus = false;
    pendingDomAction?.reject(new Error(uiText("Target changed")));
    pendingDomAction = null;
    $("dom-actions")?.remove();
}

function finishDomAction(result) {
    if (!pendingDomAction || pendingDomAction.request !== result.request)
        return;
    const pending = pendingDomAction;
    pendingDomAction = null;
    if (result.error || result.value === "")
        pending.reject(new Error(result.error || uiText("Node no longer available")));
    else
        pending.resolve(result.nodeId ?? result.value);
}

function domAction(action, nodeId, data = {}) {
    return new Promise((resolve, reject) => {
        const request = ++domRequest;
        pendingDomAction = { request, resolve, reject };
        send("domAction", { request, action, nodeId, ...data });
    });
}

async function runDomAction(task) {
    if (domBusy)
        return;
    const epoch = domEpoch;
    domBusy = true;
    try {
        await task();
    } catch (error) {
        if (domEpoch === epoch)
            setStatus(error.message, true);
    } finally {
        if (domEpoch === epoch) {
            domBusy = false;
            flushTreeChanges();
        }
    }
}

function parentRow(row) {
    return row.parentElement.closest(".dom-children")?.previousElementSibling;
}

function refreshStructure(id) {
    state.selectedNodeId = id;
    restoreTreeFocus = true;
    send("refreshDom");
}

function replayStructure(redo) {
    const edit = domHistory;
    if (!edit || redo !== edit.undone)
        return;
    runDomAction(async () => {
        if (await domAction("read", edit.parentId) !== edit.expected) {
            domHistory = null;
            throw new Error(uiText("The page changed. Refresh before editing again."));
        }
        const id = await edit.apply(redo);
        edit.expected = await domAction("read", edit.parentId);
        edit.undone = !redo;
        refreshStructure(id);
    });
}

function changeStructure(row, action, value, original) {
    const parent = parentRow(row);
    if (!row.isConnected || parent?.nodeData.type !== "element")
        return;
    const siblings = parent.nodeData.children;
    const index = siblings.indexOf(row.nodeData);
    const parentId = parent.nodeData.id;
    const boundTab = state.boundTab;
    const before = siblings[index + 1]?.id;
    const source = row.nodeData.id;
    let id = source;
    runDomAction(async () => {
        if (action === "remove" || action === "html") {
            const html = await domAction("read", id);
            if (original !== undefined && original !== html)
                throw new Error(uiText("The page changed. Refresh before editing again."));
            original = html;
        }
        async function apply(forward) {
            if (action === "move") {
                await domAction("move", id, { parentId, before: forward ? value : before });
            } else if (action === "duplicate") {
                if (forward)
                    id = await domAction("duplicate", source);
                else {
                    await domAction("remove", id);
                    id = source;
                }
            } else if (action === "remove") {
                if (forward) {
                    await domAction("remove", id);
                    return parentId;
                }
                // Restore only the removed markup, preserving all live siblings.
                const placeholder = await domAction("create", parentId);
                try {
                    if (before !== undefined)
                        await domAction("move", placeholder, { parentId, before });
                    id = await domAction("html", placeholder, { value: original });
                } catch (error) {
                    if (state.boundTab === boundTab)
                        await domAction("remove", placeholder);
                    throw error;
                }
            } else {
                id = await domAction(action, id, { value: forward ? value : original });
            }
            return id;
        }
        const selected = await apply(true);
        domHistory = null;
        const expected = await domAction("read", parentId);
        if (expected.length < 1000000 && (!original || original.length < 1000000))
            domHistory = { apply, parentId, expected, undone: false };
        refreshStructure(selected);
    });
}

function editMarkup(row) {
    runDomAction(async () => {
        const html = await domAction("read", row.nodeData.id);
        if (!row.isConnected)
            return;
        editDomField(row.querySelector(".dom-tag"), html, value => {
            const markup = value.trim();
            const template = document.createElement("template");
            template.innerHTML = markup;
            if (template.content.childNodes.length !== 1 || !template.content.firstElementChild)
                return setStatus(uiText("Enter a single element or use Delete"), true);
            changeStructure(row, "html", markup, html);
        }, false, true);
    });
}

function domCommands(row) {
    const node = row.nodeData;
    const parent = parentRow(row)?.nodeData;
    const commands = [];
    if (node.type === "element") {
        const tag = row.querySelector(".dom-tag");
        commands.push(["Add attribute", () => tag.dispatchEvent(new MouseEvent("dblclick"))]);
        commands.push(["Copy outer HTML", () => runDomAction(async () => {
            await domAction("copy", node.id);
            setStatus(uiText("Copied HTML"));
        })]);
        if (parent?.type === "element") {
            const index = parent.children.indexOf(node);
            commands.push(["Edit as HTML", () => editMarkup(row), "F2"]);
            const normalize = name => node.namespace === "http://www.w3.org/1999/xhtml" ? name.toLowerCase() : name;
            commands.push(["Rename tag", () => editDomField(tag, normalize(node.name), name => {
                if (!/^[a-zA-Z][a-zA-Z0-9._-]*$/.test(name))
                    return setStatus(uiText("Invalid tag name"), true);
                changeStructure(row, "rename", normalize(name), normalize(node.name));
            })]);
            commands.push(["Duplicate", () => changeStructure(row, "duplicate")]);
            if (index > 0)
                commands.push(["Move up", () => changeStructure(row, "move", parent.children[index - 1].id), "Alt+ArrowUp"]);
            if (index + 1 < parent.children.length)
                commands.push(["Move down", () => changeStructure(row, "move", parent.children[index + 2]?.id), "Alt+ArrowDown"]);
            commands.push(["Delete", () => changeStructure(row, "remove"), "Delete"]);
        }
    }
    if (domHistory)
        commands.push(domHistory.undone ? ["Redo", () => replayStructure(true)] : ["Undo", () => replayStructure(false)]);
    return commands;
}

function openDomCommands(row, x, y) {
    $("dom-actions")?.remove();
    const commands = domCommands(row);
    if (!commands.length)
        return;
    selectNode(row.nodeData.id, row);
    const menu = document.createElement("div");
    menu.id = "dom-actions";
    menu.setAttribute("role", "menu");
    for (const [title, perform, shortcut] of commands) {
        const button = document.createElement("button");
        button.type = "button";
        button.setAttribute("role", "menuitem");
        button.textContent = uiText(title);
        if (shortcut)
            button.append(Object.assign(document.createElement("kbd"), { textContent: shortcut }));
        button.addEventListener("click", () => {
            menu.remove();
            row.focus();
            perform();
        });
        menu.append(button);
    }
    menu.addEventListener("keydown", event => {
        if (event.key === "Escape") {
            menu.remove();
            row.focus();
        } else if (event.key === "ArrowDown") {
            (event.target.nextElementSibling || menu.firstElementChild).focus();
        } else if (event.key === "ArrowUp") {
            (event.target.previousElementSibling || menu.lastElementChild).focus();
        } else {
            return;
        }
        event.preventDefault();
        event.stopPropagation();
    });
    menu.addEventListener("focusout", event => {
        if (!menu.contains(event.relatedTarget))
            menu.remove();
    });
    document.body.append(menu);
    menu.style.left = Math.max(0, Math.min(x, innerWidth - menu.offsetWidth)) + "px";
    menu.style.top = Math.max(0, Math.min(y, innerHeight - menu.offsetHeight)) + "px";
    menu.firstElementChild.focus();
}

$("dom-tree").addEventListener("keydown", event => {
    const row = event.target;
    if (!row.matches(".dom-node-row") || event.isComposing)
        return;
    const key = event.key;
    if ((event.ctrlKey || event.metaKey) && key.toLowerCase() === "z") {
        replayStructure(event.shiftKey);
    } else if (key === "ContextMenu" || (event.shiftKey && key === "F10")) {
        const rect = row.getBoundingClientRect();
        openDomCommands(row, rect.left, rect.bottom);
    } else if (event.altKey || key === "F2" || key === "Delete") {
        const command = domCommands(row).find(item => item[2] === (event.altKey ? "Alt+" : "") + key);
        if (!command)
            return;
        command[1]();
    } else if (key === "Enter") {
        row.querySelector(".dom-tag, .dom-text, .dom-comment")?.dispatchEvent(new MouseEvent("dblclick"));
    } else if (key.startsWith("Arrow")) {
        const visible = [...$("dom-tree").querySelectorAll(".dom-node-row")].filter(r => r.getClientRects().length);
        const index = visible.indexOf(row);
        const group = row.nextElementSibling;
        if ((key === "ArrowLeft" && row.getAttribute("aria-expanded") === "true") ||
            (key === "ArrowRight" && row.getAttribute("aria-expanded") === "false")) {
            row.querySelector(".dom-toggle").click();
        } else {
            const next = key === "ArrowLeft" ? parentRow(row) : key === "ArrowRight" ?
                group?.querySelector(".dom-node-row") : visible[index + (key === "ArrowUp" ? -1 : 1)];
            if (next?.getClientRects().length)
                next.click();
        }
    } else {
        return;
    }
    event.preventDefault();
    event.stopPropagation();
});
function attributePairs(attributes) {
    return Object.entries(attributes ?? {});
}

function renderDomNode(node, depth) {
    const container = document.createDocumentFragment();

    const row = document.createElement("div");
    row.className = "dom-node-row";
    row.dataset.nodeId = node.id ?? "";
    row.nodeData = node;
    row.tabIndex = depth === 0 ? 0 : -1;
    row.setAttribute("role", "treeitem");
    row.setAttribute("aria-level", depth + 1);
    row.addEventListener("contextmenu", event => {
        if (event.target.closest("textarea"))
            return;
        event.preventDefault();
        openDomCommands(row, event.clientX, event.clientY);
    });

    const toggle = document.createElement("span");
    toggle.className = "dom-toggle";
    const children = node.children ?? [];
    toggle.textContent = children.length > 0 ? "\u25be" : "\u00b7";
    row.append(toggle);

    if (node.type === "element") {
        row.inlineStyle = node.attributes?.style ?? "";
        const open = document.createElement("span");
        open.className = "dom-tag";
        open.textContent = `<${node.name ?? "element"}`;
        open.title = uiText("Add attribute");
        open.addEventListener("dblclick", () => {
            const slot = document.createElement("span");
            open.after(slot);
            editDomField(slot, "", input => {
                const match = /^([^\s=]+)(?:\s*=\s*([\s\S]*))?$/.exec(input.trim());
                if (!match || !validAttributeName(node, match[1]))
                    return;
                const raw = match[2] ?? "";
                const value = raw.replace(/^(["'])([\s\S]*)\1$/, "$2");
                send("editAttribute", { nodeId: node.id, name: match[1], value });
            }, true);
        });
        row.append(open);

        for (const [name, value] of attributePairs(node.attributes)) {
            const nameElement = document.createElement("span");
            nameElement.className = "dom-attr-name";
            nameElement.textContent = ` ${name}`;
            nameElement.addEventListener("dblclick", () => editDomField(nameElement, name, input => {
                const next = input.trim();
                if (!next)
                    send("editAttribute", { nodeId: node.id, name, value, remove: true });
                else if (next !== name && validAttributeName(node, next))
                    send("editAttribute", { nodeId: node.id, previousName: name, name: next, value });
            }));
            const valueElement = document.createElement("span");
            valueElement.className = "dom-attr-value";
            valueElement.textContent = `="${value}"`;
            valueElement.addEventListener("dblclick", () => editDomField(valueElement, value, next =>
                send("editAttribute", { nodeId: node.id, name, value: next })));
            row.append(nameElement, valueElement);
        }

        const close = document.createElement("span");
        close.className = "dom-tag";
        close.textContent = ">";
        row.append(close);

        if (node.display)
            row.append(badge(node.display));
        if (node.scrollable)
            row.append(badge("scroll"));
        if (node.invisible)
            row.append(badge("hidden"));
        if (node.stackingContext)
            row.append(badge("stack"));
    } else if (node.type === "text") {
        const text = document.createElement("span");
        text.className = "dom-text";
        text.textContent = JSON.stringify(node.text ?? "");
        text.addEventListener("dblclick", () => editDomField(text, node.text ?? "", value =>
            send("editText", { nodeId: node.id, value })));
        row.append(text);
    } else if (node.type === "comment") {
        const comment = document.createElement("span");
        comment.className = "dom-comment";
        comment.textContent = `<!--${node.data ?? ""}-->`;
        comment.addEventListener("dblclick", () => editDomField(comment, node.data ?? "", value =>
            send("editText", { nodeId: node.id, value })));
        row.append(comment);
    } else {
        const label = document.createElement("span");
        label.className = "dom-node-label";
        label.textContent = `${node.type ?? "node"} ${node.name ?? ""}`.trim();
        row.append(label);
    }

    row.addEventListener("mouseenter", () => {
        if (node.id !== undefined)
            send("highlightNode", { nodeId: node.id });
    });
    row.addEventListener("mouseleave", () => send("clearHighlight"));
    if (node.type === "element") {
        const more = document.createElement("button");
        more.textContent = "⋯";
        more.className = "dom-more";
        more.tabIndex = -1;
        more.title = uiText("Node actions");
        more.setAttribute("aria-label", more.title);
        more.addEventListener("click", event => {
            event.stopPropagation();
            const rect = more.getBoundingClientRect();
            openDomCommands(row, rect.left, rect.bottom);
        });
        row.append(more);
    }
    row.addEventListener("click", () => {
        selectNode(node.id, row);
        row.focus();
    });

    container.append(row);

    if (children.length > 0) {
        const childContainer = document.createElement("div");
        childContainer.className = "dom-children";
        let expanded = treeExpansion.get(node.id) ?? depth < 3;
        row.setAttribute("aria-expanded", String(expanded));
        toggle.textContent = expanded ? "▾" : "▸";
        childContainer.hidden = !expanded;

        for (const child of children)
            childContainer.append(renderDomNode(child, depth + 1));

        toggle.addEventListener("click", event => {
            event.stopPropagation();
            expanded = childContainer.hidden;
            treeExpansion.set(node.id, expanded);
            row.setAttribute("aria-expanded", String(expanded));
            childContainer.hidden = !expanded;
            toggle.textContent = expanded ? "\u25be" : "\u25b8";
        });

        container.append(childContainer);
    }

    return container;
}

function badge(text) {
    const element = document.createElement("span");
    element.className = "dom-badge";
    element.textContent = text;
    return element;
}

// Draw the inspector's own scene. Rectangles are clipped viewport bounds, not
// clones of inspected elements. No scripts or styles run in the inspected page.
const layers = (() => {
    const toggle = $("toggle-layers");
    const panel = $("dom-layers");
    const canvas = $("layers-canvas");
    const depth = $("layers-depth");
    const readout = $("layers-readout");
    let documentId, snapshot, camera, drag, hover, frame, timer, pending;
    let serial = 0;
    let projected = [];

    function reset() {
        camera = { yaw: -0.52, pitch: 0.47, zoom: 1, x: 0, y: 0 };
        depth.value = "18";
        repaint();
    }

    function repaint() {
        if (!panel.hidden && !frame) frame = requestAnimationFrame(draw);
    }

    function draw() {
        frame = null;
        const width = canvas.clientWidth, height = canvas.clientHeight;
        if (!width || !height) return;
        const scale = Math.min(devicePixelRatio, 2);
        if (canvas.width !== Math.round(width * scale)) canvas.width = Math.round(width * scale);
        if (canvas.height !== Math.round(height * scale)) canvas.height = Math.round(height * scale);
        const ctx = canvas.getContext("2d");
        ctx.setTransform(scale, 0, 0, scale, 0, 0);
        ctx.clearRect(0, 0, width, height);
        projected = [];
        if (!snapshot?.boxes.length) {
            readout.textContent = pending ? uiText("Reading layout…") : uiText("No visible boxes");
            return;
        }

        const { yaw, pitch, x, y, zoom } = camera;
        const cy = Math.cos(yaw), sy = Math.sin(yaw);
        const cp = Math.cos(pitch), sp = Math.sin(pitch);
        const gap = Number(depth.value);
        const zSpan = snapshot.maxDepth * gap;
        const fit = 0.9 * zoom * Math.min(width / (snapshot.width + zSpan), height / (snapshot.height + zSpan));
        // Orthographic rotation. Keep all planes front-facing for unambiguous
        // back-to-front painting and reverse-order hit testing.
        function project(u, v, z) {
            u -= snapshot.width / 2;
            v -= snapshot.height / 2;
            z -= zSpan / 2;
            return [width / 2 + x + fit * (u * cy + z * sy),
                height / 2 + y + fit * (v * cp - (z * cy - u * sy) * sp)];
        }
        function face(points, color, opacity, stroke = 0) {
            ctx.beginPath();
            for (const [u, v] of points) ctx.lineTo(u, v);
            ctx.closePath();
            ctx.globalAlpha = opacity;
            ctx.fillStyle = color;
            ctx.fill();
            if (stroke) {
                ctx.globalAlpha = 1;
                ctx.strokeStyle = color;
                ctx.lineWidth = stroke;
                ctx.stroke();
            }
        }

        const accent = getComputedStyle(canvas).color;
        const ink = getComputedStyle(panel).color;
        let selected, hovered;
        for (const box of snapshot.boxes) {
            const { left, top, right, bottom, level, id } = box;
            const z = level * gap;
            const points = [project(left, top, z), project(right, top, z), project(right, bottom, z), project(left, bottom, z)];
            const hull = { ...box, points };
            projected.push(hull);
            if (id === state.selectedNodeId) selected = hull;
            if (id === hover) hovered = hull;
            const color = `hsl(${195 + level * 19} 70% 54%)`;
            if (gap > 0) {
                const dx = -fit * gap * sy, dy = fit * gap * cy * sp;
                const back = points.map(([u, v]) => [u + dx, v + dy]);
                const i = dx > 0 ? 1 : 3, j = dy > 0 ? 2 : 0;
                for (const edge of [i, j]) {
                    const next = (edge + 1) % 4;
                    face([points[edge], points[next], back[next], back[edge]], color, 0.28);
                }
            }
            face(points, color, 0.18, 0.8);
        }
        if (selected) face(selected.points, accent, 0.5, 2.5);
        if (hovered) face(hovered.points, ink, 0.15, 1.5);
        ctx.globalAlpha = 1;
        const active = hovered || selected;
        const count = snapshot.boxes.length + (snapshot.truncated ? "+" : "");
        readout.textContent = active ? `${active.label} · ${active.level} / ${snapshot.maxDepth}` : uiText`${count} boxes`;
        readout.title = readout.textContent;
    }

    function request() {
        if (panel.hidden || document.hidden || !documentId || pending) return;
        pending = ++serial;
        send("domLayers", { documentId, request: pending });
    }

    function receive(data) {
        if (data.request !== pending || panel.hidden) return;
        pending = null;
        const result = data.snapshot;
        snapshot = null;
        if (result?.width && result.height && result.boxes?.length) {
            const boxes = [];
            let maxDepth = 0;
            // Resolve only the IDs returned by the renderer in a single DOM
            // traversal. Hidden/collapsed tree rows retain their logical depth.
            const bounds = new Map(result.boxes.map(box => [box[0], box]));
            for (const row of $("dom-tree").querySelectorAll(".dom-node-row")) {
                const node = row.nodeData;
                const box = bounds.get(node.id);
                if (!box) continue;
                const [id, left, top, w, h] = box;
                const level = Math.min(64, Number(row.getAttribute("aria-level")) - 1);
                maxDepth = Math.max(maxDepth, level);
                const label = node.name.toLowerCase() + (node.attributes?.id ? "#" + node.attributes.id : "");
                boxes.push({ id, label, level, left, top, right: left + w, bottom: top + h });
                if (boxes.length === bounds.size) break;
            }
            boxes.sort((a, b) => a.level - b.level);
            snapshot = { width: result.width, height: result.height, boxes, maxDepth, truncated: result.truncated };
        }
        repaint();
        // Scrolling and CSS transforms can change geometry without DOM mutations.
        // Only poll while visible and never queue requests behind a slow renderer.
        if (!document.hidden) timer = setTimeout(request, 1200);
    }

    function treeChanged(id) {
        documentId = id;
        toggle.disabled = !id;
        clearTimeout(timer);
        snapshot = null;
        projected = [];
        hover = null;
        request();
        repaint();
    }

    const resize = new ResizeObserver(repaint);
    function close() {
        if (panel.hidden) return;
        panel.hidden = true;
        toggle.setAttribute("aria-pressed", "false");
        resize.disconnect();
        clearTimeout(timer);
        cancelAnimationFrame(frame);
        frame = pending = snapshot = drag = hover = null;
        projected = [];
        canvas.width = canvas.height = 0;
        readout.textContent = readout.title = "";
    }

    toggle.onclick = () => {
        if (!panel.hidden) return close();
        document.querySelector('[data-panel="inspector"]').click();
        toggle.setAttribute("aria-pressed", "true");
        panel.hidden = false;
        reset();
        resize.observe(canvas);
        request();
        canvas.focus();
    };
    $("layers-reset").onclick = reset;
    depth.oninput = repaint;
    document.addEventListener("visibilitychange", () => {
        clearTimeout(timer);
        if (!document.hidden) request();
    });
    window.addEventListener("pagehide", close);
    for (const tab of document.querySelectorAll('.tool-tab:not([data-panel="inspector"])'))
        tab.addEventListener("click", close);

    function pick(event) {
        const rect = canvas.getBoundingClientRect();
        const x = event.clientX - rect.left, y = event.clientY - rect.top;
        for (let i = projected.length - 1; i >= 0; --i) {
            const { points, id } = projected[i];
            if (points.every(([u, v], index) => {
                const [nx, ny] = points[(index + 1) % 4];
                return (nx - u) * (y - v) >= (ny - v) * (x - u);
            })) return id;
        }
        return null;
    }

    function move(dx, dy, pan) {
        if (pan) {
            camera.x += dx;
            camera.y += dy;
        } else {
            camera.yaw = Math.max(-1.4, Math.min(1.4, camera.yaw + dx * 0.01));
            camera.pitch = Math.max(-1.4, Math.min(1.4, camera.pitch - dy * 0.01));
        }
        repaint();
    }

    function zoom(factor) {
        camera.zoom = Math.max(0.2, Math.min(12, camera.zoom * factor));
        repaint();
    }

    canvas.onpointerdown = event => {
        if (event.button !== 0 || drag) return;
        canvas.setPointerCapture(event.pointerId);
        drag = { id: event.pointerId, x: event.clientX, y: event.clientY, moved: false };
    };
    canvas.onpointermove = event => {
        if (!drag) {
            const id = pick(event);
            if (id !== hover) {
                hover = id;
                repaint();
            }
            return;
        }
        if (drag.id !== event.pointerId) return;
        const dx = event.clientX - drag.x, dy = event.clientY - drag.y;
        if (!drag.moved && Math.hypot(dx, dy) < 4) return;
        hover = null;
        drag.moved = true;
        drag.x = event.clientX;
        drag.y = event.clientY;
        move(dx, dy, event.shiftKey);
    };
    canvas.onpointerup = event => {
        if (drag?.id !== event.pointerId) return;
        const id = drag.moved ? null : pick(event);
        drag = null;
        if (id !== null) revealDomNode(id);
    };
    canvas.onlostpointercapture = canvas.onpointercancel = () => { drag = null; };
    canvas.onpointerleave = () => { hover = null; repaint(); };
    canvas.addEventListener("wheel", event => {
        event.preventDefault();
        zoom(Math.exp(-Math.sign(event.deltaY) * 0.13));
    }, { passive: false });
    canvas.onkeydown = event => {
        const delta = { ArrowLeft: [-15, 0], ArrowRight: [15, 0], ArrowUp: [0, -15], ArrowDown: [0, 15] }[event.key];
        if (delta) move(...delta, event.shiftKey);
        else if (event.key === "+" || event.key === "=") zoom(1.15);
        else if (event.key === "-") zoom(1 / 1.15);
        else if (event.key === "0") reset();
        else return;
        event.preventDefault();
    };

    return { close, treeChanged, receive, repaint };
})();

function renderDomTree(tree) {
    const treeElement = $("dom-tree");
    const hadFocus = restoreTreeFocus || treeElement.contains(document.activeElement);
    restoreTreeFocus = false;
    const { scrollTop, scrollLeft } = treeElement;
    $("dom-actions")?.remove();
    treeElement.replaceChildren();
    layers.treeChanged(tree?.id);
    if (!tree) {
        treeElement.append(emptyNote(uiText("No DOM tree available.")));
        return;
    }
    treeElement.append(renderDomNode(tree, 0));
    applyTreeFilter();
    treeElement.scrollTop = scrollTop;
    treeElement.scrollLeft = scrollLeft;

    if (state.selectedNodeId !== null) {
        const selected = findNodeRow(state.selectedNodeId);
        if (selected) {
            selectNode(state.selectedNodeId, selected);
            if (hadFocus)
                selected.focus();
        } else {
            state.selectedNodeId = null;
            for (const id of ["style-rules", "computed-styles", "box-model", "box-properties"])
                $(id).replaceChildren();
        }
    }
}

function emptyNote(text) {
    return Object.assign(document.createElement("div"), { className: "empty-note", textContent: text });
}

function applyTreeFilter() {
    const filter = state.treeFilter.trim().toLowerCase();
    let count = 0;
    const matches = new Set();
    for (const row of $("dom-tree").querySelectorAll(".dom-node-row")) {
        const node = row.nodeData;
        const match = filter && (row.textContent.toLowerCase().includes(filter) ||
            (filter[0] === "#" && node.attributes?.id?.toLowerCase() === filter.slice(1)) ||
            (filter[0] === "." && node.attributes?.class?.toLowerCase().split(/\s+/).includes(filter.slice(1))));
        row.classList.toggle("tree-match", Boolean(match));
        if (match) {
            ++count;
            for (let ancestor = row; ancestor && !matches.has(ancestor); ancestor = parentRow(ancestor))
                matches.add(ancestor);
        }
    }
    for (const row of $("dom-tree").querySelectorAll(".dom-node-row")) {
        row.hidden = Boolean(filter && !matches.has(row));
        row.style.display = row.hidden ? "none" : "";
        const children = row.nextElementSibling;
        if (!children?.classList.contains("dom-children"))
            continue;
        // Filtering must not overwrite the user's saved expansion state.
        const expanded = filter ? matches.has(row) : row.getAttribute("aria-expanded") === "true";
        children.hidden = !expanded;
        row.querySelector(".dom-toggle").textContent = expanded ? "▾" : "▸";
    }
    $("tree-results").textContent = filter ? String(count) : "";
}

function revealDomNode(nodeId) {
    if (state.treeFilter) {
        state.treeFilter = $("tree-filter").value = "";
        applyTreeFilter();
    }
    const target = findNodeRow(nodeId);
    if (!target) {
        state.selectedNodeId = nodeId;
        send("refreshDom");
        return;
    }
    selectNode(nodeId, target);
}

function findNodeRow(nodeId) {
    return $("dom-tree").querySelector(`.dom-node-row[data-node-id="${nodeId}"]`);
}

function selectNode(nodeId, row) {
    layers.repaint();
    state.selectedNodeId = nodeId;
    for (const element of $("dom-tree").querySelectorAll(".dom-node-row.selected"))
        element.classList.remove("selected");
    const target = row ?? findNodeRow(nodeId);
    if (target) {
        for (let ancestor = parentRow(target); ancestor; ancestor = parentRow(ancestor)) {
            if (ancestor.nextElementSibling.hidden)
                ancestor.querySelector(".dom-toggle").click();
        }
        const previous = $("dom-tree").querySelector('[tabindex="0"]');
        if (previous) {
            previous.tabIndex = -1;
            previous.setAttribute("aria-selected", "false");
        }
        target.tabIndex = 0;
        target.setAttribute("aria-selected", "true");
        target.classList.add("selected");
        target.scrollIntoView({ block: "nearest" });
    }

    $("style-rules").replaceChildren(emptyNote(uiText("Loading style rules\u2026")));
    $("computed-styles").replaceChildren();
    $("box-model").replaceChildren(emptyNote(uiText("Loading layout\u2026")));
    $("box-properties").replaceChildren();
    send("inspectNode", { nodeId });
}

function selectedElementStyle() {
    return findNodeRow(state.selectedNodeId)?.inlineStyle ?? null;
}

function validAttributeName(node, name) {
    try {
        document.createAttribute(name);
    } catch {
        setStatus(uiText("Invalid attribute name"), true);
        return false;
    }
    if (Object.keys(node.attributes ?? {}).some(existing => existing.toLowerCase() === name.toLowerCase())) {
        setStatus(uiText("Attribute already exists"), true);
        return false;
    }
    return true;
}

function editDomField(field, value, commit, adding = false, markup = false) {
    const row = field.closest(".dom-node-row");
    const editor = document.createElement("textarea");
    editor.rows = Math.min(6, value.split("\n").length);
    editor.cols = Math.max(16, Math.min(65, value.length + 2));
    editor.style.cssText = "font: inherit; color: var(--tool-text); background: var(--tool-bg-raised); border: 1px solid var(--tool-accent)";
    if (markup) {
        editor.rows = 8;
        editor.cols = 40;
        editor.setAttribute("aria-label", uiText("Edit as HTML"));
        row.classList.add("editing-html");
    }
    editor.spellcheck = false;
    editor.value = value;
    const initialValue = editor.value;
    if (adding)
        editor.placeholder = 'name="value"';
    const tab = state.boundTab;
    let finished = false;
    function finish(save) {
        if (finished)
            return;
        finished = true;
        const changed = editor.value !== initialValue;
        if (adding)
            editor.remove();
        else
            editor.replaceWith(field);
        row.classList.remove("editing-html");
        if (save && changed && state.boundTab === tab && row.isConnected) {
            restoreTreeFocus = true;
            commit(editor.value);
        }
    }
    editor.addEventListener("click", event => event.stopPropagation());
    editor.addEventListener("keydown", event => {
        if (event.isComposing || (event.key !== "Escape" && (event.key !== "Enter" || event.shiftKey)))
            return;
        event.preventDefault();
        event.stopPropagation();
        finish(event.key === "Enter");
        row.focus();
    });
    editor.addEventListener("blur", () => finish(!markup));
    field.replaceWith(editor);
    editor.focus();
    editor.select();
}



// -- Inspector: styles / computed / layout -------------------------------------

function maybeColorSwatch(value) {
    const text = String(value ?? "").trim();
    if (/^#([0-9a-f]{3}|[0-9a-f]{6}|[0-9a-f]{8})$/i.test(text)
        || /^(rgb|rgba|hsl|hsla)\(/i.test(text)
        || ["red", "blue", "green", "black", "white", "gray", "grey", "orange", "purple", "yellow", "cyan", "magenta", "transparent", "currentcolor"].includes(text.toLowerCase())) {
        const swatch = document.createElement("span");
        swatch.className = "style-swatch";
        swatch.style.backgroundColor = text;
        return swatch;
    }
    return null;
}

// A matched rule can affect many nodes. Apply edits only to the selected
// element, leaving the shared stylesheet and inherited declarations alone.
function editDeclaration(line, declaration, inline) {
    const nodeId = state.selectedNodeId;
    const original = selectedElementStyle();
    if (original === null || line.querySelector("textarea"))
        return;

    const name = declaration?.name;
    const value = declaration?.value ?? "";
    const editor = document.createElement("textarea");
    editor.rows = 2;
    editor.spellcheck = false;
    editor.placeholder = "color: red";
    editor.value = name ? `${name}: ${value}${declaration.priority ? " !important" : ""}` : "";
    const label = document.createElement("div");
    label.className = "rule-source";
    label.textContent = inline ? uiText("Edit inline style · Clear to remove") : uiText("Override on this element");
    editor.setAttribute("aria-label", label.textContent);
    const previous = Array.from(line.childNodes);
    const initial = editor.value;
    const close = () => {
        line.replaceChildren(...previous);
        line.focus();
    };

    editor.addEventListener("keydown", event => {
        if (event.isComposing || (event.key !== "Enter" && event.key !== "Escape"))
            return;
        event.preventDefault();
        event.stopPropagation();
        if (event.key === "Escape" || editor.value === initial) {
            close();
            return;
        }
        if (state.selectedNodeId !== nodeId || original !== selectedElementStyle()) {
            close();
            setStatus(uiText("Selection changed. Refresh and try again."), true);
            return;
        }

        const input = editor.value.trim().replace(/;$/, "").trim();
        const style = document.createElement("div").style;
        style.cssText = original;
        if (inline)
            style.removeProperty(name);
        if (input) {
            const colon = input.indexOf(":");
            const key = input.slice(0, colon).trim();
            const raw = input.slice(colon + 1).trim();
            const priority = /!\s*important$/i.test(raw) ? "important" : "";
            const next = raw.replace(/!\s*important$/i, "").trim();
            // Use a separate block so an invalid value cannot silently keep
            // a previous valid value for the same property.
            const check = document.createElement("div").style;
            if (colon > 0 && next)
                check.setProperty(key, next, priority);
            if (!check.length) {
                label.textContent = uiText("Invalid declaration. Enter a property and value.");
                label.classList.add("invalid");
                return;
            }
            style.setProperty(key, next, priority);
        } else if (!inline) {
            close();
            return;
        }
        close();
        send("editAttribute", { nodeId, name: "style", value: style.cssText });
    });
    editor.addEventListener("blur", () => {
        if (line.contains(editor))
            line.replaceChildren(...previous);
    });
    line.replaceChildren(label, editor);
    editor.focus();
    if (name)
        editor.setSelectionRange(name.length + 2, name.length + 2 + value.length);
}

function enableDeclarationEdit(line, declaration, inline) {
    line.tabIndex = 0;
    line.setAttribute("role", "button");
    line.title = inline ? uiText("Edit inline style") : uiText("Override on this element");
    line.addEventListener("click", () => editDeclaration(line, declaration, inline));
    line.addEventListener("keydown", event => {
        if (event.target === line && (event.key === "Enter" || event.key === " ")) {
            event.preventDefault();
            editDeclaration(line, declaration, inline);
        }
    });
}

// Track longhands independently so a later margin-left does not cross out
// the other three contributions of a margin shorthand.
const matchedLonghands = new Map();

function jumpToDeclaration(name) {
    const line = matchedLonghands.get(name)?.line;
    if (!line?.isConnected) {
        setStatus(uiText("No matching authored declaration."), true);
        return;
    }
    $("rule-filter").value = "";
    applyRuleFilter();
    document.querySelector('[data-side="styles"]').click();
    line.focus();
    line.scrollIntoView({ block: "center" });
}

function renderAppliedRules(rules) {
    matchedLonghands.clear();
    const container = $("style-rules");
    container.replaceChildren();
    const list = Array.isArray(rules) ? rules : [];
    state.appliedRules = list;
    const editable = selectedElementStyle() !== null;
    if (editable) {
        const add = document.createElement("div");
        add.className = "rule-declaration add-style";
        add.textContent = uiText("+ Add inline style");
        enableDeclarationEdit(add, null, false);
        container.append(add);
    }

    if (list.length === 0) {
        container.append(emptyNote(uiText("No applied style rules were reported for this node. Computed styles are in the Computed tab.")));
        return;
    }

    // The engine emits winning rules first, then ancestors in proximity
    // order. Within one block, the last valid declaration wins a tie.
    const properties = document.createElement("span").style;
    const candidates = new Set();
    for (const entry of list) {
        // The backend wraps each rule as {rule: {...}, isSystem, matchedSelectorIndexes, inheritedNodeId?} —
        // older call sites passed the bare rule, so unwrap defensively.
        const rule = entry && typeof entry === "object" && entry.rule ? entry.rule : entry;
        const block = document.createElement("div");
        block.className = "rule-block";

        const inline = rule.type === 100 && entry.inheritedNodeId == null;
        const selectors = rule.type === 100 ? "element.style" : Array.isArray(rule.selectors) ? rule.selectors.join(", ") : (rule.cssText || "\u2026");
        block.append(Object.assign(document.createElement("div"), { className: "rule-selector", textContent: selectors }));

        if (entry && entry.inheritedNodeId !== undefined && entry.inheritedNodeId !== null) {
            block.append(Object.assign(document.createElement("div"), {
                className: "rule-source",
                textContent: uiText`Inherited from node ${entry.inheritedNodeId}`,
            }));
        }

        const ruleId = rule.ruleId;
        if (ruleId && ruleId.url && !(rule.ruleToken && ruleId.domElementUniqueId)) {
            const source = document.createElement("div");
            source.className = "rule-source";
            source.textContent = `${ruleId.url}${ruleId.ruleCount !== undefined ? uiText` \u00b7 ${ruleId.ruleCount} rules` : ""}`;
            block.append(source);
        }

        for (const declaration of rule.declarations ?? []) {
            const line = document.createElement("div");
            line.className = "rule-declaration";
            line.dataset.property = declaration.name;
            line.dataset.priority = declaration.priority || "";
            line.dataset.invalid = String(declaration.isValid === false);

            const swatch = maybeColorSwatch(declaration.value);
            if (swatch)
                line.append(swatch);

            line.append(Object.assign(document.createElement("span"), { className: "decl-name", textContent: `${declaration.name}: ` }));
            line.append(Object.assign(document.createElement("span"), { className: "decl-value", textContent: declaration.value ?? "" }));
            if (declaration.priority) {
                line.append(document.createTextNode(" "));
                line.append(Object.assign(document.createElement("span"), { className: "decl-priority", textContent: `!${declaration.priority}` }));
            }
            line.append(";");
            if (declaration.isValid === false)
                line.append(Object.assign(document.createElement("span"), { className: "decl-priority", textContent: uiText(" (invalid)") }));
            if (editable)
                enableDeclarationEdit(line, declaration, inline);
            block.append(line);
        }

        if (!rule.declarations || rule.declarations.length === 0) {
            block.append(Object.assign(document.createElement("div"), {
                className: "rule-declaration decl-value",
                textContent: rule.cssText || "",
            }));
        }

        const declarations = rule.declarations ?? [];
        const lines = block.querySelectorAll(".rule-declaration");
        for (let index = declarations.length - 1; index >= 0; --index) {
            const declaration = declarations[index];
            if (declaration.isValid === false || (entry.inheritedNodeId != null && !declaration.inherits))
                continue;
            const line = lines[index];
            candidates.add(line);
            // Ask the engine which properties a shorthand represents, even
            // if its authored value is an unresolved var() expression.
            properties.cssText = "";
            if (!declaration.isCustomProperty)
                properties.setProperty(declaration.name, "initial");
            for (let part = 0; part < (properties.length || 1); ++part) {
                const key = properties.item(part) || declaration.name;
                const winner = matchedLonghands.get(key);
                if (!winner || (entry.inheritedNodeId === winner.owner && declaration.priority && !winner.line.dataset.priority))
                    matchedLonghands.set(key, { line, owner: entry.inheritedNodeId, value: declaration.value });
            }
        }
        installRuleTools(rule, block);
        container.append(block);
    }
    for (const { line } of matchedLonghands.values())
        candidates.delete(line);
    for (const line of candidates)
        line.classList.add("css-overridden");

    for (const field of container.querySelectorAll(".rule-declaration .decl-value")) {
        const text = field.textContent;
        const variables = /\/\*[\s\S]*?\*\/|"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'|\bvar\(\s*(--[\w-]+)(?=\s*[,\)])/gi;
        let start = 0;
        for (const match of text.matchAll(variables)) {
            const name = match[1];
            if (!name) continue;
            const index = match.index + match[0].indexOf(name);
            if (!start) field.replaceChildren();
            const definition = matchedLonghands.get(name);
            const link = cssButton(name, () => jumpToDeclaration(name), definition ? name + ": " + definition.value : uiText("No matching authored declaration."));
            link.classList.add("css-variable");
            link.setAttribute("aria-disabled", String(!definition));
            field.append(text.slice(start, index), link);
            start = index + name.length;
        }
        if (start) field.append(text.slice(start));
    }
    if (sheetUndo)
        container.prepend(cssButton(uiText("Undo sheet change"), undoSheetEdit));
    applyRuleFilter();
}

function applyRuleFilter() {
    const filter = $("rule-filter").value.trim().toLowerCase();
    for (const block of $("style-rules").querySelectorAll(".rule-block"))
        block.style.display = !filter || block.textContent.toLowerCase().includes(filter) ? "" : "none";
}

function renderComputedStyle(properties) {
    state.computedStyles = Object.entries(properties ?? {});
    renderComputedFilter();
}

function renderComputedFilter() {
    const filter = $("style-filter").value.trim().toLowerCase();
    const container = $("computed-styles");
    container.replaceChildren();
    let shown = 0;
    for (const [name, value] of state.computedStyles) {
        if (filter && !name.toLowerCase().includes(filter) && !String(value).toLowerCase().includes(filter))
            continue;
        const row = document.createElement("div");
        row.className = "style-row";
        const swatch = maybeColorSwatch(value);
        const nameCell = document.createElement("span");
        nameCell.className = "style-name";
        if (swatch)
            nameCell.append(swatch);
        nameCell.append(document.createTextNode(name));
        const valueCell = document.createElement("span");
        valueCell.className = "style-value";
        valueCell.textContent = typeof value === "string" ? value : JSON.stringify(value);
        nameCell.classList.add("css-computed-link");
        nameCell.title = uiText("Find matching declarations");
        nameCell.tabIndex = 0;
        nameCell.onclick = () => jumpToDeclaration(name);
        nameCell.onkeydown = event => { if (event.key === "Enter") nameCell.click(); };
        row.append(nameCell, valueCell);
        container.append(row);
        shown++;
    }
    if (shown === 0)
        container.append(emptyNote(uiText("No styles to show.")));
}

function formatPixels(value) {
    return typeof value === "number" ? `${Math.round(value * 100) / 100}` : String(value ?? "0");
}

function boxNumber(text, position) {
    return Object.assign(document.createElement("span"), { className: `box-num box-num-${position}`, textContent: text });
}

function boxLayer(className, caption, numbers, contentElement) {
    const layer = document.createElement("div");
    layer.className = `box-layer ${className}`;
    layer.append(Object.assign(document.createElement("span"), { className: "box-caption", textContent: caption }));
    layer.append(boxNumber(formatPixels(numbers.top), "top"));
    layer.append(boxNumber(formatPixels(numbers.right), "right"));
    layer.append(boxNumber(formatPixels(numbers.bottom), "bottom"));
    layer.append(boxNumber(formatPixels(numbers.left), "left"));
    if (contentElement)
        layer.append(contentElement);
    return layer;
}

function renderBoxModel(layout) {
    const container = $("box-model");
    state.layout = layout ?? null;
    container.replaceChildren();

    if (!layout || Object.keys(layout).length === 0) {
        container.append(emptyNote(uiText("This node has no layout box.")));
        $("box-properties").replaceChildren(emptyNote(uiText("No box properties.")));
        return;
    }

    const content = Object.assign(document.createElement("div"), {
        className: "box-layer box-layer-content",
        textContent: `${formatPixels(layout.width)}\u00d7${formatPixels(layout.height)}`,
    });

    const padding = boxLayer("box-layer-padding", "padding", {
        top: layout["padding-top"], right: layout["padding-right"], bottom: layout["padding-bottom"], left: layout["padding-left"],
    }, content);
    const border = boxLayer("box-layer-border", "border", {
        top: layout["border-top-width"], right: layout["border-right-width"], bottom: layout["border-bottom-width"], left: layout["border-left-width"],
    }, padding);
    const margin = boxLayer("box-layer-margin", "margin", {
        top: layout["margin-top"], right: layout["margin-right"], bottom: layout["margin-bottom"], left: layout["margin-left"],
    }, border);

    container.append(margin);
    for (const [name, layer] of Object.entries({ margin, padding, border })) {
        for (const edge of ["top", "left", "bottom", "right"]) {
            const key = name + "-" + edge + (name === "border" ? "-width" : "");
            enableBoxEdit(layer.querySelector(".box-num-" + edge), key, formatPixels(layout[key]));
        }
    }
    content.replaceChildren();
    for (const dimension of ["width", "height"]) {
        if (dimension === "height") content.append(" × ");
        const field = document.createElement("span");
        field.textContent = formatPixels(layout[dimension]);
        enableBoxEdit(field, dimension, field.textContent);
        content.append(field);
    }
    container.append(Object.assign(document.createElement("div"), {
        className: "box-size-note",
        textContent: `${formatPixels(layout.width)}\u00d7${formatPixels(layout.height)}   ${layout.position ?? ""}`,
    }));

    const properties = $("box-properties");
    properties.replaceChildren();
    for (const key of ["box-sizing", "display", "float", "line-height", "position", "z-index"]) {
        const row = document.createElement("div");
        row.className = "kv-row";
        row.append(Object.assign(document.createElement("span"), { className: "kv-key", textContent: key }));
        row.append(Object.assign(document.createElement("span"), { className: "kv-value", textContent: layout[key] ?? "\u2014" }));
        properties.append(row);
    }
}

// -- Console --------------------------------------------------------------------

const consolePrompt = $("console-input");
const consoleOptions = $("console-options");
const consoleOutput = $("console-output");
const consoleHistory = [];
const consoleGroups = [];
const pendingInspections = new Map();
const pendingEvaluations = new Set();
let exceptionReported = false;
let historyIndex = 0;
let historyDraft = "";
let completion = null;
let consoleRequest = 0;

function clearConsole() {
    consoleOutput.replaceChildren();
    pendingInspections.clear();
    pendingEvaluations.clear();
    exceptionReported = false;
    closeCompletions();
    consoleGroups.length = 0;
}

function resetConsole() {
    clearConsole();
    consoleHistory.length = 0;
    historyIndex = 0;
    historyDraft = "";
    setConsoleInput("");
}

function consoleValue(value, path = []) {
    const id = value?.objectId;
    if (!Number.isSafeInteger(id))
        return value?.type ? formatValue(value) : formatArgument(value);
    const title = value.objectClass || value.class || value.text || "Object";
    if (path.includes(id))
        return title + " ↻";
    if (path.length >= 6)
        return title + " …";
    const details = document.createElement("details");
    const summary = document.createElement("summary");
    summary.textContent = title;
    details.append(summary);
    details.addEventListener("toggle", () => {
        if (!details.open || details.childElementCount > 1)
            return;
        const body = document.createElement("div");
        body.textContent = uiText("Loading…");
        details.append(body);
        const requestId = ++consoleRequest;
        pendingInspections.set(requestId, { body, path: [...path, id] });
        send("inspectConsoleObject", { requestId, objectId: id });
    });
    return details;
}

function applyConsoleProperties(data) {
    const request = pendingInspections.get(data.requestId);
    pendingInspections.delete(data.requestId);
    if (!request?.body.isConnected)
        return;
    const { body, path } = request;
    body.textContent = data.error || (data.properties?.length ? "" : uiText("No own properties"));
    for (const property of data.properties ?? []) {
        const row = document.createElement("div");
        const name = document.createElement("span");
        name.className = "console-key";
        name.textContent = property.name + ": ";
        row.append(name, property.value ? consoleValue(property.value, path) : uiText("Accessor"));
        body.append(row);
    }
    if (data.truncated)
        body.append(uiText("Showing the first 100 properties"));
}

function appendConsoleRow(text, level, location, values = []) {
    const group = level === "group" || level === "groupCollapsed";
    // An unclosed collapsed group in the page must not swallow user input.
    const parent = level.startsWith("eval-") ? consoleOutput : consoleGroups.at(-1) ?? consoleOutput;
    const previous = parent.lastElementChild;
    const repeatable = !group && !level.startsWith("eval-") && !values.some(value => value?.objectId !== undefined);
    const key = repeatable ? JSON.stringify([level, text, location]) : "";
    const follow = consoleOutput.scrollHeight - consoleOutput.scrollTop - consoleOutput.clientHeight < 32;
    if (key && previous?.repeatKey === key) {
        previous.querySelector(".console-count").textContent = String(++previous.repeatCount);
        return;
    }

    const row = document.createElement("div");
    row.className = "console-row " + level;
    row.dataset.text = text.toLowerCase();
    row.dataset.level = level;
    row.repeatKey = key;
    row.repeatCount = 1;
    const body = document.createElement("div");
    body.className = "row-text";
    if (group) {
        const details = document.createElement("details");
        details.open = level === "group";
        details.append(Object.assign(document.createElement("summary"), { textContent: text || uiText("Group") }));
        body.append(details);
        consoleGroups.push(details);
    } else if (values.some(value => value?.objectId !== undefined)) {
        values.forEach((value, index) => {
            if (index)
                body.append(" ");
            body.append(consoleValue(value));
        });
    } else {
        body.textContent = text;
    }
    row.append(Object.assign(document.createElement("span"), { className: "console-count" }), body);
    if (location?.file && location.file !== "(console)") {
        const link = document.createElement("button");
        link.className = "row-location";
        link.title = location.file;
        link.textContent = (location.file.split("/").pop() || location.file) + ":" + (location.line || 1);
        link.addEventListener("click", () => jumpToSource(location.file, location.line || 1, location.column || 1));
        row.append(link);
    }
    const copy = document.createElement("button");
    copy.className = "console-copy";
    copy.textContent = uiText("Copy");
    copy.addEventListener("click", () => send("consoleCopy", { text: group ? text : body.innerText }));
    row.append(copy);
    parent.append(row);
    applyConsoleVisibility(row);
    if (state.consoleFilter) {
        for (let index = consoleGroups.length - 1; index >= 0; --index)
            applyConsoleVisibility(consoleGroups[index].closest(".console-row"));
    }
    if (follow)
        consoleOutput.scrollTop = consoleOutput.scrollHeight;
}

function applyConsoleVisibility(row) {
    const level = row.dataset.level;
    const matches = row.dataset.text.includes(state.consoleFilter);
    if (level === "group" || level === "groupCollapsed") {
        const details = row.querySelector("details");
        const childMatch = details.querySelector(".console-row:not(.hidden)") !== null;
        row.classList.toggle("hidden", !matches && !childMatch);
        if (state.consoleFilter && childMatch) {
            details.openBeforeFilter ??= details.open;
            details.open = true;
        } else if (details.openBeforeFilter !== undefined) {
            details.open = details.openBeforeFilter;
            delete details.openBeforeFilter;
        }
        return;
    }
    const filterLevel = level === "assert" ? "warn" : ["error", "warn", "info", "debug"].includes(level) ? level : "log";
    const show = level.startsWith("eval-") || (state.consoleLevels.has(filterLevel) && matches);
    row.classList.toggle("hidden", !show);
}

function filterConsoleRows() {
    // Evaluate inner rows first so a matching descendant keeps its header.
    Array.from(consoleOutput.querySelectorAll(".console-row")).reverse().forEach(applyConsoleVisibility);
}

function handleConsoleMessage(message) {
    if (message.kind === "log") {
        const values = message.arguments ?? [];
        const text = values.map(value => value?.class || formatArgument(value)).join(" ");
        appendConsoleRow(text, message.level || "log", message.location, values);
    } else if (message.kind === "error") {
        exceptionReported = pendingEvaluations.size > 0;
        appendConsoleRow((message.name || uiText("Error")) + ": " + (message.message || ""), "error", message.location);
    } else if (message.kind === "trace") {
        appendConsoleRow("trace: " + (message.label ?? ""), "trace", message.location);
    } else if (message.kind === "groupEnd") {
        consoleGroups.pop();
    }
}

function handleEvalResult(data) {
    if (!pendingEvaluations.delete(data.requestId))
        return;
    const reported = exceptionReported;
    exceptionReported = false;
    if (data.noValue && reported)
        return;
    if (!data.ok)
        appendConsoleRow(!data.noValue && data.error || uiText("Evaluation failed"), "eval-error");
    else if (data.isThrow)
        appendConsoleRow(uiText("Uncaught") + " " + formatValue(data.value), "eval-error");
    else
        appendConsoleRow(formatValue(data.value), "eval-result", null, [data.value]);
}

function resizeConsolePrompt() {
    consolePrompt.style.height = "auto";
    consolePrompt.style.height = Math.min(150, consolePrompt.scrollHeight + 2) + "px";
}

function setConsoleInput(text) {
    closeCompletions();
    consolePrompt.value = text;
    consolePrompt.setSelectionRange(text.length, text.length);
    resizeConsolePrompt();
}

function runConsoleInput() {
    const script = consolePrompt.value;
    if (!script.trim() || !state.boundTab)
        return;
    if (consoleHistory.at(-1) !== script)
        consoleHistory.push(script);
    if (consoleHistory.length > 100)
        consoleHistory.shift();
    historyIndex = consoleHistory.length;
    historyDraft = "";
    appendConsoleRow("> " + script, "eval-command");
    consoleOutput.scrollTop = consoleOutput.scrollHeight;
    const requestId = state.nextEvalRequestId++;
    pendingEvaluations.add(requestId);
    send("evaluate", { requestId, script });
    setConsoleInput("");
    consolePrompt.focus();
}

function closeCompletions() {
    completion = null;
    consoleOptions.hidden = true;
    consoleOptions.replaceChildren();
    consolePrompt.removeAttribute("aria-activedescendant");
}

function acceptCompletion(index) {
    const { matches, start, end } = completion;
    const match = matches[index];
    const text = consolePrompt.value;
    setConsoleInput(text.slice(0, start) + match + text.slice(end));
    consolePrompt.setSelectionRange(start + match.length, start + match.length);
}

function highlightCompletion(index) {
    const options = consoleOptions.children;
    if (completion.index >= 0)
        options[completion.index].setAttribute("aria-selected", "false");
    completion.index = (index + options.length) % options.length;
    const current = options[completion.index];
    current.setAttribute("aria-selected", "true");
    consolePrompt.setAttribute("aria-activedescendant", current.id);
    current.scrollIntoView({ block: "nearest" });
}

function applyConsoleCompletion(data) {
    if (!completion || data.requestId !== completion.id)
        return;
    const prefix = data.prefix || "";
    if (completion.end !== consolePrompt.selectionStart || !consolePrompt.value.slice(0, completion.end).endsWith(prefix) || !data.matches?.length) {
        closeCompletions();
        return;
    }
    completion.start = completion.end - prefix.length;
    completion.matches = data.matches;
    if (data.matches.length === 1) {
        acceptCompletion(0);
        return;
    }
    data.matches.forEach((name, i) => {
        const option = document.createElement("div");
        option.id = "completion-" + i;
        option.setAttribute("role", "option");
        option.textContent = name;
        option.addEventListener("mousedown", event => event.preventDefault());
        option.addEventListener("click", () => acceptCompletion(i));
        consoleOptions.append(option);
    });
    consoleOptions.hidden = false;
    highlightCompletion(0);
}

$("clear-console").addEventListener("click", clearConsole);
$("console-run").addEventListener("click", runConsoleInput);
$("console-filter").addEventListener("input", () => {
    state.consoleFilter = $("console-filter").value.trim().toLowerCase();
    filterConsoleRows();
});
for (const checkbox of document.querySelectorAll(".level-chip input")) {
    checkbox.addEventListener("change", () => {
        if (checkbox.checked)
            state.consoleLevels.add(checkbox.dataset.level);
        else
            state.consoleLevels.delete(checkbox.dataset.level);
        filterConsoleRows();
    });
}

document.querySelector('[data-panel="console"]').addEventListener("click", () => {
    consolePrompt.focus();
    resizeConsolePrompt();
});
consolePrompt.addEventListener("input", () => {
    closeCompletions();
    resizeConsolePrompt();
});
consolePrompt.addEventListener("blur", closeCompletions);
consolePrompt.addEventListener("mousedown", closeCompletions);
consolePrompt.addEventListener("keydown", event => {
    if (event.isComposing)
        return;
    const key = event.key;
    if ((event.ctrlKey && key === "l") || (event.metaKey && key === "k")) {
        event.preventDefault();
        clearConsole();
        return;
    }
    const direction = key === "ArrowUp" ? -1 : key === "ArrowDown" ? 1 : 0;
    if (completion && key === "Escape") {
        event.preventDefault();
        event.stopPropagation();
        closeCompletions();
        return;
    }
    if (completion?.matches && !event.shiftKey && (direction || key === "Enter" || key === "Tab" || key === "ArrowRight")) {
        event.preventDefault();
        if (direction)
            highlightCompletion(completion.index + direction);
        else
            acceptCompletion(completion.index);
        return;
    }
    closeCompletions();
    const start = consolePrompt.selectionStart;
    const text = consolePrompt.value;
    if (key === "Enter" && !event.shiftKey) {
        event.preventDefault();
        if (!event.repeat)
            runConsoleInput();
    } else if ((key === "Tab" && !event.shiftKey || (event.ctrlKey && key === " ")) && start && start === consolePrompt.selectionEnd && !/\s/.test(text[start - 1])) {
        event.preventDefault();
        completion = { id: ++consoleRequest, end: start, index: -1 };
        send("completeConsole", { requestId: completion.id, prefix: text.slice(0, start) });
    } else if (direction && start === consolePrompt.selectionEnd && !event.shiftKey &&
        !(direction < 0 ? text.slice(0, start) : text.slice(start)).includes("\n")) {
        const next = historyIndex + direction;
        if (next < 0 || next > consoleHistory.length)
            return;
        event.preventDefault();
        if (historyIndex === consoleHistory.length)
            historyDraft = text;
        historyIndex = next;
        setConsoleInput(consoleHistory[next] ?? historyDraft);
    }
});

// -- Syntax highlighting ----------------------------------------------------------

const JS_KEYWORDS = new Set([
    "const", "let", "var", "function", "return", "if", "else", "for", "while", "do", "switch", "case", "default",
    "break", "continue", "new", "delete", "typeof", "instanceof", "in", "of", "class", "extends", "super", "import",
    "export", "from", "as", "try", "catch", "finally", "throw", "await", "async", "yield", "void", "static", "get",
    "set", "with", "debugger",
]);
const JS_LITERALS = new Set(["true", "false", "null", "undefined", "NaN", "Infinity", "this"]);

// Produces [className, text] segments for one line. `state` carries block-comment status across lines so
// long comments stay colored; strings are kept single-line (unterminated ones just end at the line break).
function tokenizeLine(line, language, state) {
    const segments = [];
    let index = 0;
    if (state.blockComment === undefined)
        state.blockComment = false;
    if (state.braceDepth === undefined)
        state.braceDepth = 0;

    const push = (className, text) => {
        if (text.length > 0)
            segments.push([className, text]);
    };

    while (index < line.length) {
        if (state.blockComment) {
            const end = line.indexOf("*/", index);
            if (end === -1) {
                push("tok-comment", line.slice(index));
                index = line.length;
            } else {
                push("tok-comment", line.slice(index, end + 2));
                index = end + 2;
                state.blockComment = false;
            }
            continue;
        }

        const rest = line.slice(index);
        let match;

        if ((match = /^\/\*/.exec(rest))) {
            state.blockComment = true;
            push("tok-comment", "/*");
            index += 2;
            continue;
        }
        if ((match = /^\/\/.*/.exec(rest))) {
            push("tok-comment", match[0]);
            index += match[0].length;
            continue;
        }
        if ((match = /^(?:"(?:[^"\\]|\\.)*"?|'(?:[^'\\]|\\.)*'?|`(?:[^`\\]|\\.)*`?)/.exec(rest))) {
            push("tok-string", match[0]);
            index += match[0].length;
            continue;
        }

        if (language === "css") {
            if ((match = /^#[0-9a-fA-F]{3,8}(?![\w-])/.exec(rest))) {
                push("tok-number", match[0]);
                index += match[0].length;
                continue;
            }
            if ((match = /^@[a-zA-Z-]+/.exec(rest))) {
                push("tok-atrule", match[0]);
                index += match[0].length;
                continue;
            }
            if ((match = /^-?(?:\d+\.?\d*|\.\d+)(?:[a-z%]+)?/i.exec(rest))) {
                push("tok-number", match[0]);
                index += match[0].length;
                continue;
            }
            if ((match = /^--[\w-]+/.exec(rest))) {
                push("tok-property", match[0]);
                index += match[0].length;
                continue;
            }
            if ((match = /^[.#]?[A-Za-z_-][\w-]*/.exec(rest))) {
                const after = rest.slice(match[0].length).trimStart();
                let className = "";
                if (state.braceDepth > 0 && after.startsWith(":") && !after.startsWith("::"))
                    className = "tok-property";
                else if (state.braceDepth === 0)
                    className = "tok-selector";
                push(className, match[0]);
                index += match[0].length;
                continue;
            }
            if (/^[{}();:,]/.test(rest[0])) {
                if (rest[0] === "{")
                    state.braceDepth++;
                else if (rest[0] === "}")
                    state.braceDepth = Math.max(0, state.braceDepth - 1);
                push("tok-punct", rest[0]);
                index += 1;
                continue;
            }
            push("", rest[0]);
            index += 1;
            continue;
        }

        if ((match = /^-?\d[\w.]*/.exec(rest))) {
            push("tok-number", match[0]);
            index += match[0].length;
            continue;
        }
        if ((match = /^[A-Za-z_$][\w$]*/.exec(rest))) {
            const word = match[0];
            const after = rest.slice(word.length).trimStart();
            if (language === "json") {
                push(after.startsWith(":") ? "tok-key" : "tok-string", word);
            } else if (JS_KEYWORDS.has(word)) {
                push("tok-keyword", word);
            } else if (JS_LITERALS.has(word)) {
                push("tok-literal", word);
            } else if (after.startsWith("(")) {
                push("tok-fn", word);
            } else if (/^[A-Z]/.test(word)) {
                push("tok-type", word);
            } else {
                push("", word);
            }
            index += word.length;
            continue;
        }

        if (/^[{}()[\];,.:?=+\-*/%<>!&|^~]/.test(rest[0])) {
            push("tok-punct", rest[0]);
            index += 1;
            continue;
        }

        push("", rest[0]);
        index += 1;
    }

    return segments;
}

function appendHighlightedLine(lineElement, line, language, state) {
    for (const [className, segment] of tokenizeLine(line, language, state)) {
        if (className)
            lineElement.append(Object.assign(document.createElement("span"), { className, textContent: segment }));
        else
            lineElement.append(document.createTextNode(segment));
    }
}

function language_for_source(contentType) {
    const type = (contentType || "").toLowerCase();
    if (type.includes("json"))
        return "json";
    if (type.includes("css"))
        return "css";
    return "javascript";
}

// -- Sources / debugger ---------------------------------------------------------

function sourceLabel(source) {
    if (source.isInlineSource || !source.url)
        return `<inline script #${source.scriptId}>`;
    return source.url;
}

function loadSourcesPanel() {
    if (state.sources.length === 0)
        send("loadSources");
    if (state.resources.length === 0)
        send("loadResourceList");
    if (SHOW_DEBUGGER_UI && !state.debuggerAttached) {
        send("attachDebugger");
        state.debuggerAttached = true;
        $("debugger-state").textContent = uiText("Debugger attached");
    }
}

// Resources are grouped by type (Scripts / Stylesheets / Images / ...): the question the tree answers is
// "what kinds of things did this page load". The initiator type from Resource Timing decides the bucket,
// with a URL-extension fallback for ambiguous entries such as <link> rows.
function resourceBucket(type, url) {
    const t = (type || "").toLowerCase();
    if (t === "script")
        return "Scripts";
    if (t === "img" || t === "image")
        return "Images";
    if (t === "css")
        return "Stylesheets";
    if (t === "font")
        return "Fonts";
    if (t === "xmlhttprequest" || t === "fetch" || t === "beacon")
        return "XHR / Fetch";
    if (t === "audio" || t === "video" || t === "media" || t === "track")
        return "Media";
    if (t === "iframe" || t === "frame" || t === "object")
        return "Frames";

    const path = (url || "").split(/[?#]/)[0].toLowerCase();
    if (/\.(?:js|mjs|cjs)$/.test(path))
        return "Scripts";
    if (/\.(?:png|jpe?g|gif|webp|avif|svg|ico|bmp)$/.test(path))
        return "Images";
    if (/\.css$/.test(path))
        return "Stylesheets";
    if (/\.(?:woff2?|ttf|otf|eot)$/.test(path))
        return "Fonts";
    if (/\.(?:mp4|webm|mp3|ogg|wav|m4a|aac|flac)$/.test(path))
        return "Media";
    return "Other";
}

function renderSources() {
    const container = $("sources-tree");
    container.replaceChildren();
    const filter = state.sourceFilter.trim().toLowerCase();

    const buckets = new Map();
    const pushRow = (bucket, row) => {
        if (filter && !row.label.toLowerCase().includes(filter))
            return;
        if (!buckets.has(bucket))
            buckets.set(bucket, []);
        buckets.get(bucket).push(row);
    };

    const registryUrls = new Set();
    for (const source of state.sources) {
        if (source.url)
            registryUrls.add(source.url);
        pushRow("Scripts", { label: sourceLabel(source), source, viewable: true });
    }
    for (const resource of state.resources) {
        const bucket = resourceBucket(resource.type, resource.url);
        // A script already listed from the script registry keeps its viewable entry instead of a duplicate URL row.
        if (bucket === "Scripts" && registryUrls.has(resource.url))
            continue;
        pushRow(bucket, { label: resource.url, resource, viewable: false });
    }

    const order = ["Scripts", "Stylesheets", "Images", "Fonts", "XHR / Fetch", "Media", "Frames", "Other"];
    for (const bucket of order) {
        const rows = buckets.get(bucket);
        if (!rows || rows.length === 0)
            continue;
        container.append(Object.assign(document.createElement("div"), {
            className: "source-row source-group",
            textContent: `${uiText(bucket)} (${rows.length})`,
        }));
        for (const row of rows) {
            const element = document.createElement("button");
            element.className = "source-row" + (row.viewable ? "" : " resource-row");
            const label = row.label.replace(/^.*\//, "") || row.label;
            element.textContent = row.viewable ? label : uiText`Timing only · ${label}`;
            if (row.resource) {
                element.title = uiText`${row.label} · ${row.resource.type || "other"} \u00b7 ${row.resource.size || 0} bytes`;
                element.addEventListener("click", () => showResourceDetail(row.resource));
            } else {
                element.title = `${row.label} · ${row.source.documentId}:${row.source.scriptId}`;
                if (state.selectedSource && state.selectedSource.documentId === row.source.documentId
                    && state.selectedSource.scriptId === row.source.scriptId)
                    element.classList.add("selected");
                element.addEventListener("click", () => selectSource(row.source));
            }
            container.append(element);
        }
    }
    if (container.childElementCount === 0)
        container.append(emptyNote(state.resources.length === 0 && state.sources.length === 0
            ? uiText("No scripts or resource timing entries reported yet.")
            : uiText("Nothing matches the filter.")));
}

function showResourceDetail(resource) {
    if (!canLeaveSource())
        return;
    resetSourceEditor(false);
    for (const element of $("sources-tree").querySelectorAll(".source-row.selected"))
        element.classList.remove("selected");
    $("editor-title").textContent = resource.url;
    const body = $("editor-body");
    body.replaceChildren();
    const note = emptyNote(
        uiText`URL: ${resource.url}\nType: ${resource.type || "other"}\nTransfer size: ${resource.size || 0} bytes\n\n`
        + uiText("Source content for this resource kind is not exposed by the engine; the Resource Timing entry ")
        + uiText("records the URL only. Scripts are viewable from their entries above."));
    note.style.whiteSpace = "pre-wrap";
    body.append(note);
}

function selectSource(source, line = 1, column = 0, length = 0) {
    if (sameSource(source, state.selectedSource) && sourceText !== null && !sourceData?.originalName) {
        goToSourceLine(line, column, length);
        return;
    }
    if (!canLeaveSource())
        return;
    resetSourceEditor(false);
    sourceLine = line;
    sourceColumn = column;
    initialMatchLength = length;
    state.selectedSource = source;
    renderSources();
    $("editor-title").textContent = sourceLabel(source);
    $("editor-body").replaceChildren(emptyNote(uiText("Loading source\u2026")));
    send("loadSource", { documentId: source.documentId, scriptId: source.scriptId });
}

function renderSourceContent(data) {
    if (sameSource(scriptSearch?.waiting, data)) {
        scriptSearch.waiting = null;
        if (!data.error)
            collectSourceMatches(scriptSearch, data, (data.text ?? "").replace(/\r\n?/g, "\n"));
        else
            ++scriptSearch.unavailable;
        searchNextScript();
    }
    if (!sameSource(data, state.selectedSource) || (sourceText !== null && !SHOW_DEBUGGER_UI))
        return;
    const body = $("editor-body");
    body.replaceChildren();
    if (data.error) {
        body.append(emptyNote(data.error));
        return;
    }
    if (!sourceData)
        offerEmbeddedSources(data);
    sourceText = (data.text ?? "").replace(/\r\n?/g, "\n");
    sourceData = data;
    $("source-actions").hidden = false;
    $("source-format").disabled = data.contentType === "text/html";
    $("source-format").setAttribute("aria-pressed", "false");
    $("editor-body").classList.remove("formatted");
    const text = sourceText;
    const lines = text.split("\n");
    const highlightState = { blockComment: false };
    const source = state.selectedSource;
    let currentLine = -1;
    if (state.paused && source && state.paused.frames.length > 0) {
        const top = state.paused.frames[0];
        if (top.documentId === data.documentId && top.scriptId === data.scriptId)
            currentLine = top.line;
    }

    lines.forEach((line, index) => {
        const row = document.createElement("div");
        row.className = "source-line";
        if (index + 1 === currentLine)
            row.classList.add("current");

        const gutter = document.createElement("span");
        gutter.className = "line-gutter";
        const lineNumber = index + 1;
        const bpKey = breakpointKey(data.documentId, data.scriptId, lineNumber);
        if (SHOW_DEBUGGER_UI) {
            if (state.breakpoints.has(bpKey))
                gutter.classList.add("breakpoint");
            gutter.textContent = state.breakpoints.has(bpKey) ? `\u25cf ${lineNumber}` : `${lineNumber}`;
            gutter.addEventListener("click", () => toggleBreakpoint(data.documentId, data.scriptId, lineNumber));
        } else {
            gutter.textContent = `${lineNumber}`;
            gutter.addEventListener("click", () => goToSourceLine(lineNumber));
        }

        const text = document.createElement("span");
        text.className = "line-text";
        if (line.length > 16000)
            text.textContent = line;
        else
            appendHighlightedLine(text, line, language_for_source(data.contentType), highlightState);
        if (line.length === 0)
            text.append(document.createTextNode(" "));

        row.append(gutter, text);
        body.append(row);
    });
    goToSourceLine(sourceLine, sourceColumn, initialMatchLength);
    initialMatchLength = 0;
}

// Copies are confined to the inspected document. No path in this editor evaluates code.
let pendingSourceJump = null;
let sourceData = null;
let sourceText = null;
let sourceLine = 1;
let sourceMatch = -1;
let sourceColumn = 0;
let initialMatchLength = 0;
let scriptSearch = null;

// Retrieve registry contents one at a time. Never fetch a resource by its page-provided URL.
function cancelSourceSearch() {
    scriptSearch = null;
    $("source-results").hidden = true;
    $("source-matches").replaceChildren();
}

function startSourceSearch() {
    cancelSourceSearch();
    const query = $("source-search").value;
    if (!query)
        return;
    const scripts = state.sources.slice();
    // Search the actual draft first, even if another inline script shares its HTML document.
    if (state.selectedSource && sourceText !== null && !sourceData?.originalName) {
        const selected = scripts.findIndex(source => sameSource(source, state.selectedSource));
        if (selected >= 0)
            scripts.splice(selected, 1);
        scripts.unshift(state.selectedSource);
    }
    scriptSearch = { query, scripts, index: 0, hits: 0, unavailable: 0, documents: new Set() };
    $("source-results").hidden = false;
    searchNextScript();
}

function searchNextScript() {
    const search = scriptSearch;
    if (!search)
        return;
    const count = $("source-count");
    while (search.index < search.scripts.length && search.hits < 200) {
        const source = search.scripts[search.index++];
        if (source.isInlineSource && search.documents.has(source.documentId))
            continue;
        if (sameSource(source, state.selectedSource) && sourceText !== null && !sourceData?.originalName) {
            collectSourceMatches(search, sourceData, $("source-draft")?.value ?? sourceText);
            continue;
        }
        count.textContent = uiText`Searching ${search.index} of ${search.scripts.length}…`;
        search.waiting = source;
        send("loadSource", { documentId: source.documentId, scriptId: source.scriptId });
        return;
    }
    count.textContent = search.hits >= 200 ? uiText("First 200 matches") : uiText`${search.hits} matches`;
    if (search.unavailable)
        count.textContent += uiText` · ${search.unavailable} unavailable`;
    scriptSearch = null;
}

function collectSourceMatches(search, data, text) {
    const source = search.scripts[search.index - 1];
    // ScriptRegistry::script_content can return the entire HTML document for each inline script.
    if (data.contentType === "text/html")
        search.documents.add(source.documentId);
    let line = 1;
    let start = 0;
    let cursor = 0;
    for (let match = text.indexOf(search.query); match >= 0 && search.hits < 200;
        match = text.indexOf(search.query, match + search.query.length)) {
        for (; cursor < match; ++cursor) {
            if (text[cursor] === "\n") {
                ++line;
                start = cursor + 1;
            }
        }
        const row = document.createElement("button");
        const number = line;
        const column = match - start;
        const label = sourceLabel(source);
        row.textContent = `${label.split("/").pop()}:${number}:${column + 1}`;
        row.title = label;
        const preview = document.createElement("span");
        preview.textContent = text.slice(Math.max(start, match - 16), match + 72).split("\n")[0];
        row.append(preview);
        row.onclick = () => selectSource(source, number, column, search.query.length);
        $("source-matches").append(row);
        ++search.hits;
    }
}

$("source-search").oninput = cancelSourceSearch;
$("source-search").onkeydown = event => {
    if (event.key === "Enter" && !event.isComposing)
        startSourceSearch();
    if (event.key === "Escape")
        cancelSourceSearch();
};

// Only visit embedded originals. A page-controlled source map must never
// cause a privileged network or filesystem request.
function offerEmbeddedSources(generated) {
    const picker = $("source-original");
    picker.hidden = true;
    picker.replaceChildren();
    picker.onchange = null;
    if (generated.contentType === "text/html")
        return;
    const match = /\/\/[#@]\s*sourceMappingURL=(data:application\/json[^\s]*)\s*$/.exec(generated.text ?? "");
    if (!match || match[1].length > 4 * 1024 * 1024)
        return;
    let map;
    try {
        const comma = match[1].indexOf(",");
        const data = decodeURIComponent(match[1].slice(comma + 1));
        const json = match[1].slice(0, comma).endsWith(";base64")
            ? new TextDecoder().decode(Uint8Array.from(atob(data), c => c.charCodeAt(0))) : data;
        map = JSON.parse(json);
    } catch {
        return;
    }
    if (map?.version !== 3 || !Array.isArray(map.sources) || !Array.isArray(map.sourcesContent))
        return;
    picker.append(new Option(uiText("Generated script"), "-1"));
    for (let i = 0; i < Math.min(512, map.sources.length); ++i) {
        if (typeof map.sources[i] === "string" && typeof map.sourcesContent[i] === "string")
            picker.append(new Option(map.sources[i], String(i)));
    }
    picker.hidden = picker.options.length < 2;
    let current = "-1";
    picker.onchange = () => {
        if (!canLeaveSource()) {
            picker.value = current;
            return;
        }
        cancelSourceSearch();
        current = picker.value;
        sourceText = null;
        sourceLine = 1;
        sourceColumn = 0;
        sourceMatch = -1;
        $("source-edit").textContent = uiText("Edit copy");
        $("editor-title").textContent = current === "-1" ? sourceLabel(state.selectedSource) : map.sources[current];
        renderSourceContent(current === "-1" ? generated : { ...generated, text: map.sourcesContent[current], originalName: map.sources[current] });
    };
}

// Add only generated CSS whitespace. Gutter numbers, search offsets, edits
// and exports still address the exact original text, including minified code.
$("source-format").onclick = () => {
    const body = $("editor-body");
    const enabled = body.classList.toggle("formatted");
    $("source-format").setAttribute("aria-pressed", String(enabled));
    if (!enabled)
        return;
    let depth = 0;
    for (const token of body.querySelectorAll(".tok-punct")) {
        const char = token.textContent;
        if (char === "{") ++depth;
        if (char === "}") depth = Math.max(0, depth - 1);
        if ("{};".includes(char) && token.nextSibling) {
            const indent = Math.max(0, depth - Number(token.nextSibling.textContent === "}"));
            token.dataset.break = "\n" + "  ".repeat(Math.min(indent, 16));
        }
    }
};

function sameSource(a, b) {
    return a && b && a.documentId === b.documentId && a.scriptId === b.scriptId;
}

function hasSourceDraft() {
    const editor = $("source-draft");
    return !!editor && editor.value !== sourceText;
}

function canLeaveSource() {
    return !hasSourceDraft() || confirm(uiText("Discard the edited script copy?"));
}

function resetSourceEditor(resetSearch = true) {
    if (resetSearch || hasSourceDraft()) {
        cancelSourceSearch();
        $("source-search").value = "";
    }
    sourceColumn = initialMatchLength = 0;
    pendingSourceJump = null;
    $("source-original").onchange = null;
    $("source-original").replaceChildren();
    $("source-original").hidden = true;
    sourceData = state.selectedSource = sourceText = null;
    sourceMatch = -1;
    sourceLine = 1;
    $("source-actions").hidden = true;
    $("source-edit").textContent = uiText("Edit copy");
    $("source-line").value = $("source-find").value = "";
    $("editor-title").textContent = uiText("Select a source to view it.");
    $("editor-body").replaceChildren(emptyNote(uiText("Choose a script to inspect or edit a local copy.")));
}

function jumpToSource(url, line, column = 1) {
    pendingSourceJump = { url, column: Math.max(0, Number(column) - 1 || 0), line: Math.max(1, Number(line) || 1) };
    document.querySelector('[data-panel="sources"]').click();
    if (state.sources.length)
        resolveSourceJump();
}

function resolveSourceJump() {
    if (!pendingSourceJump)
        return;
    const { url, line, column } = pendingSourceJump;
    pendingSourceJump = null;
    const matches = state.sources.filter(source => url && (source.url === url || source.displayUrl === url));
    if (matches.length === 1 || (matches.length > 1 && matches.every(source =>
        source.isInlineSource && source.documentId === matches[0].documentId)))
        selectSource(matches[0], line, column, 1);
    else
        setStatus(uiText("No unique script matches this location."), true);
}

function updateSourceNote() {
    const note = $("source-note");
    const draft = $("source-draft");
    note.classList.toggle("draft", !!draft);
    note.textContent = draft ? uiText("Local copy · Changes do not run on the page.") : uiText("Loaded script");
    if (hasSourceDraft())
        note.textContent = "● " + note.textContent;
    if (!draft && sourceData?.originalName)
        note.textContent = uiText("Embedded original · Source map");
    if (!draft && sourceData?.contentType === "text/html")
        note.textContent = uiText("Document source · Inline scripts");
    $("source-line").value = sourceColumn ? `${sourceLine}:${sourceColumn + 1}` : String(sourceLine);
}

function goToSourceLine(line, column = 0, length = 0) {
    const editor = $("source-draft");
    const lines = (editor?.value ?? sourceText).split("\n");
    if (!Number.isInteger(line) || line < 1 || line > lines.length) {
        setStatus(uiText("Line number is outside this script."), true);
        return;
    }
    if (!Number.isInteger(column) || column < 0 || column > lines[line - 1].length) {
        setStatus(uiText("Column is outside this line."), true);
        return;
    }
    sourceLine = line;
    sourceColumn = column;
    updateSourceNote();
    if (editor) {
        const start = lines.slice(0, line - 1).reduce((n, text) => n + text.length + 1, 0) + column;
        editor.focus();
        editor.setSelectionRange(start, start + (length || (column ? 0 : lines[line - 1].length)));
        return;
    }
    const body = $("editor-body");
    const row = body.children[line - 1];
    body.querySelector(".source-line.current")?.classList.remove("current");
    row.classList.add("current");
    row.scrollIntoView({ block: "nearest" });
    // Keep the token spans intact while highlighting matches across token boundaries.
    for (const mark of body.querySelectorAll("mark")) {
        const parent = mark.parentNode;
        mark.replaceWith(mark.textContent);
        parent.normalize();
    }
    if (length) {
        let offset = 0;
        for (const token of Array.from(row.querySelector(".line-text").childNodes)) {
            const node = token.nodeType === Node.TEXT_NODE ? token : token.firstChild;
            if (!node)
                continue;
            const end = offset + node.length;
            const startColumn = Math.max(column - offset, 0);
            const endColumn = Math.min(column + length, end) - offset;
            if (startColumn < endColumn) {
                const mark = document.createElement("mark");
                const match = node.splitText(startColumn);
                match.splitText(endColumn - startColumn);
                mark.textContent = match.data;
                match.replaceWith(mark);
            }
            offset = end;
            if (offset >= column + length)
                break;
        }
        row.querySelector("mark")?.scrollIntoView({ block: "nearest", inline: "nearest" });
    }
}

function findInSource(backwards) {
    const query = $("source-find").value;
    if (!query) {
        $("source-find").focus();
        return;
    }
    const text = $("source-draft")?.value ?? sourceText;
    let match = backwards ? (sourceMatch <= 0 ? -1 : text.lastIndexOf(query, sourceMatch - 1))
        : text.indexOf(query, sourceMatch + 1);
    if (match < 0)
        match = backwards ? text.lastIndexOf(query) : text.indexOf(query);
    if (match < 0) {
        setStatus(uiText("No matches in this file."), true);
        return;
    }
    sourceMatch = match;
    const before = text.slice(0, match);
    goToSourceLine(before.split("\n").length, match - before.lastIndexOf("\n") - 1, query.length);
}

$("source-find").addEventListener("input", () => { sourceMatch = -1; });
$("source-next").onclick = () => findInSource(false);
$("source-prev").onclick = () => findInSource(true);
$("source-go").onclick = () => {
    const match = /^(\d+)(?::(\d+))?$/.exec($("source-line").value.trim());
    if (!match)
        return setStatus(uiText("Enter a line or line:column."), true);
    goToSourceLine(Number(match[1]), Number(match[2] ?? 1) - 1, match[2] ? 1 : 0);
};
$("source-wrap").onclick = () => {
    const wrap = $("editor-body").classList.toggle("source-wrapped");
    $("source-wrap").setAttribute("aria-pressed", String(wrap));
};
$("source-line").onkeydown = event => {
    if (event.key === "Enter")
        $("source-go").click();
};
$("panel-sources").addEventListener("keydown", event => {
    if (event.isComposing)
        return;
    if ((event.ctrlKey || event.metaKey) && event.shiftKey && event.key.toLowerCase() === "f") {
        event.preventDefault();
        $("source-search").focus();
        $("source-search").select();
        return;
    }
    if (sourceText === null)
        return;
    if ((event.ctrlKey || event.metaKey) && event.key.toLowerCase() === "s") {
        event.preventDefault();
        $("source-export").click();
        return;
    }
    if ((event.ctrlKey || event.metaKey) && ["f", "g"].includes(event.key.toLowerCase())) {
        event.preventDefault();
        const field = event.key.toLowerCase() === "f" ? $("source-find") : $("source-line");
        field.focus();
        field.select();
    } else if (event.key === "F3" || (event.target === $("source-find") && event.key === "Enter")) {
        event.preventDefault();
        findInSource(event.shiftKey);
    }
});

$("source-edit").onclick = () => {
    if ($("source-draft")) {
        if (!canLeaveSource())
            return;
        cancelSourceSearch();
        $("source-draft").remove();
        $("source-edit").textContent = uiText("Edit copy");
        sourceLine = 1;
        sourceMatch = -1;
        sourceText = null;
        sourceColumn = 0;
        renderSourceContent(sourceData);
        return;
    }
    const draft = document.createElement("textarea");
    $("source-format").disabled = true;
    $("source-format").setAttribute("aria-pressed", "false");
    draft.id = "source-draft";
    draft.setAttribute("aria-label", uiText("Local script copy"));
    draft.wrap = "off";
    draft.spellcheck = false;
    draft.value = sourceText;
    draft.addEventListener("input", () => {
        sourceMatch = -1;
        cancelSourceSearch();
        updateLine();
    });
    const updateLine = () => {
        const before = draft.value.slice(0, draft.selectionStart);
        sourceLine = before.split("\n").length;
        sourceColumn = before.length - before.lastIndexOf("\n") - 1;
        updateSourceNote();
    };
    draft.addEventListener("keyup", updateLine);
    draft.addEventListener("click", updateLine);
    $("editor-body").replaceChildren(draft);
    $("source-edit").textContent = uiText("Revert");
    goToSourceLine(sourceLine, sourceColumn);
};

$("source-copy").onclick = async () => {
    const source = state.selectedSource;
    const location = `${sourceData.originalName || source.url || source.displayUrl || sourceLabel(source)}:${sourceLine}:${sourceColumn + 1}`;
    try {
        await navigator.clipboard.writeText(location);
        setStatus(uiText("Location copied"));
    } catch {
        prompt(uiText("Copy location"), location);
    }
};

function exportDevToolsText(text, filename) {
    const link = document.createElement("a");
    link.href = URL.createObjectURL(new Blob([text], { type: "text/plain;charset=utf-8" }));
    link.download = filename;
    document.body.append(link);
    link.click();
    link.remove();
    setTimeout(() => URL.revokeObjectURL(link.href), 60000);
}

$("source-export").onclick = () => {
    const extension = sourceData.contentType === "text/html" ? "html" : "js";
    exportDevToolsText($("source-draft")?.value ?? sourceData.text ?? sourceText,
        `script-${state.selectedSource.documentId}-${state.selectedSource.scriptId}.${extension}`);
};


function breakpointKey(documentId, scriptId, line) {
    return `${documentId}:${scriptId}:${line}`;
}

function toggleBreakpoint(documentId, scriptId, line) {
    const key = breakpointKey(documentId, scriptId, line);
    if (state.breakpoints.has(key)) {
        state.breakpoints.delete(key);
        send("removeBreakpoint", { documentId, scriptId, line });
    } else {
        state.breakpoints.set(key, { documentId, scriptId, line });
        send("setBreakpoint", { documentId, scriptId, line });
    }
    if (state.selectedSource)
        send("loadSource", { documentId: state.selectedSource.documentId, scriptId: state.selectedSource.scriptId });
    renderBreakpointList();
}

function renderBreakpointList() {
    const container = $("breakpoint-list");
    container.replaceChildren();
    if (state.breakpoints.size === 0) {
        container.append(emptyNote(uiText("Click a line gutter to set a breakpoint.")));
        return;
    }
    for (const [key, bp] of state.breakpoints) {
        const entry = document.createElement("div");
        entry.className = "debug-entry";
        entry.textContent = `${sourceLabel(bp)}:${bp.line}`;
        entry.title = uiText("Click to remove");
        entry.addEventListener("click", () => toggleBreakpoint(bp.documentId, bp.scriptId, bp.line));
        container.append(entry);
    }
}

function renderCallStack() {
    const container = $("callstack-list");
    container.replaceChildren();
    if (!state.paused || state.paused.frames.length === 0) {
        container.append(emptyNote(uiText("Not paused")));
        return;
    }
    for (const frame of state.paused.frames) {
        const entry = document.createElement("div");
        entry.className = "debug-entry" + (frame.id === state.selectedFrameId ? " selected" : "");
        entry.textContent = `${frame.displayName || uiText('(anonymous)')}`;
        const dim = document.createElement("div");
        dim.className = "entry-dim";
        dim.textContent = `${frame.displayUrl || ""}:${frame.line}:${frame.column}`;
        entry.append(dim);
        entry.addEventListener("click", () => selectFrame(frame));
        container.append(entry);
    }
}

function selectFrame(frame) {
    state.selectedFrameId = frame.id;
    renderCallStack();
    send("retrieveEnvironments", { frameId: frame.id });
    if (state.selectedSource === null || state.selectedSource.documentId !== frame.documentId || state.selectedSource.scriptId !== frame.scriptId) {
        const source = state.sources.find(s => s.documentId === frame.documentId && s.scriptId === frame.scriptId);
        if (source)
            selectSource(source);
    }
}

function renderEnvironments(data) {
    const container = $("scope-list");
    container.replaceChildren();
    if (data.error) {
        container.append(emptyNote(data.error));
        return;
    }
    for (const environment of data.environments ?? []) {
        const header = document.createElement("div");
        header.className = "debug-entry";
        header.textContent = environment.functionName || environment.type;
        container.append(header);
        for (const binding of environment.bindings ?? []) {
            const entry = document.createElement("div");
            entry.className = "debug-entry";
            entry.style.paddingLeft = "14px";
            entry.textContent = `${binding.name}: ${formatValue(binding.value)}`;
            container.append(entry);
        }
    }
    if (container.childElementCount === 0)
        container.append(emptyNote(uiText("No scope bindings reported.")));
}

function handleDebuggerPaused(pause) {
    state.paused = pause;
    state.selectedFrameId = pause.frames.length > 0 ? pause.frames[0].id : null;
    $("debugger-state").textContent = uiText`Paused: ${pause.reason}${pause.reasonMessage ? ` \u2014 ${pause.reasonMessage}` : ""}`;
    renderCallStack();
    $("scope-list").replaceChildren(emptyNote(uiText("Loading scope\u2026")));
    if (state.selectedFrameId !== null)
        send("retrieveEnvironments", { frameId: state.selectedFrameId });
    if (pause.frames.length > 0) {
        const top = pause.frames[0];
        const source = state.sources.find(s => s.documentId === top.documentId && s.scriptId === top.scriptId);
        if (source)
            selectSource(source);
    }
}

function handleDebuggerResumed() {
    state.paused = null;
    state.selectedFrameId = null;
    $("debugger-state").textContent = state.debuggerAttached ? uiText("Debugger attached \u2014 running") : uiText("Debugger not attached");
    renderCallStack();
    $("scope-list").replaceChildren(emptyNote(uiText("Not paused")));
}

function renderWatchList() {
    const container = $("watch-list");
    container.replaceChildren();
    for (const expression of state.watchExpressions) {
        const entry = document.createElement("div");
        entry.className = "debug-entry";
        entry.textContent = `${expression.expr} = ${expression.result ?? "\u2026"}`;
        entry.title = uiText("Click to remove");
        entry.addEventListener("click", () => {
            state.watchExpressions = state.watchExpressions.filter(item => item !== expression);
            renderWatchList();
        });
        container.append(entry);
    }
    if (state.watchExpressions.length === 0)
        container.append(emptyNote(uiText("No watch expressions.")));
}

function evaluateWatch(expression) {
    const requestId = `watch-${state.nextWatchRequestId++}`;
    expression.requestId = requestId;
    if (state.paused && state.selectedFrameId !== null)
        send("evaluateInFrame", { requestId, frameId: state.selectedFrameId, script: expression.expr });
    else
        send("evaluate", { requestId, script: expression.expr });
}

// -- Application / storage ------------------------------------------------------

function loadApplicationPanel() {
    if (!state.manifestLoaded) {
        $("app-manifest").replaceChildren(emptyNote(uiText("Loading manifest\u2026")));
        send("loadManifest");
    }
    const supported = !!storageOrigin();
    if (!supported) {
        for (const endpoint of ["cookies", "indexeddb"])
            $("app-" + endpoint).replaceChildren(emptyNote(uiText("Unavailable for this page. Inspect an HTTP or HTTPS page.")));
    }
    // Refresh also invalidates loaded flags while a storage form is open.
    // Do not detach the form or invalidate the native cookie snapshot under it.
    if (supported && !state.cookiesLoaded && !storageViews.get("cookies")?.draft) {
        $("app-cookies").replaceChildren(emptyNote(uiText("Loading cookies\u2026")));
        send("loadCookies");
    }
    if (!state.storageLoaded.has("local") && !storageViews.get("local")?.draft) {
        $("app-local").replaceChildren(emptyNote(uiText("Loading local storage\u2026")));
        send("loadStorage", { endpoint: "local" });
    }
    if (!state.storageLoaded.has("session") && !storageViews.get("session")?.draft) {
        $("app-session").replaceChildren(emptyNote(uiText("Loading session storage\u2026")));
        send("loadStorage", { endpoint: "session" });
    }
    if (supported && !state.indexedDbLoaded) {
        $("app-indexeddb").replaceChildren(emptyNote(uiText("Loading IndexedDB\u2026")));
        send("loadIndexedDB");
    }
}

function kvRow(key, valueElement) {
    const row = document.createElement("div");
    row.className = "kv-row";
    row.append(Object.assign(document.createElement("span"), { className: "kv-key", textContent: key }));
    const value = typeof valueElement === "string" ? Object.assign(document.createElement("span"), { className: "kv-value", textContent: valueElement }) : valueElement;
    value.classList.add("kv-value");
    row.append(value);
    return row;
}

function renderManifest(manifestJson) {
    const container = $("app-manifest");
    state.manifestLoaded = true;
    container.replaceChildren();

    const refresh = storageButton("Refresh", () => {
        state.manifestLoaded = false;
        loadApplicationPanel();
    });
    container.append(refresh);
    let manifest;
    try {
        manifest = JSON.parse(manifestJson);
    } catch {
        container.append(emptyNote(uiText("The manifest is not valid JSON.")));
        return;
    }
    if (manifest === null) {
        container.append(emptyNote(uiText("No app manifest found on this page.")));
        return;
    }
    if (typeof manifest !== "object" || Array.isArray(manifest)) {
        container.append(emptyNote(uiText("Expected a manifest object.")));
        return;
    }
    if (typeof manifest.error === "string") {
        container.append(emptyNote(uiText`Manifest could not be loaded: ${manifest.error}`));
        return;
    }

    const identity = document.createElement("div");
    identity.className = "manifest-section";
    identity.append(Object.assign(document.createElement("h2"), { textContent: uiText("Identity") }));
    for (const key of ["name", "short_name", "description", "id", "scope"]) {
        if (typeof manifest[key] === "string")
            identity.append(kvRow(key, String(manifest[key])));
    }
    container.append(identity);

    const presentation = document.createElement("div");
    presentation.className = "manifest-section";
    presentation.append(Object.assign(document.createElement("h2"), { textContent: uiText("Presentation") }));
    for (const key of ["start_url", "display", "orientation", "dir", "lang"]) {
        if (typeof manifest[key] === "string")
            presentation.append(kvRow(key, String(manifest[key])));
    }
    for (const key of ["theme_color", "background_color"]) {
        if (typeof manifest[key] === "string") {
            const cell = document.createElement("span");
            const swatch = document.createElement("span");
            swatch.className = "manifest-swatch";
            swatch.style.backgroundColor = manifest[key];
            cell.append(swatch, document.createTextNode(String(manifest[key])));
            presentation.append(kvRow(key, cell));
        }
    }
    container.append(presentation);

    if (Array.isArray(manifest.icons) && manifest.icons.length > 0) {
        const icons = document.createElement("div");
        icons.className = "manifest-section";
        icons.append(Object.assign(document.createElement("h2"), { textContent: uiText("Icons") }));
        for (const icon of manifest.icons) {
            if (typeof icon?.src !== "string" || !icon.src)
                continue;
            const row = document.createElement("div");
            row.className = "kv-row";
            row.append(Object.assign(document.createElement("span"), {
                className: "kv-key",
                textContent: `${typeof icon.sizes === "string" ? icon.sizes : "?"} \u00b7 ${typeof icon.type === "string" ? icon.type : "?"}`,
            }));
            const cell = document.createElement("span");
            cell.className = "kv-value";
            const link = document.createElement("span");
            link.className = "manifest-link";
            link.textContent = icon.src;
            cell.append(link);
            if (typeof icon.purpose === "string")
                cell.append(document.createTextNode(uiText` \u00b7 purpose: ${icon.purpose}`));
            row.append(cell);
            icons.append(row);
        }
        if (icons.childElementCount > 1)
            container.append(icons);
    }

    const raw = document.createElement("details");
    const source = document.createElement("pre");
    source.textContent = JSON.stringify(manifest, null, 2);
    raw.append(Object.assign(document.createElement("summary"), { textContent: uiText("Manifest source") }), source);
    container.append(raw);
}

// Keep storage requests, filters and drafts local to the inspected document.
let nextStorageRequest = 0;
const storageRequests = new Map();
const storageViews = new Map();
function canLeaveStorage() {
    return !Array.from(storageViews.values()).some(view => view.draft)
        || confirm(uiText("Discard the storage draft?"));
}

function resetStorage() {
    storageRequests.clear();
    for (const view of storageViews.values())
        clearTimeout(view.timer);
    storageViews.clear();
}

function storageView(endpoint) {
    if (!storageViews.has(endpoint)) {
        const view = { endpoint, query: "", direction: 1, path: [], offset: 0, revision: 0 };
        storageViews.set(endpoint, view);
    }
    return storageViews.get(endpoint);
}

function storageOrigin() {
    try {
        const url = new URL(state.boundTab.url);
        if (url.protocol === "http:" || url.protocol === "https:")
            return url.origin;
    } catch {}
    return "";
}

function storageAction(view, action, data, callback) {
    const request = ++nextStorageRequest;
    storageRequests.set(request, callback);
    send("storageAction", { ...data, action, endpoint: view.endpoint, request, origin: storageOrigin() });
}

function storageResult(data) {
    const callback = storageRequests.get(data.request);
    storageRequests.delete(data.request);
    callback?.(data);
}

function reloadStorage(view) {
    clearTimeout(view.timer);
    if (view.endpoint === "indexeddb")
        loadDatabaseRows(view);
    else if (view.endpoint === "cookies")
        send("loadCookies");
    else
        send("loadStorage", { endpoint: view.endpoint });
}

function storageChanged({ endpoint }) {
    const view = storageViews.get(endpoint);
    if (!view)
        return;
    clearTimeout(view.timer);
    view.timer = setTimeout(() => {
        if (view.draft)
            view.notice.textContent = uiText("Data changed. Finish editing or cancel to refresh.");
        else
            reloadStorage(view);
    }, 150);
}

function storageButton(label, onClick) {
    const button = document.createElement("button");
    button.type = "button";
    button.className = "tool-button";
    button.textContent = uiText(label);
    button.addEventListener("click", onClick);
    return button;
}

function changeStorage(view, action, payload, button) {
    if (view.saving || !button.isConnected)
        return;
    view.saving = true;
    button.disabled = true;
    view.editor.inert = true;
    storageAction(view, action, payload, response => {
        view.saving = false;
        view.editor.inert = false;
        button.disabled = false;
        if (response.error || response.blocked) {
            view.notice.textContent = response.error || uiText("Database is open. Close its connections and retry.");
            return;
        }
        view.draft = false;
        reloadStorage(view);
    });
}

function editStorageRow(view, item) {
    if (view.saving || view.draft)
        return;
    const cookies = view.endpoint === "cookies";
    const form = document.createElement("form");
    form.className = "storage-editor";
    view.draft = true;
    const field = (title, tag, value, type) => {
        const label = document.createElement("label");
        label.textContent = uiText(title);
        const input = document.createElement(tag);
        input.autocomplete = "off";
        input.spellcheck = false;
        input.className = "pane-filter";
        if (type === "checkbox") {
            input.type = type;
            input.checked = value;
        } else {
            input.value = value;
        }
        label.append(input);
        form.append(label);
        return input;
    };
    const name = field("Name", "input", item?.name ?? "");
    name.readOnly = !!item;
    const value = field("Value", "textarea", item?.value ?? "");
    const path = cookies && field("Path", "input", item?.path ?? "/");
    if (cookies)
        path.readOnly = !!item;
    const secure = cookies && field("Secure", "input", item?.secure ?? storageOrigin().startsWith("https:"), "checkbox");
    const httpOnly = cookies && field("HttpOnly", "input", item?.httpOnly ?? false, "checkbox");
    const save = storageButton("Save", () => {
        const changes = { ...item, name: item?.name ?? name.value, original: item?.value, value: value.value };
        if (cookies)
            Object.assign(changes, { path: item?.path ?? path.value, secure: secure.checked, httpOnly: httpOnly.checked });
        changeStorage(view, item ? "edit" : "create", changes, save);
    });
    const cancel = storageButton("Cancel", () => {
        view.draft = false;
        reloadStorage(view);
    });
    form.addEventListener("submit", event => { event.preventDefault(); save.click(); });
    form.addEventListener("keydown", event => {
        if (event.isComposing)
            return;
        if (event.key === "Escape") {
            event.preventDefault();
            cancel.click();
        } else if (event.key === "Enter" && (event.ctrlKey || event.metaKey || event.target === name || event.target === path)) {
            event.preventDefault();
            save.click();
        }
    });
    const hint = document.createElement("span");
    hint.textContent = cookies && !item ? uiText("New host-only session cookie") : uiText("Saves directly to browser storage");
    form.append(hint, save, cancel);
    view.editor.replaceChildren(form);
    view.grid.inert = view.tools.inert = true;
    (item ? value : name).focus();
}

function storageText(value) {
    return typeof value === "string" ? value : JSON.stringify(value) ?? "";
}

function storageTable(view, columns, rows, extra) {
    const container = $("app-" + view.endpoint);
    if (view.draft) {
        view.notice.textContent = uiText("Data changed. Finish editing or cancel to refresh.");
        return;
    }
    const scrollTop = view.grid?.scrollTop ?? 0;
    const tools = view.tools = document.createElement("div");
    tools.className = "storage-tools";
    const search = document.createElement("input");
    search.type = "search";
    search.placeholder = view.endpoint === "indexeddb" ? uiText("Filter this page") : uiText("Filter rows");
    search.setAttribute("aria-label", search.placeholder);
    search.className = "pane-filter";
    search.value = view.query;
    search.addEventListener("input", () => { view.query = search.value; draw(); });
    const count = document.createElement("span");
    const notice = view.notice = document.createElement("div");
    notice.className = "storage-notice";
    notice.setAttribute("role", "status");
    const grid = view.grid = document.createElement("div");
    grid.className = "storage-grid";
    const editor = view.editor = document.createElement("div");
    const preview = document.createElement("div");
    preview.className = "storage-preview";
    const editable = view.endpoint !== "indexeddb" && !!storageOrigin();
    tools.append(search, count, storageButton("Refresh", () => reloadStorage(view)));
    if (editable) {
        tools.append(storageButton("New", () => editStorageRow(view)));
        if (rows.length && view.endpoint !== "cookies") {
            const clear = storageButton("Clear all", () => {
                if (confirm(uiText`Clear all ${rows.length} entries for ${storageOrigin()}?`))
                    changeStorage(view, "clear", { count: rows.length }, clear);
            });
            tools.append(clear);
        }
    }
    if (extra)
        extra(tools);
    function inspect(item, tr) {
        grid.querySelector(".selected")?.classList.remove("selected");
        tr.classList.add("selected");
        const value = document.createElement("textarea");
        value.readOnly = true;
        value.value = storageText(item.value ?? item);
        value.setAttribute("aria-label", uiText("Value"));
        preview.replaceChildren(value, storageButton("Copy", async () => {
            try {
                await navigator.clipboard.writeText(value.value);
                notice.textContent = uiText("Copied");
            } catch {
                value.focus();
                value.select();
                notice.textContent = uiText("Press Ctrl+C or Command+C to copy");
            }
        }));
    }
    function draw() {
        const table = document.createElement("table");
        table.className = "data-table";
        const header = table.createTHead().insertRow();
        header.append(document.createElement("th"));
        for (const [key, title] of columns) {
            const th = document.createElement("th");
            const sort = storageButton(title, () => {
                view.direction = view.sort === key ? -view.direction : 1;
                view.sort = key;
                draw();
            });
            if (key === view.sort) {
                sort.textContent += view.direction > 0 ? " ↑" : " ↓";
                th.setAttribute("aria-sort", view.direction > 0 ? "ascending" : "descending");
            }
            th.append(sort);
            header.append(th);
        }
        const body = table.createTBody();
        const query = view.query.toLowerCase();
        const filtered = rows.filter(item => !query || columns.some(([key]) => storageText(item[key]).toLowerCase().includes(query)));
        if (view.sort)
            filtered.sort((a, b) => {
                const left = a[view.sort], right = b[view.sort];
                return view.direction * (typeof left === "number" && typeof right === "number" ? left - right : storageText(left).localeCompare(storageText(right)));
            });
        count.textContent = query ? `${filtered.length} / ${rows.length}` : String(rows.length);
        for (const item of filtered) {
            const tr = body.insertRow();
            tr.tabIndex = 0;
            tr.addEventListener("click", event => {
                if (!event.target.closest("button"))
                    inspect(item, tr);
            });
            tr.addEventListener("keydown", event => {
                if (event.target !== tr)
                    return;
                if (event.key === "Enter")
                    inspect(item, tr);
                if (editable && event.key === "F2")
                    editStorageRow(view, item);
                if (event.key === "ArrowUp" || event.key === "ArrowDown") {
                    event.preventDefault();
                    const adjacent = event.key === "ArrowUp" ? tr.previousElementSibling : tr.nextElementSibling;
                    adjacent?.focus();
                    adjacent?.click();
                }
            });
            const actions = tr.insertCell();
            if (editable) {
                tr.addEventListener("dblclick", event => {
                    if (!event.target.closest("button"))
                        editStorageRow(view, item);
                });
                const remove = storageButton("Delete", () => {
                    const label = view.endpoint === "cookies" ? `${item.name} (${item.domain}${item.path})` : item.name;
                    if (confirm(uiText`Delete ${label} from ${storageOrigin()}?`))
                        changeStorage(view, "delete", { ...item, original: item.value }, remove);
                });
                tr.addEventListener("keydown", event => {
                    if (event.target === tr && event.key === "Delete" && !event.repeat)
                        remove.click();
                });
                actions.append(storageButton("Edit", () => editStorageRow(view, item)), remove);
            } else if (view.endpoint === "indexeddb") {
                databaseActions(view, item, actions);
            }
            for (const [key] of columns)
                tr.insertCell().textContent = storageText(item[key]);
        }
        grid.replaceChildren(table);
        if (!filtered.length)
            grid.append(emptyNote(uiText("No matching entries")));
        preview.replaceChildren();
    }
    const hadFocus = container.contains(document.activeElement) && document.activeElement.type === "search";
    const origin = document.createElement("div");
    origin.className = "storage-origin";
    origin.textContent = storageOrigin() || uiText("Read-only · Editing requires an HTTP or HTTPS page.");
    if (view.endpoint === "cookies")
        origin.append(" · ", uiText("First-party cookies"));
    container.replaceChildren(origin, tools, notice, editor, grid, preview);
    draw();
    if (scrollTop)
        grid.scrollTop = scrollTop;
    if (hadFocus)
        search.focus();
}

function renderCookies(data) {
    state.cookiesLoaded = true;
    if (data.error)
        return $("app-cookies").replaceChildren(emptyNote(data.error), storageButton("Refresh", () => send("loadCookies")));
    for (const cookie of data.cookies ?? []) {
        if (!cookie.persistent)
            cookie.expires = uiText("Session");
    }
    storageTable(storageView("cookies"), [["name","Name"], ["value","Value"], ["domain","Domain"], ["path","Path"],
        ["expires","Expires / Max-Age"], ["size","Size"], ["httpOnly","HttpOnly"], ["secure","Secure"], ["sameSite","SameSite"], ["hostOnly","Host only"]], data.cookies ?? []);
}

function renderStorageItems(data) {
    state.storageLoaded.add(data.endpoint);
    if (data.error) {
        const view = storageView(data.endpoint);
        if (view.draft)
            view.notice.textContent = data.error;
        else
            $("app-" + data.endpoint).replaceChildren(emptyNote(data.error), storageButton("Refresh", () => reloadStorage(view)));
        return;
    }
    storageTable(storageView(data.endpoint), [["name","Name"], ["value","Value"]], data.items ?? []);
}

function databaseActions(view, item, cell) {
    const depth = view.path.length;
    if (depth < 2) {
        const open = () => loadDatabaseRows(view, [...view.path, depth ? item.objectStore : item.uniqueKey], 0);
        cell.append(storageButton("Open", open));
        cell.parentElement.addEventListener("dblclick", event => {
            if (!event.target.closest("button"))
                open();
        });
    }
    if (depth === 1)
        return;
    const remove = storageButton("Delete", () => {
        const label = depth ? `${view.path.join(" / ")} / ${storageText(item.name)}` : uiText`database ${item.db} (${item.objectStores} stores)`;
        if (confirm(uiText`Delete ${label} from ${storageOrigin()}?`))
            changeStorage(view, depth ? "deleteRecord" : "deleteDatabase", {
                path: depth ? JSON.stringify([...view.path, item.name]) : item.uniqueKey,
            }, remove);
    });
    cell.append(remove);
}

function loadDatabaseRows(view, path = view.path, offset = view.offset) {
    const revision = ++view.revision;
    storageAction(view, "list", { path: path.length ? JSON.stringify(path) : "", offset }, result => {
        if (revision !== view.revision)
            return;
        if (result.error)
            return $("app-indexeddb").replaceChildren(emptyNote(result.error), storageButton("Refresh", () => loadDatabaseRows(view, [], 0)));
        if (offset && !result.data.length)
            return loadDatabaseRows(view, path, 0);
        if (view.grid && (path !== view.path || offset !== view.offset))
            view.grid.scrollTop = 0;
        if (path !== view.path) {
            view.query = "";
            view.sort = null;
        }
        view.path = path;
        view.offset = offset;
        const columns = [
            [["db","Database"], ["version","Version"], ["objectStores","Object stores"]],
            [["objectStore","Object store"], ["keyPath","Key path"], ["autoIncrement","Auto increment"], ["indexes","Indexes"]],
            [["name","Key"], ["value","Value"]],
        ];
        storageTable(view, columns[path.length], result.data, tools => {
            if (path.length)
                tools.prepend(storageButton("Back", () => loadDatabaseRows(view, path.slice(0, -1), 0)), path.join(" / "));
            if (offset)
                tools.append(storageButton("Previous", () => loadDatabaseRows(view, path, offset - 50)));
            if (result.total > 50)
                tools.append(`${offset+1}–${offset + result.data.length} / ${result.total}`);
            if (offset + 50 < result.total)
                tools.append(storageButton("Next", () => loadDatabaseRows(view, path, offset + 50)));
            if (path.length === 2 && result.total) {
                const clear = storageButton("Clear store", () => {
                    if (confirm(uiText`Clear ${result.total} records in ${path.join(" / ")} for ${storageOrigin()}?`))
                        changeStorage(view, "clearStore", { path: JSON.stringify(path) }, clear);
                });
                tools.append(clear);
            }
        });
    });
}

function renderIndexedDb(data) {
    state.indexedDbLoaded = true;
    if (data.error || !storageOrigin())
        return $("app-indexeddb").replaceChildren(emptyNote(data.error || uiText("IndexedDB requires an HTTP or HTTPS page.")));
    loadDatabaseRows(storageView("indexeddb"));
}


function loadStyleSheetsPanel() {
    if (state.styleSheets.length === 0)
        send("loadStyleSheets");
}

function sheetLabel(identifier) {
    if (identifier.url) {
        try {
            const parts = identifier.url.split("/");
            return decodeURIComponent(parts[parts.length - 1] || identifier.url);
        } catch {
            return identifier.url;
        }
    }
    return `<${identifier.type.replace(/-/g, " ")}>`;
}

function renderStyleSheets(data) {
    const container = $("sheet-list");
    container.replaceChildren();
    if (data.error) {
        container.append(emptyNote(data.error));
        return;
    }
    state.styleSheets = data.styleSheets ?? [];
    const filter = $("sheet-filter").value.trim().toLowerCase();
    for (const [index, identifier] of state.styleSheets.entries()) {
        const label = sheetLabel(identifier);
        if (filter && !label.toLowerCase().includes(filter))
            continue;
        const row = document.createElement("div");
        row.className = "sheet-row";
        row.tabIndex = 0;
        row.setAttribute("role", "button");
        row.onkeydown = event => { if (event.key === "Enter") row.click(); };
        if (state.selectedSheet && state.selectedSheet.index === index)
            row.classList.add("selected");
        row.append(Object.assign(document.createElement("div"), { className: "sheet-name", textContent: label }));
        row.append(Object.assign(document.createElement("div"), {
            className: "sheet-count",
            textContent: uiText`${identifier.ruleCount} rules`,
        }));
        row.addEventListener("click", () => selectSheet(index, identifier));
        container.append(row);
    }
    if (container.childElementCount === 0)
        container.append(emptyNote(uiText("No style sheets reported.")));
    if (pendingSheetLink) {
        const target = pendingSheetLink;
        pendingSheetLink = null;
        const index = state.styleSheets.findIndex(sheet => sheet.domElementUniqueId === target.ruleId.domElementUniqueId);
        if (index >= 0) selectSheet(index, state.styleSheets[index], target.line);
    }
}

// Requests are scoped to the bound document by the bridge. Native code
// compares the original sheet and live CSSOM before applying any change.
const sheetRequests = new Map();
let nextSheetRequest = 0;
let sheetView = null;
let sheetUndo = null;
let pendingSheetLink = null;

function resetStyleEditing() {
    matchedLonghands.clear();
    sheetRequests.clear();
    sheetView = sheetUndo = pendingSheetLink = null;
}

function hasSheetDraft() {
    const editor = $("css-draft");
    return editor && editor.value !== editor.defaultValue.replace(/\r\n?/g, "\n");
}

function requestSheet(identifier, edit, done) {
    const requestId = ++nextSheetRequest;
    sheetRequests.set(requestId, done);
    send("editStyleSheet", { requestId, domElementUniqueId: identifier.domElementUniqueId, ...edit });
}

function handleSheetEdit(data) {
    const done = sheetRequests.get(data.requestId);
    sheetRequests.delete(data.requestId);
    if (done)
        done(data);
    if (data.error)
        setStatus(data.error, true);
}

function cssButton(label, action, title = label) {
    const button = document.createElement("button");
    button.type = "button";
    button.className = "css-action";
    button.textContent = label;
    button.title = title;
    button.setAttribute("aria-label", title);
    button.onclick = event => {
        event.stopPropagation();
        action();
    };
    return button;
}

function writeSheet(identifier, before, changes, done) {
    requestSheet(identifier, {
        token: before.token,
        expected: before.source,
        wasDisabled: before.disabled,
        ...changes,
    }, data => {
        if (data.error) {
            done?.(data);
            return;
        }
        sheetUndo = { identifier, before, after: data };
        if (sheetView?.token === before.token && !hasSheetDraft())
            showSheet(identifier, data);
        if (state.selectedNodeId !== null)
            send("inspectNode", { nodeId: state.selectedNodeId });
        send("loadStyleSheets");
        setStatus(uiText("Sheet updated in the inspected page"));
        done?.(data);
    });
}

function undoSheetEdit() {
    if (!sheetUndo || hasSheetDraft()) {
        setStatus(uiText("Apply or discard your CSS draft first."), true);
        return;
    }
    const { identifier, before, after } = sheetUndo;
    const changes = before.source === after.source ? { disabled: before.disabled } : { source: before.source };
    writeSheet(identifier, after, changes);
}

// Split only top-level declarations. Never reconstruct the rest of a
// stylesheet from normalized CSSOM values, which would lose duplicates.
function declarationRanges(text, disabled) {
    const ranges = [];
    let start = 0, depth = 0, quote = "";
    for (let i = 0; i <= text.length; i++) {
        const c = text[i];
        if (c === "\\") {
            i++;
            continue;
        }
        if (quote) {
            if (quote === c) quote = "";
        } else if (c === "/" && text[i+1] === "*") {
            const end = text.indexOf("*/", i + 2);
            if (end < 0) break;
            if (!text.slice(start, i).trim()) {
                const marker = "/* gribble-disabled: ";
                if (disabled && text.startsWith(marker, i))
                    disabled.push({ from: i, to: end + 2, text: text.slice(i + marker.length, end) });
                start = end + 2;
            }
            i = end + 1;
        } else if (c === "'" || c === '"') {
            quote = c;
        } else if (c === "(" || c === "[") {
            depth++;
        } else if (c === ")" || c === "]") {
            depth--;
        } else if (depth === 0 && (c === "{" || c === "}")) {
            break;
        } else if (depth === 0 && (c === ";" || i === text.length)) {
            const piece = text.slice(start, i);
            const colon = piece.indexOf(":");
            if (colon > 0)
                ranges.push({ name: piece.slice(0, colon).trim(), from: start + piece.length - piece.trimStart().length, to: i + (c === ";" ? 1 : 0) });
            start = i + 1;
        }
    }
    return ranges;
}

function editRuleRange(rule, from, to, text, done) {
    if (hasSheetDraft()) {
        setStatus(uiText("Apply or discard your CSS draft first."), true);
        return;
    }
    const nodeId = state.selectedNodeId;
    requestSheet(rule.ruleId, { ruleToken: rule.ruleToken }, before => {
        if (before.error || nodeId !== state.selectedNodeId)
            return;
        const source = before.source;
        if (source.slice(rule.blockStart, rule.blockStart + rule.authoredText.length) !== rule.authoredText) {
            setStatus(uiText("Rule changed. Refresh before editing."), true);
            return;
        }
        const updated = source.slice(0, from) + text + source.slice(to);
        writeSheet(rule.ruleId, before, { source: updated, ruleToken: rule.ruleToken }, done);
    });
}

function cssInput(value, label) {
    const input = document.createElement("input");
    input.type = "text";
    input.className = "css-input";
    input.value = value;
    input.spellcheck = false;
    input.placeholder = label;
    input.setAttribute("aria-label", label);
    return input;
}

function stepCSSNumber(input, delta) {
    const text = input.value;
    // Keep identifiers, hashes, URLs, quoted strings and comments intact.
    const tokens = /\/\*[\s\S]*?\*\/|"(?:\\.|[^"\\])*"|'(?:\\.|[^'\\])*'|url\([^)]*\)|#[\w-]+|--?[a-z_][\w-]*|[a-z_][\w-]*|([+-]?(?:\d*\.\d+|\d+)(?:e[+-]?\d+)?)(?:[a-z]+|%)?/gi;
    for (const token of text.matchAll(tokens)) {
        if (!token[1] || token.index > input.selectionEnd || token.index + token[0].length < input.selectionStart)
            continue;
        const next = String(Math.round((Number(token[1]) + delta) * 1000) / 1000);
        input.value = text.slice(0, token.index) + next + text.slice(token.index + token[1].length);
        input.setSelectionRange(token.index, token.index + next.length);
        input.dispatchEvent(new Event("input", { bubbles: true }));
        return true;
    }
    return false;
}

function editRuleField(line, rule, declaration, range, focusName) {
    const previous = Array.from(line.childNodes);
    const name = cssInput(declaration?.name || "", uiText("Property"));
    const value = cssInput((declaration?.value ?? "") + (declaration?.priority ? " !important" : ""), uiText("Value"));
    const variables = [...matchedLonghands.keys()].filter(key => key.startsWith("--"));
    const keys = new Set([...state.computedStyles.map(([key]) => key), ...variables]);
    // Computed styles normally contain only longhands.
    for (const row of $("style-rules").querySelectorAll("[data-property]"))
        keys.add(row.dataset.property);
    const completions = document.createElement("div");
    completions.className = "css-suggestions";
    const suggest = input => {
        completions.replaceChildren();
        const query = input.value.trim();
        if (!query || (input === name && keys.has(query))) return;
        const choices = input === name ? keys : variables.map(key => "var(" + key + ")");
        for (const key of choices) {
            if (key === query || !key.toLowerCase().startsWith(query.toLowerCase())) continue;
            const option = cssButton(key, () => {
                input.value = key;
                completions.replaceChildren();
                input.focus();
            });
            option.onmousedown = event => event.preventDefault();
            completions.append(option);
            if (completions.childElementCount === 5) break;
        }
    };
    name.oninput = () => suggest(name);
    value.oninput = () => suggest(value);
    name.onblur = value.onblur = () => completions.replaceChildren();
    const cancel = () => {
        line.replaceChildren(...previous);
        line.focus();
    };
    const commit = () => {
        const key = name.value.trim();
        const raw = value.value.trim().replace(/;$/, "").trim();
        const important = /!\s*important$/i.test(raw);
        const check = document.createElement("span").style;
        check.setProperty(key, raw.replace(/!\s*important$/i, "").trim(), important ? "important" : "");
        if (!check.length && (raw || !range)) {
            setStatus(uiText("Invalid declaration. Enter a property and value."), true);
            return;
        }
        const text = raw ? key + ": " + raw + ";" : "";
        const end = rule.authoredText.length;
        const replacement = range ? text : (rule.authoredText.trim() && !rule.authoredText.trim().endsWith(";") ? "; " : " ") + text;
        editRuleRange(rule, rule.blockStart + (range?.from ?? end), rule.blockStart + (range?.to ?? end), replacement,
            result => { if (!result.error) cancel(); });
    };
    const editor = document.createElement("div");
    editor.className = "css-fields";
    editor.append(name, value, cssButton("✓", commit, uiText("Apply")), cssButton("×", cancel, uiText("Cancel")));
    if (declaration && maybeColorSwatch(declaration.value)) {
        const picker = document.createElement("input");
        picker.type = "color";
        picker.setAttribute("aria-label", uiText("Preview color"));
        const color = document.createElement("canvas").getContext("2d");
        if (color) color.fillStyle = declaration.value;
        if (/^#[0-9a-f]{6}$/i.test(color?.fillStyle))
            picker.value = color.fillStyle;
        value.addEventListener("input", () => {
            // Keep the typed value, including its original units and priority.
            const text = value.value.replace(/!\s*important$/i, "").trim();
            value.style.borderColor = "";
            if (!color || !CSS.supports("color", text)) return;
            value.style.borderColor = text;
            color.fillStyle = text;
            if (/^#[0-9a-f]{6}$/i.test(color.fillStyle))
                picker.value = color.fillStyle;
        });
        picker.oninput = () => {
            value.value = picker.value + (/!\s*important$/i.test(value.value) ? " !important" : "");
            value.style.borderColor = picker.value;
        };
        editor.prepend(picker);
    }
    editor.append(completions);
    editor.onclick = event => event.stopPropagation();
    editor.onkeydown = event => {
        event.stopPropagation();
        if (event.isComposing) return;
        if (event.key === "Escape") cancel();
        else if (event.target !== value && event.target !== name) return;
        else if (completions.firstElementChild && ["ArrowUp", "ArrowDown"].includes(event.key)) {
            if (event.key === "ArrowUp")
                completions.prepend(completions.lastElementChild);
            else
                completions.append(completions.firstElementChild);
        } else if (event.key === "Tab" && !event.shiftKey && completions.firstElementChild) {
            completions.firstElementChild.click();
            if (event.target === name) {
                value.focus();
                value.select();
            }
        } else if (event.key === ":" && event.target === name) {
            value.focus();
            value.select();
        } else if (event.key === "Enter") commit();
        else if (event.target === value && ["ArrowUp", "ArrowDown"].includes(event.key)) {
            const delta = (event.key === "ArrowUp" ? 1 : -1) * (event.shiftKey ? 10 : event.altKey ? .1 : 1);
            if (!stepCSSNumber(value, delta)) return;
        } else return;
        event.preventDefault();
    };
    line.replaceChildren(editor);
    const initial = focusName ? name : value;
    initial.focus();
    initial.select();
}

function openStyleRule(rule) {
    pendingSheetLink = rule;
    $("sheet-filter").value = "";
    document.querySelector('[data-panel="styles"]').click();
    if (state.styleSheets.length)
        renderStyleSheets({ styleSheets: state.styleSheets });
}

function installRuleTools(rule, block) {
    if (!rule.ruleToken || !rule.ruleId?.domElementUniqueId)
        return;
    const header = block.querySelector(".rule-selector");
    const location = cssButton(sheetLabel(rule.ruleId) + ":" + rule.line, () => openStyleRule(rule), uiText("Open in Styles"));
    const changeSelector = () => {
        const editor = cssInput(header.textContent, uiText("Selector"));
        const previous = header.textContent;
        header.replaceChildren(editor);
        editor.focus();
        editor.select();
        editor.onkeydown = event => {
            if (event.key === "Escape") header.textContent = previous;
            if (event.key !== "Enter" || event.isComposing) return;
            const selector = editor.value.trim();
            if (!selector || /[{}]/.test(selector)) return;
            editRuleRange(rule, rule.selectorStart, rule.blockStart - 1, selector + " ");
        };
    };
    const controls = document.createElement("div");
    controls.className = "css-links";
    controls.append(location, cssButton(uiText("Selector"), changeSelector));
    const add = cssButton("+", () => editRuleField(controls, rule, null, null, true), uiText("Add declaration"));
    controls.append(add);
    header.after(controls);
    const disabled = [];
    const ranges = declarationRanges(rule.authoredText, disabled);
    for (const item of disabled) {
        const row = document.createElement("label");
        row.className = "rule-declaration css-disabled";
        const toggle = document.createElement("input");
        toggle.type = "checkbox";
        toggle.setAttribute("aria-label", uiText("Enable declaration"));
        toggle.onclick = event => {
            event.preventDefault();
            editRuleRange(rule, rule.blockStart + item.from, rule.blockStart + item.to, item.text);
        };
        row.append(toggle, item.text);
        block.append(row);
    }
    const rows = block.querySelectorAll(".rule-declaration");
    for (const [index, declaration] of (rule.declarations ?? []).entries()) {
        const range = ranges[index];
        const line = rows[index];
        if (!range || !line || range.name.toLowerCase() !== declaration.name.toLowerCase())
            continue;
        const local = cssButton("↳", () => editDeclaration(line, declaration, false), uiText("Override on this element"));
        const toggle = document.createElement("input");
        toggle.type = "checkbox";
        toggle.checked = true;
        toggle.title = uiText("Disable declaration");
        toggle.setAttribute("aria-label", toggle.title);
        toggle.onclick = event => {
            event.stopPropagation();
            event.preventDefault();
            const old = rule.authoredText.slice(range.from, range.to);
            if (!old.includes("*/"))
                editRuleRange(rule, rule.blockStart + range.from, rule.blockStart + range.to, "/* gribble-disabled: " + old + "*/");
            else
                setStatus(uiText("Edit this declaration in Styles to preserve its comments."), true);
        };
        line.prepend(toggle);
        line.append(local);
        const open = event => {
            event.stopPropagation();
            editRuleField(line, rule, declaration, range, event.target.classList.contains("decl-name"));
        };
        for (const part of line.querySelectorAll(".decl-name, .decl-value, .style-swatch, .decl-priority"))
            part.onclick = open;
        line.title = uiText("Edit the shared rule or use the arrow to override this element");
        line.onkeydown = event => {
            if (event.target === line && event.key === "F2")
                open(event);
        };
    }
}

function showSheet(identifier, data, lineNumber = 1) {
    sheetView = data;
    renderSheetSource({ identifier, source: data.source });
    const body = $("sheet-source-body");
    const toolbar = document.createElement("div");
    toolbar.className = "css-toolbar";
    const edit = cssButton(uiText("Edit"), () => {
        const draft = document.createElement("textarea");
        draft.id = "css-draft";
        draft.defaultValue = data.source;
        draft.spellcheck = false;
        draft.wrap = "off";
        draft.setAttribute("aria-label", uiText("Edit author stylesheet"));
        const gutter = document.createElement("pre");
        const pane = document.createElement("div");
        pane.className = "css-draft-pane";
        pane.append(gutter, draft);
        const apply = cssButton(uiText("Apply"), () => {
            apply.disabled = true;
            draft.readOnly = true;
            writeSheet(identifier, data, { source: draft.value }, result => {
                if (!draft.isConnected) return;
                apply.disabled = false;
                draft.readOnly = false;
                if (result.error) {
                    draft.focus();
                    return;
                }
                showSheet(identifier, result, draft.value.slice(0, draft.selectionStart).split("\n").length);
            });
        });
        const revert = cssButton(uiText("Discard"), () => showSheet(identifier, data, lineNumber));
        const update = () => {
            gutter.textContent = draft.value.split("\n").map((_, index) => index + 1).join("\n");
            gutter.scrollTop = draft.scrollTop;
            apply.disabled = !hasSheetDraft();
            $("sheet-source-title").textContent = (apply.disabled ? "" : "● ") + sheetLabel(identifier);
        };
        draft.oninput = update;
        draft.onscroll = () => { gutter.scrollTop = draft.scrollTop; };
        draft.onkeydown = event => {
            if ((event.ctrlKey || event.metaKey) && event.key.toLowerCase() === "f") {
                event.preventDefault();
                event.stopPropagation();
                find.focus();
                find.select();
            } else if ((event.ctrlKey || event.metaKey) && event.key.toLowerCase() === "s") {
                event.preventDefault();
                event.stopPropagation();
                apply.click();
            } else if (event.key === "Escape" && (!hasSheetDraft() || confirm(uiText("Discard the CSS draft?")))) {
                revert.click();
            }
        };
        toolbar.replaceChildren(apply, revert, save, find);
        body.replaceChildren(toolbar, pane);
        const offset = draft.value.split("\n").slice(0, lineNumber - 1).reduce((sum, line) => sum + line.length + 1, 0);
        draft.setSelectionRange(offset, offset);
        update();
        draft.focus();
        draft.scrollTop = Math.max(0, lineNumber - 4) * 18;
    });
    const toggle = cssButton(data.disabled ? uiText("Enable") : uiText("Disable"), () =>
        writeSheet(identifier, data, { disabled: !data.disabled }));
    const save = cssButton(uiText("Export"), () => exportDevToolsText($("css-draft")?.value ?? data.source, "stylesheet.css"));
    const find = cssInput("", uiText("Find in sheet"));
    let cursor = 0;
    find.oninput = () => { cursor = 0; };
    find.onkeydown = event => {
        if (event.key === "Escape") {
            $("css-draft")?.focus();
            return;
        }
        if (event.key !== "Enter" || !find.value) return;
        const draft = $("css-draft");
        const haystack = (draft?.value ?? data.source).toLowerCase();
        const needle = find.value.toLowerCase();
        let index;
        if (event.shiftKey) {
            const previous = cursor - needle.length - 1;
            index = previous < 0 ? -1 : haystack.lastIndexOf(needle, previous);
            if (index < 0) index = haystack.lastIndexOf(needle);
        } else {
            index = haystack.indexOf(needle, cursor);
            if (index < 0) index = haystack.indexOf(needle);
        }
        if (index < 0) {
            setStatus(uiText("No matches"));
            return;
        }
        cursor = index + needle.length;
        lineNumber = haystack.slice(0, index).split("\n").length;
        if (draft) {
            draft.setSelectionRange(index, cursor);
            draft.scrollTop = Math.max(0, lineNumber - 4) * 18;
            draft.focus();
        } else focusLine();
    };
    function focusLine() {
        body.querySelector(".css-jump")?.classList.remove("css-jump");
        const target = body.querySelectorAll(".source-line")[lineNumber - 1];
        target?.classList.add("css-jump");
        target?.scrollIntoView({ block: "center" });
    }
    $("sheet-source-title").textContent = sheetLabel(identifier);
    toolbar.append(edit, toggle, save, find);
    if (sheetUndo?.after.token === data.token)
        toolbar.append(cssButton(uiText("Undo"), undoSheetEdit));
    body.prepend(toolbar);
    if (lineNumber > 1) focusLine();
}

function selectSheet(index, identifier, lineNumber = 1) {
    if (hasSheetDraft() && !confirm(uiText("Discard the CSS draft?")))
        return;
    const choice = { index, identifier };
    state.selectedSheet = choice;
    sheetView = null;
    renderStyleSheets({ styleSheets: state.styleSheets });
    $("sheet-source-title").textContent = sheetLabel(identifier);
    $("sheet-source-body").replaceChildren(emptyNote(uiText("Loading source…")));
    $("at-rules-list").replaceChildren();
    if (identifier.domElementUniqueId) {
        requestSheet(identifier, {}, result => {
            if (choice !== state.selectedSheet)
                return;
            if (!result.error) {
                showSheet(identifier, result, lineNumber);
                return;
            }
            $("sheet-source-title").textContent += " · " + uiText("Read-only");
            send("loadStyleSheetSource", identifier);
        });
    } else {
        $("sheet-source-title").textContent += " · " + uiText("Read-only");
        send("loadStyleSheetSource", identifier);
    }
}

function enableBoxEdit(element, property, initial) {
    element.tabIndex = 0;
    element.classList.add("css-box-value");
    element.title = uiText`Set inline ${property}`;
    const edit = () => {
        const original = selectedElementStyle();
        if (original === null) return;
        const value = prompt(element.title, initial + "px");
        if (value == null) return;
        const check = document.createElement("div").style;
        check.setProperty(property, value);
        if (!check.length) {
            setStatus(uiText("Invalid CSS value. Include the unit."), true);
            return;
        }
        send("editAttribute", { nodeId: state.selectedNodeId, name: "style", value: original + "; " + property + ": " + value + ";" });
    };
    element.onclick = edit;
    element.onkeydown = event => { if (event.key === "Enter") edit(); };
}

function renderSheetSource(data) {
    const selected = state.selectedSheet?.identifier;
    if (!selected || selected.domElementUniqueId !== data.identifier?.domElementUniqueId ||
        selected.type !== data.identifier?.type || selected.url !== data.identifier?.url)
        return;
    const body = $("sheet-source-body");
    body.replaceChildren();
    if (data.error) {
        body.append(emptyNote(data.error));
        return;
    }
    const text = data.source ?? "";
    const lines = text.split("\n");
    const highlightState = { blockComment: false };
    for (const [index, line] of lines.entries()) {
        const row = document.createElement("div");
        row.className = "source-line";
        row.append(Object.assign(document.createElement("span"), { className: "line-gutter", textContent: String(index + 1) }));
        const lineText = document.createElement("span");
        lineText.className = "line-text";
        appendHighlightedLine(lineText, line, "css", highlightState);
        if (line.length === 0)
            lineText.append(document.createTextNode(" "));
        row.append(lineText);
        body.append(row);
    }

    // Scan past strings and comments. Minified sheets often contain many
    // rules on the same line, so retain the column for editor navigation.
    const atRules = $("at-rules-list");
    atRules.replaceChildren();
    const tokens = /\/\*[\s\S]*?\*\/|"(?:\\[\s\S]|[^"\\])*"|'(?:\\[\s\S]|[^'\\])*'|\\[\s\S]|@[a-z-]+/gi;
    let found = 0;
    let index = 0;
    let lineStart = 0;
    for (const token of text.matchAll(tokens)) {
        if (!token[0].startsWith("@"))
            continue;
        while (lineStart + lines[index].length < token.index)
            lineStart += lines[index++].length + 1;
        const line = index;
        const column = token.index - lineStart;
        const label = lines[line].slice(column, column + 48).split(/[;{]/, 1)[0].trim();
        const entry = document.createElement("button");
        entry.className = "at-rule-entry";
        entry.textContent = label + " · " + (line + 1);
        entry.addEventListener("click", () => {
            const draft = $("css-draft");
            if (draft) {
                const start = draft.value.split("\n").slice(0, line).reduce((n, part) => n + part.length + 1, 0) + column;
                draft.focus();
                draft.setSelectionRange(start, start + token[0].length);
                draft.scrollTop = Math.max(0, line - 3) * 18;
            } else {
                body.querySelectorAll(".source-line")[line]?.scrollIntoView({ block: "center" });
            }
        });
        atRules.append(entry);
        ++found;
    }
    if (found === 0)
        atRules.append(emptyNote(uiText("No at-rules in this sheet.")));
}

// -- Message dispatch ------------------------------------------------------------

let pendingPick = null;

function resetTarget() {
    layers.close();
    layers.treeChanged(null);
    resetStyleEditing();
    state.boundTab = null;
    state.selectedNodeId = state.selectedSheet = state.layout = null;
    state.appliedRules = [];
    state.computedStyles = [];
    state.manifestLoaded = state.cookiesLoaded = state.indexedDbLoaded = false;
    state.storageLoaded.clear();
    state.sources = [];
    state.resources = [];
    state.styleSheets = [];
    resetDomActions();
    resetConsole();
    resetStorage();
    resetSourceEditor();
    $("pick-node").classList.remove("active");
    for (const id of ["dom-tree", "style-rules", "computed-styles", "box-model", "box-properties",
        "sheet-source-body", "sheet-source-title", "sheet-list", "at-rules-list", "sources-tree", "editor-body",
        "app-manifest", "app-cookies", "app-local", "app-session", "app-indexeddb"])
        $(id)?.replaceChildren();
    $("editor-body").append(emptyNote(uiText("Choose a script to inspect or edit a local copy.")));
    $("sheet-source-body").append(emptyNote(uiText("Select an author sheet to edit its CSS.")));
}

function handleMessage(name, data) {
    switch (name) {
    case "tabs": {
        const picker = $("tab-picker");
        const previous = picker.value;
        picker.replaceChildren();
        for (const tab of data.tabs ?? []) {
            const option = document.createElement("option");
            option.value = String(tab.id);
            option.textContent = `${tab.title || uiText("(untitled)")} \u2014 ${tab.url}`;
            picker.append(option);
        }
        const boundId = data.boundTabId ?? previous;
        if (!state.boundTab) picker.selectedIndex = -1;
        else if (boundId !== null && boundId !== undefined)
            picker.value = String(boundId);
        break;
    }
    case "storageResult": storageResult(data); break;
    case "storageChanged": storageChanged(data); break;
    case "consoleCompletion": applyConsoleCompletion(data); break;
    case "consoleProperties": applyConsoleProperties(data); break;
    case "domActionResult": finishDomAction(data); break;
    case "targetInvalidated":
        resetTarget();
        document.title = "DevTools";
        setStatus(uiText("Waiting for a page"));
        send("listTabs");
        break;
    case "boundTab":
        if (state.boundTab?.generation !== data.generation)
            resetTarget();
        state.boundTab = data;
        document.title = data.title ? uiText`DevTools · ${data.title}` : "DevTools";
        document.querySelector(".tool-tab.active")?.click();
        if (pendingPick?.tabId === data.id)
            selectNode(pendingPick.nodeId);
        pendingPick = null;
        // Keep the picker on the bound tab even if the list has not arrived yet.
        if (Array.from($("tab-picker").options).some(option => option.value === String(data.id)))
            $("tab-picker").value = String(data.id);
        setStatus(uiText`Inspecting ${data.title || data.url}`);
        break;
    case "domInvalidated":
        treeDirty = true;
        flushTreeChanges();
        break;
    case "domLayers":
        layers.receive(data);
        break;
    case "domTree":
        if (treeEditing()) {
            treeDirty = true;
            flushTreeChanges();
        } else if (data.error) {
            setStatus(data.error, true);
        } else {
            renderDomTree(data.tree);
            setStatus(uiText`DOM tree loaded (${new Date().toLocaleTimeString(uiText.locale)})`);
        }
        break;
    case "nodeProperties":
        if (data.type === "layout")
            renderBoxModel(data.properties);
        else if (data.type === "computed-style")
            renderComputedStyle(data.properties);
        else if (data.type === "applied-style-rules")
            renderAppliedRules(data.properties);
        break;
    case "consoleMessage":
        handleConsoleMessage(data);
        break;
    case "evalResult": {
        // Watch expressions consume their own request ids.
        const watch = state.watchExpressions.find(expression => expression.requestId === String(data.requestId));
        if (watch) {
            watch.result = data.ok ? formatValue(data.value) : (data.error ?? "error");
            renderWatchList();
        } else {
            handleEvalResult(data);
        }
        break;
    }
    case "nodePickerEvent":
        if (data.type === "picked") {
            $("pick-node").classList.remove("active");
            if (data.nodeId !== undefined)
                revealDomNode(data.nodeId);
            setStatus(uiText`Picked node ${data.nodeId}`);
        } else if (data.type === "canceled") {
            $("pick-node").classList.remove("active");
            setStatus(uiText("Element picking canceled"));
        }
        break;
    case "inspectElementNode":
        // 'Inspect Element' from the page context menu: reuse this panel, switch binding if needed.
        if (data.tabId !== state.boundTab?.id) {
            if (!canLeaveSource() || !canLeaveStorage() || (hasSheetDraft() && !confirm(uiText("Discard the CSS draft?")))) return;
            pendingPick = data;
            send("selectTab", { tabId: data.tabId });
        } else {
            revealDomNode(data.nodeId);
        }
        setStatus(uiText`Inspect element \u2014 node ${data.nodeId}`);
        for (const tab of document.querySelectorAll(".tool-tab")) {
            if (tab.dataset.panel === "inspector")
                tab.click();
        }
        break;
    case "attributeEdited":
        if (!data.ok)
            setStatus(data.error ?? uiText("Could not edit node"), true);
        break;
    case "status":
        if (data.error)
            setStatus(data.error, true);
        break;
    case "manifest":
        renderManifest(data.manifestJson);
        break;
    case "cookies":
        renderCookies(data);
        break;
    case "storageItems":
        renderStorageItems(data);
        break;
    case "indexedDB":
        renderIndexedDb(data);
        break;
    case "styleSheets":
        renderStyleSheets(data);
        break;
    case "styleSheetEdit": handleSheetEdit(data); break;
    case "styleSheetSource":
        renderSheetSource(data);
        break;
    case "sources":
        state.sources = data.sources ?? [];
        cancelSourceSearch();
        renderSources();
        resolveSourceJump();
        break;
    case "sourceAvailable":
        if (!state.sources.some(source => sameSource(source, data)))
            state.sources.push(data);
        renderSources();
        break;
    case "resourceList":
        if (data.error) {
            state.resources = [];
            renderSources();
            setStatus(data.error, true);
        } else {
            state.resources = data.resources ?? [];
            renderSources();
        }
        break;
    case "sourceContent":
        renderSourceContent(data);
        break;
    case "debuggerPaused":
        handleDebuggerPaused(data);
        break;
    case "debuggerResumed":
        handleDebuggerResumed();
        break;
    case "environments":
        renderEnvironments(data);
        break;
    case "breakpointResult":
        if (!data.ok)
            setStatus(data.error ?? uiText("Could not set breakpoint"), true);
        renderBreakpointList();
        break;
    case "breakpointRemoved":
        renderBreakpointList();
        break;
    case "objectProperties": {
        const watch = state.watchExpressions.find(expression => expression.requestId === String(data.requestId));
        if (watch && data.ok) {
            watch.result = uiText`${data.properties.length} properties`;
            renderWatchList();
        }
        break;
    }
    }
}

// -- Controls -------------------------------------------------------------------

const inspectorOwner = new URLSearchParams(location.search).get("owner");
$("tab-picker").addEventListener("pointerdown", () => send("listTabs"));
$("tab-picker").addEventListener("change", () => {
    if (!inspectorOwner && (!canLeaveSource() || !canLeaveStorage() || (hasSheetDraft() && !confirm(uiText("Discard the CSS draft?"))))) {
        $("tab-picker").value = String(state.boundTab?.id);
        return;
    }
    const tabId = Number($("tab-picker").value);
    if (Number.isFinite(tabId))
        send("selectTab", { tabId });
});

$("refresh-dom").addEventListener("click", () => {
    send("listTabs");
    send("refreshDom");
    state.manifestLoaded = false;
    state.cookiesLoaded = false;
    state.storageLoaded.clear();
    state.indexedDbLoaded = false;
    state.sources = [];
    state.resources = [];
    state.styleSheets = [];
    document.querySelector(".tool-tab.active")?.click();
    setStatus(uiText("Refreshing\u2026"));
});

$("pick-node").addEventListener("click", () => {
    const button = $("pick-node");
    if (button.classList.contains("active")) {
        send("stopNodePicker");
        button.classList.remove("active");
        setStatus(uiText("Element picking stopped"));
    } else {
        send("startNodePicker");
        button.classList.add("active");
        setStatus(uiText("Pick an element in the inspected page\u2026"));
    }
});

document.addEventListener("keydown", event => {
    if (event.isComposing || event.defaultPrevented)
        return;
    if (event.key === "Escape" && $("pick-node").classList.contains("active")) {
        event.preventDefault();
        $("pick-node").click();
    } else if (event.key === "Escape" && !$("dom-layers").hidden && !treeEditing()) {
        event.preventDefault();
        layers.close();
        $("toggle-layers").focus();
    } else if ((event.ctrlKey || event.metaKey) && event.key.toLowerCase() === "f" &&
               $("panel-inspector").classList.contains("active")) {
        event.preventDefault();
        $("tree-filter").focus();
        $("tree-filter").select();
    }
});

$("tree-filter").addEventListener("keydown", event => {
    if (event.isComposing)
        return;
    if (event.key === "Escape") {
        event.preventDefault();
        state.treeFilter = $("tree-filter").value = "";
        applyTreeFilter();
        if (state.selectedNodeId !== null)
            revealDomNode(state.selectedNodeId);
        return;
    }
    if (event.key !== "Enter")
        return;
    event.preventDefault();
    const results = Array.from($("dom-tree").querySelectorAll(".tree-match"));
    if (!results.length)
        return;
    const current = results.findIndex(row => row.classList.contains("selected"));
    const next = (current + (event.shiftKey ? -1 : 1) + results.length) % results.length;
    const index = current === -1 && event.shiftKey ? results.length - 1 : next;
    selectNode(results[index].nodeData.id, results[index]);
    $("tree-results").textContent = (index + 1) + " / " + results.length;
});

$("tree-filter").addEventListener("input", () => {
    state.treeFilter = $("tree-filter").value;
    applyTreeFilter();
});

$("rule-filter").addEventListener("input", applyRuleFilter);
$("style-filter").addEventListener("input", renderComputedFilter);
$("sheet-filter").addEventListener("input", () => renderStyleSheets({ styleSheets: state.styleSheets }));
$("source-filter").addEventListener("input", () => {
    state.sourceFilter = $("source-filter").value;
    renderSources();
});

if (SHOW_DEBUGGER_UI) {
    for (const [id, mode] of [
        ["debugger-continue", "continue"],
        ["debugger-step-over", "stepOver"],
        ["debugger-step-into", "stepInto"],
        ["debugger-step-out", "stepOut"],
    ]) {
        $(id).addEventListener("click", () => send("resumeDebugger", { mode }));
    }
    $("debugger-pause").addEventListener("click", () => send("interruptDebugger"));

    $("pause-uncaught").addEventListener("change", sendDebuggerConfiguration);
    $("pause-caught").addEventListener("change", sendDebuggerConfiguration);

    $("watch-add").addEventListener("click", () => {
        const input = $("watch-input");
        const expr = input.value.trim();
        if (!expr)
            return;
        const expression = { expr, result: "\u2026", requestId: null };
        state.watchExpressions.push(expression);
        input.value = "";
        renderWatchList();
        evaluateWatch(expression);
    });
    $("watch-input").addEventListener("keydown", event => {
        if (event.key === "Enter")
            $("watch-add").click();
    });
} else {
    // Dormant: the debugger chrome leaves the DOM entirely while the code above stays ready to re-enable.
    document.querySelector(".sources-toolbar")?.remove();
    document.querySelector(".debugger-sidebar")?.remove();
}

function sendDebuggerConfiguration() {
    // 'Pause on uncaught' = pauseOnExceptions with ignoreCaught; 'Pause on caught' lifts the ignore.
    const pauseOnExceptions = $("pause-uncaught").checked || $("pause-caught").checked;
    const ignoreCaughtExceptions = !$("pause-caught").checked;
    send("configureDebugger", { pauseOnExceptions, ignoreCaughtExceptions });
}

for (const button of document.querySelectorAll(".app-section-button")) {
    button.addEventListener("click", () => {
        for (const other of document.querySelectorAll(".app-section-button"))
            other.classList.toggle("active", other === button);
        for (const panel of document.querySelectorAll(".app-panel"))
            panel.classList.toggle("active", panel.id === `app-${button.dataset.app}`);
    });
}

// -- Resizable inspector split ----------------------------------------------------
// The divider position is persisted in the page's own localStorage (session-independent).

const INSPECTOR_WIDTH_KEY = "gribble-devtools-inspector-side-width";

function loadInspectorWidth() {
    try {
        const saved = Number(localStorage.getItem(INSPECTOR_WIDTH_KEY));
        if (Number.isFinite(saved) && saved > 0)
            document.documentElement.style.setProperty("--inspector-side-width", `${saved}px`);
    } catch {
        // Storage may be unavailable (e.g. a private window); the default width stands.
    }
}

function saveInspectorWidth(width) {
    try {
        localStorage.setItem(INSPECTOR_WIDTH_KEY, String(width));
    } catch {
    }
}

loadInspectorWidth();

{
    const divider = $("inspector-divider");
    divider.addEventListener("keydown", event => {
        if (!["ArrowLeft", "ArrowRight"].includes(event.key)) return;
        event.preventDefault();
        const step = event.key === "ArrowLeft" ? 24 : -24;
        const width = Math.round(Math.max(230, Math.min(divider.nextElementSibling.clientWidth + step, divider.parentElement.clientWidth * .65)));
        document.documentElement.style.setProperty("--inspector-side-width", width + "px");
        divider.setAttribute("aria-valuenow", String(width));
        saveInspectorWidth(width);
    });
    let dragging = false;

    divider.addEventListener("mousedown", event => {
        dragging = true;
        divider.classList.add("dragging");
        event.preventDefault();
    });

    window.addEventListener("mousemove", event => {
        if (!dragging)
            return;
        const main = divider.parentElement.getBoundingClientRect();
        const width = Math.round(Math.max(230, Math.min(main.right - event.clientX, main.width * 0.65)));
        document.documentElement.style.setProperty("--inspector-side-width", `${width}px`);
    });

    window.addEventListener("mouseup", () => {
        if (!dragging)
            return;
        dragging = false;
        divider.classList.remove("dragging");
        const raw = getComputedStyle(document.documentElement).getPropertyValue("--inspector-side-width");
        saveInspectorWidth(Math.round(parseFloat(raw) || 340));
    });
}

// -- Init -----------------------------------------------------------------------

document.addEventListener("WebUILoaded", () => {
    const preferredTabId = Number(new URLSearchParams(location.search).get("tab"));
    send("initialize", {
        owner: inspectorOwner,
        preferredTabId: Number.isFinite(preferredTabId) && preferredTabId > 0 ? preferredTabId : null,
    });
    setStatus(uiText("Loading\u2026"));
});

document.addEventListener("WebUIMessage", event => {
    const { name, data } = event.detail ?? {};
    if (name)
        handleMessage(name, data);
});
