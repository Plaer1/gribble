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
        ladybird.sendMessage(name, data ?? null);
}

function setStatus(text, isError = false) {
    const status = $("status");
    status.textContent = text;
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
    return value.text ?? String(value.numberValue ?? value.booleanValue ?? value.type);
}

function bytesLabel(text) {
    return typeof text === "string" ? text : String(text ?? "");
}

// -- Tool tab navigation --------------------------------------------------------

for (const tab of document.querySelectorAll(".tool-tab")) {
    tab.addEventListener("click", () => {
        for (const other of document.querySelectorAll(".tool-tab"))
            other.classList.toggle("active", other === tab);
        for (const panel of document.querySelectorAll(".tool-panel"))
            panel.classList.toggle("active", panel.id === `panel-${tab.dataset.panel}`);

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

function attributePairs(attributes) {
    return Object.entries(attributes ?? {});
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

function badge(text) {
    const element = document.createElement("span");
    element.className = "dom-badge";
    element.textContent = text;
    return element;
}

function renderDomTree(tree) {
    const treeElement = $("dom-tree");
    treeElement.replaceChildren();
    if (!tree) {
        treeElement.append(emptyNote(uiText("No DOM tree available.")));
        return;
    }
    treeElement.append(renderDomNode(tree, 0));
    applyTreeFilter();

    if (state.selectedNodeId !== null) {
        const selected = findNodeRow(state.selectedNodeId);
        if (selected) {
            for (let group = selected.parentElement; group && group !== treeElement; group = group.parentElement) {
                if (group.hidden)
                    group.previousElementSibling.querySelector(".dom-toggle").click();
            }
            selectNode(state.selectedNodeId, selected);
        } else {
            state.selectedNodeId = null;
            $("style-rules").replaceChildren();
            $("computed-styles").replaceChildren();
        }
    }
}

function emptyNote(text) {
    return Object.assign(document.createElement("div"), { className: "empty-note", textContent: text });
}

function applyTreeFilter() {
    const filter = state.treeFilter.trim().toLowerCase();
    for (const row of $("dom-tree").querySelectorAll(".dom-node-row")) {
        const match = !filter || row.textContent.toLowerCase().includes(filter);
        row.classList.toggle("hidden", !match);
        row.style.display = match ? "" : "none";
    }
}

function findNodeRow(nodeId) {
    return $("dom-tree").querySelector(`.dom-node-row[data-node-id="${nodeId}"]`);
}

function selectNode(nodeId, row) {
    state.selectedNodeId = nodeId;
    for (const element of $("dom-tree").querySelectorAll(".dom-node-row.selected"))
        element.classList.remove("selected");
    const target = row ?? findNodeRow(nodeId);
    if (target) {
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

function editDomField(field, value, commit, adding = false) {
    const editor = document.createElement("textarea");
    editor.rows = Math.min(6, value.split("\n").length);
    editor.cols = Math.max(16, Math.min(65, value.length + 2));
    editor.style.cssText = "font: inherit; color: var(--tool-text); background: var(--tool-bg-raised); border: 1px solid var(--tool-accent)";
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
        if (save && changed && state.boundTab === tab)
            commit(editor.value);
    }
    editor.addEventListener("click", event => event.stopPropagation());
    editor.addEventListener("keydown", event => {
        if (event.isComposing || (event.key !== "Escape" && (event.key !== "Enter" || event.shiftKey)))
            return;
        event.preventDefault();
        event.stopPropagation();
        finish(event.key === "Enter");
    });
    editor.addEventListener("blur", () => finish(true));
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

function renderAppliedRules(rules) {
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
        if (ruleId && ruleId.url) {
            const source = document.createElement("div");
            source.className = "rule-source";
            source.textContent = `${ruleId.url}${ruleId.ruleCount !== undefined ? uiText` \u00b7 ${ruleId.ruleCount} rules` : ""}`;
            block.append(source);
        }

        for (const declaration of rule.declarations ?? []) {
            const line = document.createElement("div");
            line.className = "rule-declaration";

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

        container.append(block);
    }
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

function consoleRowClass(level, kind) {
    if (kind === "error")
        return "error";
    return level;
}

function appendConsoleRow(text, className, location) {
    const row = document.createElement("div");
    row.className = `console-row ${className ?? ""}`;
    row.dataset.text = text.toLowerCase();
    row.dataset.level = className ?? "log";

    row.append(Object.assign(document.createElement("span"), { className: "row-text", textContent: text }));
    if (location && location.file) {
        row.append(Object.assign(document.createElement("span"), {
            className: "row-location",
            textContent: `${location.file.split("/").pop()}:${location.line ?? 0}`,
        }));
    }
    $("console-output").append(row);
    applyConsoleVisibility(row);
    $("console-output").scrollTop = $("console-output").scrollHeight;
}

function applyConsoleVisibility(row) {
    const level = row.dataset.level || "log";
    const levelOk = state.consoleLevels.has(level);
    const filterOk = !state.consoleFilter || row.dataset.text.includes(state.consoleFilter);
    row.classList.toggle("hidden", !(levelOk && filterOk));
}

function handleConsoleMessage(message) {
    if (message.kind === "log") {
        const text = (message.arguments ?? []).map(formatArgument).join(" ");
        const level = message.level || "log";
        appendConsoleRow(text, consoleRowClass(level), message.location);
    } else if (message.kind === "error") {
        appendConsoleRow(`${message.name ?? uiText("Error")}: ${message.message ?? ""}`, "error");
    } else if (message.kind === "trace") {
        appendConsoleRow(`trace: ${message.label ?? ""}`, "trace");
    } else if (message.kind === "groupEnd") {
        appendConsoleRow(uiText("\u2014 group end \u2014"), "groupEnd");
    }
}

function handleEvalResult(data) {
    if (data.ok) {
        const text = formatValue(data.value);
        appendConsoleRow(data.isThrow ? uiText`Uncaught ${text}` : text, data.isThrow ? "eval-error" : "eval-result");
    } else {
        appendConsoleRow(data.error ?? uiText("Evaluation failed"), "eval-error");
    }
}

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
            const element = document.createElement("div");
            element.className = "source-row" + (row.viewable ? "" : " resource-row");
            element.textContent = row.label;
            if (row.resource) {
                element.title = uiText`${row.resource.type || "other"} \u00b7 ${row.resource.size || 0} bytes`;
                element.addEventListener("click", () => showResourceDetail(row.resource));
            } else {
                element.title = row.source.url || uiText("inline script");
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

function selectSource(source) {
    state.selectedSource = source;
    renderSources();
    $("editor-title").textContent = sourceLabel(source);
    $("editor-body").replaceChildren(emptyNote(uiText("Loading source\u2026")));
    send("loadSource", { documentId: source.documentId, scriptId: source.scriptId });
}

function renderSourceContent(data) {
    const body = $("editor-body");
    body.replaceChildren();
    if (data.error) {
        body.append(emptyNote(data.error));
        return;
    }
    const text = data.text ?? "";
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
        }

        const text = document.createElement("span");
        text.className = "line-text";
        appendHighlightedLine(text, line, language_for_source(data.contentType), highlightState);
        if (line.length === 0)
            text.append(document.createTextNode(" "));

        row.append(gutter, text);
        body.append(row);
    });
}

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
    if (!state.cookiesLoaded) {
        $("app-cookies").replaceChildren(emptyNote(uiText("Loading cookies\u2026")));
        send("loadCookies");
    }
    if (!state.storageLoaded.has("local")) {
        $("app-local").replaceChildren(emptyNote(uiText("Loading local storage\u2026")));
        send("loadStorage", { endpoint: "local" });
    }
    if (!state.storageLoaded.has("session")) {
        $("app-session").replaceChildren(emptyNote(uiText("Loading session storage\u2026")));
        send("loadStorage", { endpoint: "session" });
    }
    if (!state.indexedDbLoaded) {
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

    let manifest = null;
    try {
        manifest = JSON.parse(manifestJson);
    } catch {
        manifest = null;
    }
    if (!manifest || manifest.error) {
        container.append(emptyNote(manifest && manifest.error
            ? uiText`Manifest could not be loaded: ${manifest.error}`
            : uiText("No app manifest found on this page.")));
        return;
    }

    const identity = document.createElement("div");
    identity.className = "manifest-section";
    identity.append(Object.assign(document.createElement("h2"), { textContent: uiText("Identity") }));
    for (const key of ["name", "short_name", "description", "id", "scope"]) {
        if (manifest[key] !== undefined)
            identity.append(kvRow(key, String(manifest[key])));
    }
    container.append(identity);

    const presentation = document.createElement("div");
    presentation.className = "manifest-section";
    presentation.append(Object.assign(document.createElement("h2"), { textContent: uiText("Presentation") }));
    for (const key of ["start_url", "display", "orientation", "dir", "lang"]) {
        if (manifest[key] !== undefined)
            presentation.append(kvRow(key, String(manifest[key])));
    }
    for (const key of ["theme_color", "background_color"]) {
        if (manifest[key] !== undefined) {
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
            const row = document.createElement("div");
            row.className = "kv-row";
            row.append(Object.assign(document.createElement("span"), {
                className: "kv-key",
                textContent: `${icon.sizes || "?"} \u00b7 ${icon.type || "?"}`,
            }));
            const cell = document.createElement("span");
            cell.className = "kv-value";
            if (icon.src) {
                const link = document.createElement("span");
                link.className = "manifest-link";
                link.textContent = icon.src;
                cell.append(link);
                if (icon.purpose)
                    cell.append(document.createTextNode(uiText` \u00b7 purpose: ${icon.purpose}`));
            }
            row.append(cell);
            icons.append(row);
        }
        container.append(icons);
    }
}

function dataTable(headers, rows) {
    const table = document.createElement("table");
    table.className = "data-table";
    const head = document.createElement("tr");
    for (const header of headers)
        head.append(Object.assign(document.createElement("th"), { textContent: header }));
    const thead = document.createElement("thead");
    thead.append(head);
    table.append(thead);
    const tbody = document.createElement("tbody");
    for (const rowValues of rows) {
        const row = document.createElement("tr");
        for (const value of rowValues)
            row.append(Object.assign(document.createElement("td"), { textContent: value }));
        tbody.append(row);
    }
    table.append(tbody);
    return table;
}

function renderCookies(data) {
    state.cookiesLoaded = true;
    const container = $("app-cookies");
    container.replaceChildren();
    const cookies = data.cookies ?? [];
    if (cookies.length === 0) {
        container.append(emptyNote(uiText("No cookies for this tab.")));
        return;
    }
    container.append(dataTable(
        [uiText("Name"), uiText("Value"), uiText("Domain"), uiText("Path"), uiText("Expires / Max-Age"), uiText("Size"), "HttpOnly", uiText("Secure"), "SameSite"],
        cookies.map(cookie => [
            cookie.name, cookie.value, cookie.domain, cookie.path, cookie.expires,
            String(cookie.size), String(cookie.httpOnly), String(cookie.secure), cookie.sameSite,
        ])));
}

function renderStorageItems(data) {
    state.storageLoaded.add(data.endpoint);
    const container = data.endpoint === "local" ? $("app-local") : $("app-session");
    container.replaceChildren();
    if (data.error) {
        container.append(emptyNote(data.error));
        return;
    }
    const items = data.items ?? [];
    if (items.length === 0) {
        container.append(emptyNote(uiText`No ${data.endpoint} storage items for this tab.`));
        return;
    }
    container.append(dataTable([uiText("Name"), uiText("Value")], items.map(item => [item.name, item.value])));
}

function renderIndexedDb(data) {
    state.indexedDbLoaded = true;
    const container = $("app-indexeddb");
    container.replaceChildren();
    if (data.error) {
        container.append(emptyNote(data.error));
        return;
    }
    const hosts = data.hosts ?? {};
    const rows = [];
    for (const [host, databases] of Object.entries(hosts)) {
        for (const database of Array.isArray(databases) ? databases : [])
            rows.push([host, String(database)]);
    }
    if (rows.length === 0) {
        container.append(emptyNote(uiText("No IndexedDB databases for this tab.")));
        return;
    }
    container.append(dataTable([uiText("Host"), uiText("Database")], rows));
    container.append(Object.assign(document.createElement("div"), {
        className: "empty-note",
        textContent: uiText("Object-store and record drill-down is not yet wired to the panel."),
    }));
}

// -- Style editor ----------------------------------------------------------------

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
        if (state.selectedSheet && state.selectedSheet.index === index)
            row.classList.add("selected");
        row.append(Object.assign(document.createElement("div"), { className: "sheet-name", textContent: label }));
        row.append(Object.assign(document.createElement("div"), {
            className: "sheet-count",
            textContent: uiText`${identifier.ruleCount} rules \u00b7 visibility toggle not yet supported`,
        }));
        row.addEventListener("click", () => selectSheet(index, identifier));
        container.append(row);
    }
    if (container.childElementCount === 0)
        container.append(emptyNote(uiText("No style sheets reported.")));
}

function selectSheet(index, identifier) {
    state.selectedSheet = { index, identifier };
    renderStyleSheets({ styleSheets: state.styleSheets });
    $("sheet-source-title").textContent = sheetLabel(identifier);
    $("sheet-source-body").replaceChildren(emptyNote(uiText("Loading source\u2026")));
    $("at-rules-list").replaceChildren();
    send("loadStyleSheetSource", identifier);
}

function renderSheetSource(data) {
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

    // At-rule sidebar: cheap client-side scan for top-level @-rules.
    const atRules = $("at-rules-list");
    atRules.replaceChildren();
    let found = 0;
    for (const [index, line] of lines.entries()) {
        const trimmed = line.trimStart();
        if (!trimmed.startsWith("@"))
            continue;
        const match = trimmed.match(/^@([a-z-]+)([^;{]*)/i);
        if (!match)
            continue;
        found++;
        const entry = document.createElement("div");
        entry.className = "at-rule-entry";
        entry.textContent = `@${match[1]}${match[2].trim() ? ` ${match[2].trim().slice(0, 40)}` : ""} : ${index + 1}`;
        entry.addEventListener("click", () => {
            const rows = body.querySelectorAll(".source-line");
            if (rows[index])
                rows[index].scrollIntoView({ block: "center" });
        });
        atRules.append(entry);
    }
    if (found === 0)
        atRules.append(emptyNote(uiText("No at-rules in this sheet.")));
}

// -- Message dispatch ------------------------------------------------------------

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
        if (boundId !== null && boundId !== undefined)
            picker.value = String(boundId);
        break;
    }
    case "boundTab":
        const targetChanged = state.boundTab?.id !== data.id;
        state.boundTab = data;
        if (targetChanged) {
            state.selectedNodeId = null;
            for (const id of ["dom-tree", "style-rules", "computed-styles", "box-model", "box-properties"])
                $(id).replaceChildren();
        }
        // Keep the picker on the bound tab even if the list has not arrived yet.
        if (Array.from($("tab-picker").options).some(option => option.value === String(data.id)))
            $("tab-picker").value = String(data.id);
        setStatus(uiText`Inspecting ${data.title || data.url}`);
        break;
    case "domTree":
        if (data.error) {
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
                selectNode(data.nodeId);
            setStatus(uiText`Picked node ${data.nodeId}`);
        } else if (data.type === "canceled") {
            $("pick-node").classList.remove("active");
            setStatus(uiText("Element picking canceled"));
        }
        break;
    case "inspectElementNode":
        // 'Inspect Element' from the page context menu: reuse this panel, switch binding if needed.
        if (state.boundTab && data.tabId !== state.boundTab.id)
            send("selectTab", { tabId: data.tabId });
        selectNode(data.nodeId);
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
    case "styleSheetSource":
        renderSheetSource(data);
        break;
    case "sources":
        state.sources = data.sources ?? [];
        renderSources();
        break;
    case "sourceAvailable":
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

$("tab-picker").addEventListener("change", () => {
    const tabId = Number($("tab-picker").value);
    if (Number.isFinite(tabId))
        send("selectTab", { tabId });
});

$("refresh-dom").addEventListener("click", () => {
    send("refreshDom");
    state.manifestLoaded = false;
    state.cookiesLoaded = false;
    state.storageLoaded.clear();
    state.indexedDbLoaded = false;
    state.sources = [];
    state.resources = [];
    state.styleSheets = [];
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

$("clear-console").addEventListener("click", () => $("console-output").replaceChildren());

$("console-filter").addEventListener("input", () => {
    state.consoleFilter = $("console-filter").value.trim().toLowerCase();
    for (const row of $("console-output").children)
        applyConsoleVisibility(row);
});

for (const checkbox of document.querySelectorAll(".level-chip input")) {
    checkbox.addEventListener("change", () => {
        const level = checkbox.dataset.level;
        // Warnings carry assert with them in the toggle set.
        if (checkbox.checked) {
            state.consoleLevels.add(level);
            if (level === "warn")
                state.consoleLevels.add("assert");
        } else {
            state.consoleLevels.delete(level);
            if (level === "warn")
                state.consoleLevels.delete("assert");
        }
        for (const row of $("console-output").children)
            applyConsoleVisibility(row);
    });
}

$("console-input").addEventListener("keydown", event => {
    if (event.key !== "Enter")
        return;
    const script = $("console-input").value;
    if (!script.trim())
        return;
    appendConsoleRow(`> ${script}`, "eval-command");
    send("evaluate", { requestId: state.nextEvalRequestId++, script });
    $("console-input").value = "";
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
        preferredTabId: Number.isFinite(preferredTabId) && preferredTabId > 0 ? preferredTabId : null,
    });
    setStatus(uiText("Loading\u2026"));
});

document.addEventListener("WebUIMessage", event => {
    const { name, data } = event.detail ?? {};
    if (name)
        handleMessage(name, data);
});
