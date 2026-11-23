// about:devtools — the in-app DevTools panel. Talks to the browser's DevTools bridge
// (window.ladybird) which drives the same delegate the remote DevTools protocol uses.

const $ = id => document.getElementById(id);

const tabPicker = $("tab-picker");
const statusElement = $("status");
const treeElement = $("dom-tree");
const boxModelElement = $("box-model");
const computedStylesElement = $("computed-styles");
const styleFilterInput = $("style-filter");
const nodeSummaryElement = $("node-summary");
const consoleOutputElement = $("console-output");
const consoleInputElement = $("console-input");
const pickNodeButton = $("pick-node");

let boundTab = null;
let selectedNodeId = null;
let nextEvalRequestId = 1;
let computedStyleEntries = [];
let pickerActive = false;

function setStatus(text, isError = false) {
    statusElement.textContent = text;
    statusElement.classList.toggle("error", isError);
}

function send(name, data) {
    if (window.ladybird)
        ladybird.sendMessage(name, data ?? null);
}

// ---- Console ----------------------------------------------------------------

function formatArgument(argument) {
    if (argument === null || argument === undefined)
        return String(argument);
    if (typeof argument !== "object")
        return String(argument);
    if (argument.type === "string")
        return argument.text ?? "";
    if (argument.type === "object" || argument.type === "null" || argument.type === "undefined")
        return argument.text ?? argument.type;
    if (argument.type === "number" || argument.type === "boolean")
        return String(argument.numberValue ?? argument.booleanValue ?? argument.text ?? "");
    return argument.text ?? JSON.stringify(argument);
}

function appendConsoleRow(text, className, location) {
    const row = document.createElement("div");
    row.className = "console-row" + (className ? ` ${className}` : "");
    row.textContent = text;
    if (location && location.file) {
        const span = document.createElement("span");
        span.className = "console-location";
        span.textContent = `${location.file}:${location.line ?? 0}:${location.column ?? 0}`;
        row.append(span);
    }
    consoleOutputElement.append(row);
    consoleOutputElement.scrollTop = consoleOutputElement.scrollHeight;
}

function handleConsoleMessage(message) {
    if (message.kind === "log") {
        const text = (message.arguments ?? []).map(formatArgument).join(" ");
        appendConsoleRow(text, message.level, message.location);
    } else if (message.kind === "error") {
        appendConsoleRow(`${message.name ?? "Error"}: ${message.message ?? ""}`, "error");
    } else if (message.kind === "trace") {
        appendConsoleRow(`trace: ${message.label ?? ""}`, "debug");
    } else if (message.kind === "groupEnd") {
        appendConsoleRow("— group end —", "debug");
    }
}

// ---- DOM tree ---------------------------------------------------------------

function attributeText(attributes) {
    const parts = [];
    for (const [name, value] of Object.entries(attributes ?? {}))
        parts.push(` ${name}="${value}"`);
    return parts.join("");
}

function renderDomNode(node, depth) {
    const container = document.createDocumentFragment();

    const row = document.createElement("div");
    row.className = "dom-node-row";
    row.dataset.nodeId = node.id ?? "";

    const toggle = document.createElement("span");
    toggle.className = "dom-toggle";
    const children = node.children ?? [];
    toggle.textContent = children.length > 0 ? "\u25be" : "\u00b7";
    row.append(toggle);

    if (node.type === "element") {
        const tag = document.createElement("span");
        tag.className = "dom-tag";
        tag.textContent = `<${node.name ?? "element"}${attributeText(node.attributes)}>`;
        row.append(tag);
    } else if (node.type === "text") {
        const text = document.createElement("span");
        text.className = "dom-text";
        text.textContent = JSON.stringify(node.text ?? "");
        row.append(text);
    } else if (node.type === "comment") {
        const comment = document.createElement("span");
        comment.className = "dom-comment";
        comment.textContent = `<!--${node.data ?? ""}-->`;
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
    row.addEventListener("click", () => selectNode(node.id, row));

    container.append(row);

    if (children.length > 0) {
        const childContainer = document.createElement("div");
        childContainer.className = "dom-children";
        let expanded = depth < 3;
        childContainer.hidden = !expanded;

        for (const child of children)
            childContainer.append(renderDomNode(child, depth + 1));

        toggle.addEventListener("click", event => {
            event.stopPropagation();
            expanded = !expanded;
            childContainer.hidden = !expanded;
            toggle.textContent = expanded ? "\u25be" : "\u25b8";
        });

        container.append(childContainer);
    }

    return container;
}

function renderDomTree(tree) {
    treeElement.replaceChildren();
    if (!tree) {
        treeElement.textContent = "No DOM tree available.";
        return;
    }
    treeElement.append(renderDomNode(tree, 0));
}

function findNodeRow(nodeId) {
    return treeElement.querySelector(`.dom-node-row[data-node-id="${nodeId}"]`);
}

function selectNode(nodeId, row) {
    selectedNodeId = nodeId;
    for (const element of treeElement.querySelectorAll(".dom-node-row.selected"))
        element.classList.remove("selected");
    const target = row ?? findNodeRow(nodeId);
    if (target) {
        target.classList.add("selected");
        target.scrollIntoView({ block: "nearest" });
    }

    nodeSummaryElement.textContent = `Node id ${nodeId}`;
    boxModelElement.replaceChildren(Object.assign(document.createElement("div"), {
        className: "box-model-empty",
        textContent: "Loading layout\u2026",
    }));
    computedStylesElement.replaceChildren();
    send("inspectNode", { nodeId });
}

// ---- Box model and computed styles -------------------------------------------

function boxLayer(className, caption, content) {
    const layer = document.createElement("div");
    layer.className = `box-layer ${className}`;
    const label = document.createElement("span");
    label.className = "box-caption";
    label.textContent = caption;
    layer.append(label);
    layer.append(document.createTextNode(content));
    return layer;
}

function formatPixels(value) {
    return typeof value === "number" ? `${Math.round(value * 100) / 100}px` : String(value ?? "\u2014");
}

function renderBoxModel(layout) {
    boxModelElement.replaceChildren();
    if (!layout || Object.keys(layout).length === 0) {
        boxModelElement.append(Object.assign(document.createElement("div"), {
            className: "box-model-empty",
            textContent: "This node has no layout box.",
        }));
        return;
    }

    boxModelElement.append(boxLayer("box-layer-margin", "margin",
        `${formatPixels(layout["margin-top"])} \u00b7 ${formatPixels(layout["margin-right"])} \u00b7 ${formatPixels(layout["margin-bottom"])} \u00b7 ${formatPixels(layout["margin-left"])}`));
    boxModelElement.append(boxLayer("box-layer-border", "border",
        `${formatPixels(layout["border-top-width"])} \u00b7 ${formatPixels(layout["border-right-width"])} \u00b7 ${formatPixels(layout["border-bottom-width"])} \u00b7 ${formatPixels(layout["border-left-width"])}`));
    boxModelElement.append(boxLayer("box-layer-padding", "padding",
        `${formatPixels(layout["padding-top"])} \u00b7 ${formatPixels(layout["padding-right"])} \u00b7 ${formatPixels(layout["padding-bottom"])} \u00b7 ${formatPixels(layout["padding-left"])}`));

    const content = boxLayer("box-layer-content", "content",
        `${formatPixels(layout.width)} \u00d7 ${formatPixels(layout.height)}`);
    content.classList.add("box-content-size");
    boxModelElement.append(content);

    const details = document.createElement("div");
    details.className = "box-caption";
    details.style.marginTop = "8px";
    details.textContent = `display ${layout.display ?? "\u2014"} \u00b7 position ${layout.position ?? "\u2014"} \u00b7 box-sizing ${layout["box-sizing"] ?? "\u2014"} \u00b7 float ${layout.float ?? "\u2014"} \u00b7 line-height ${layout["line-height"] ?? "\u2014"} \u00b7 z-index ${layout["z-index"] ?? "\u2014"}`;
    boxModelElement.append(details);
}

function renderComputedStyle(properties) {
    computedStyleEntries = Object.entries(properties ?? {});
    renderComputedStyleFilter();
}

function renderComputedStyleFilter() {
    const filter = styleFilterInput.value.trim().toLowerCase();
    computedStylesElement.replaceChildren();
    for (const [name, value] of computedStyleEntries) {
        if (filter && !name.toLowerCase().includes(filter) && !String(value).toLowerCase().includes(filter))
            continue;
        const row = document.createElement("div");
        row.className = "style-row";
        const nameElement = document.createElement("span");
        nameElement.className = "style-name";
        nameElement.textContent = name;
        const valueElement = document.createElement("span");
        valueElement.className = "style-value";
        valueElement.textContent = value;
        row.append(nameElement, valueElement);
        computedStylesElement.append(row);
    }
    if (computedStylesElement.childElementCount === 0) {
        computedStylesElement.append(Object.assign(document.createElement("div"), {
            className: "box-model-empty",
            textContent: "No styles to show.",
        }));
    }
}

// ---- Message handling --------------------------------------------------------

function handleMessage(name, data) {
    switch (name) {
    case "tabs": {
        const previous = tabPicker.value;
        tabPicker.replaceChildren();
        for (const tab of data.tabs ?? []) {
            const option = document.createElement("option");
            option.value = String(tab.id);
            option.textContent = `${tab.title || "(untitled)"} — ${tab.url}`;
            tabPicker.append(option);
        }
        const boundId = data.boundTabId ?? previous;
        if (boundId !== null && boundId !== undefined)
            tabPicker.value = String(boundId);
        break;
    }
    case "boundTab":
        boundTab = data;
        setStatus(`Inspecting ${data.title || data.url}`);
        break;
    case "domTree":
        if (data.error) {
            setStatus(data.error, true);
        } else {
            renderDomTree(data.tree);
            setStatus(`DOM tree loaded (${new Date().toLocaleTimeString()})`);
        }
        break;
    case "nodeProperties":
        if (data.type === "layout")
            renderBoxModel(data.properties);
        else if (data.type === "computed-style")
            renderComputedStyle(data.properties);
        break;
    case "consoleMessage":
        handleConsoleMessage(data);
        break;
    case "evalResult": {
        if (data.ok) {
            const value = data.value ?? {};
            appendConsoleRow(value.text ?? value.type ?? "\u2026", "eval-result");
        } else {
            appendConsoleRow(data.error ?? "Evaluation failed", "eval-error");
        }
        break;
    }
    case "nodePickerEvent":
        if (data.type === "picked") {
            pickerActive = false;
            pickNodeButton.classList.remove("active");
            if (data.nodeId !== undefined)
                selectNode(data.nodeId);
            setStatus(`Picked node ${data.nodeId}`);
        } else if (data.type === "canceled") {
            pickerActive = false;
            pickNodeButton.classList.remove("active");
            setStatus("Element picking canceled");
        }
        break;
    case "status":
        if (data.error)
            setStatus(data.error, true);
        break;
    }
}

// ---- Controls ----------------------------------------------------------------

tabPicker.addEventListener("change", () => {
    const tabId = Number(tabPicker.value);
    if (Number.isFinite(tabId))
        send("selectTab", { tabId });
});

$("refresh-dom").addEventListener("click", () => {
    send("refreshDom");
    setStatus("Refreshing DOM tree\u2026");
});

pickNodeButton.addEventListener("click", () => {
    if (pickerActive) {
        send("stopNodePicker");
        pickerActive = false;
        pickNodeButton.classList.remove("active");
        setStatus("Element picking stopped");
    } else {
        send("startNodePicker");
        pickerActive = true;
        pickNodeButton.classList.add("active");
        setStatus("Pick an element in the inspected page\u2026");
    }
});

$("clear-console").addEventListener("click", () => {
    consoleOutputElement.replaceChildren();
});

styleFilterInput.addEventListener("input", () => renderComputedStyleFilter());

consoleInputElement.addEventListener("keydown", event => {
    if (event.key !== "Enter")
        return;
    const script = consoleInputElement.value;
    if (!script.trim())
        return;
    appendConsoleRow(`> ${script}`, "eval-command");
    send("evaluate", { requestId: nextEvalRequestId++, script });
    consoleInputElement.value = "";
});

document.addEventListener("WebUILoaded", () => {
    const preferredTabId = Number(new URLSearchParams(location.search).get("tab"));
    send("initialize", {
        preferredTabId: Number.isFinite(preferredTabId) && preferredTabId > 0 ? preferredTabId : null,
    });
    setStatus("Loading\u2026");
});

document.addEventListener("WebUIMessage", event => {
    const { name, data } = event.detail ?? {};
    if (name)
        handleMessage(name, data);
});
