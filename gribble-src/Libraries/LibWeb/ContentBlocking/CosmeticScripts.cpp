/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibWeb/ContentBlocking/CosmeticScripts.h>

namespace Web::ContentBlocking {

// NB: Operator semantics follow uBlock Origin's procedural cosmetic filters and Brave's procedural_filters.ts
//     (shared JSON shape: {selector: [{type, arg}], action?: {type, arg}}). Filter text is data only: no argument
//     is ever evaluated as code, :style() declarations that could load resources are dropped, and document scans
//     resume in bounded batches with adaptive back-off so large and mutation-heavy pages yield to other tasks.
StringView const procedural_filter_evaluator_source = R"~~~((function (filtersText) {
"use strict";
const filters = JSON.parse(String(filtersText));
if (!Array.isArray(filters) || filters.length === 0)
    return;

const PASS_BUDGET_MS = 4;
const MIN_DELAY_MS = 8;
const RESCAN_DELAY_MS = 30;
// Short continuation delays compensate for the smaller per-pass budget.
const MAX_DELAY_MS = 24;
const MAX_CANDIDATES = 100000;
const MAX_TREE_VISITS_PER_FILTER = 1000000;
const MAX_OPERATOR_VISITS_PER_FILTER = 150000;
const MAX_FILTERS_PER_GROUP = 4;
const WORK_PER_FILTER_PER_PASS = 256;
const MAX_WORK_PER_PASS = 2048;
const MAX_WATCHED_ATTRIBUTES = 64;
const MAX_ATTRIBUTE_NAME_LENGTH = 128;
const MAX_MEDIA_QUERIES = 32;

const regexFrom = text => {
    const match = /^\/(.+)\/([imsu]*)$/s.exec(text);
    if (match === null)
        return null;
    // A single JavaScript RegExp.test() can consume the engine's full backtracking limit, and a
    // procedural filter may repeat it across thousands of candidate nodes. Keep these filters
    // fail-closed until matching has a total evaluator budget.
    throw new TypeError("regex procedural filters are temporarily unsupported");
};

// A needle is "/regex/flags", or a plain substring; an empty needle matches whitespace-only text (Brave/uBO).
const textMatcher = (needle, exact) => {
    needle = String(needle);
    const regex = regexFrom(needle);
    if (regex === undefined)
        return () => false;
    if (regex !== null)
        return value => regex.test(value);
    if (needle === "")
        return value => value.trim() === "";
    return exact ? value => value === needle : value => value.includes(needle);
};

const unquote = text => {
    text = text.trim();
    if (text.length >= 2 && text[0] === "\"" && text[text.length - 1] === "\"")
        return text.slice(1, -1);
    return text;
};

// "name"="value", name=value, or just name; either side may be a /regex/.
const keyValueMatcher = argument => {
    argument = String(argument);
    let equals = -1;
    let quoted = false;
    for (let i = 0; i < argument.length; ++i) {
        if (argument[i] === "\"")
            quoted = !quoted;
        else if (argument[i] === "=" && !quoted) {
            equals = i;
            break;
        }
    }
    const key = textMatcher(unquote(equals === -1 ? argument : argument.slice(0, equals)), true);
    const value = equals === -1 ? null : textMatcher(unquote(argument.slice(equals + 1)), true);
    return [key, value];
};

const textOf = element => element.textContent || "";

let activeOperatorState = null;
const countOperatorVisit = () => {
    if (activeOperatorState === null || ++activeOperatorState.operatorVisits > MAX_OPERATOR_VISITS_PER_FILTER)
        throw new TypeError("procedural operator visit budget exceeded");
};

const walkElements = function* (root, includeRoot = false) {
    if (!(root instanceof Element))
        return;
    if (includeRoot)
        yield root;
    const walker = document.createTreeWalker(root, NodeFilter.SHOW_ELEMENT);
    let element;
    while ((element = walker.nextNode()) !== null) {
        countOperatorVisit();
        yield element;
    }
};

// A leading-space relative selector is evaluated against :scope. Bounded matching can preserve that
// behavior with matches() only for a compound selector list; combinator chains are rejected below.
const isCompoundSelectorList = selector => {
    let square = 0;
    let round = 0;
    let quote = "";
    let escaped = false;
    let segmentHasToken = false;
    for (const character of selector) {
        if (escaped) {
            escaped = false;
            segmentHasToken = true;
            continue;
        }
        if (character === "\\") {
            escaped = true;
            continue;
        }
        if (quote !== "") {
            if (character === quote)
                quote = "";
            continue;
        }
        if ((character === "\"" || character === "'") && square > 0) {
            quote = character;
            continue;
        }
        if (character === "[") square++;
        else if (character === "]") square--;
        else if (character === "(") round++;
        else if (character === ")") round--;
        if (square < 0 || round < 0)
            return false;
        if (square === 0 && round === 0) {
            if (character === ",") {
                if (!segmentHasToken)
                    return false;
                segmentHasToken = false;
                continue;
            }
            if (/\s|[>+~]/.test(character))
                return false;
        }
        if (!/\s/.test(character))
            segmentHasToken = true;
    }
    return square === 0 && round === 0 && quote === "" && !escaped && segmentHasToken && !/:scope\b/i.test(selector);
};

const relativeCss = function* (selector, element) {
    const trimmed = selector.trimStart();
    if (trimmed.startsWith(">")) {
        const sub = trimmed.slice(1).trim();
        for (const child of element.children) {
            countOperatorVisit();
            yield;
            if (child.matches(sub))
                yield child;
        }
        return;
    }
    if (trimmed.startsWith("+")) {
        const sub = trimmed.slice(1).trim();
        const next = element.nextElementSibling;
        countOperatorVisit();
        if (next !== null && next.matches(sub))
            yield next;
        return;
    }
    if (trimmed.startsWith("~")) {
        const sub = trimmed.slice(1).trim();
        for (let sibling = element.nextElementSibling; sibling !== null; sibling = sibling.nextElementSibling) {
            countOperatorVisit();
            yield;
            if (sibling.matches(sub))
                yield sibling;
        }
        return;
    }
    if (selector.length > 0 && /\s/.test(selector[0])) {
        if (!isCompoundSelectorList(trimmed))
            throw new TypeError("complex relative descendant selector is temporarily unsupported");
        for (const descendant of walkElements(element)) {
            yield;
            if (descendant.matches(trimmed))
                yield descendant;
        }
        return;
    }
    countOperatorVisit();
    if (element.matches(selector))
        yield element;
};

const watchedAttributes = new Set(["class", "id"]);
let watchAllAttributes = false;
const mediaQueryLists = new Map();

const registerWatchedAttribute = name => {
    if (name === "" || watchedAttributes.has(name))
        return;
    if (name.length > MAX_ATTRIBUTE_NAME_LENGTH || watchedAttributes.size >= MAX_WATCHED_ATTRIBUTES)
        throw new TypeError("procedural watched-attribute limit exceeded");
    watchedAttributes.add(name);
};

const literalAttributeKey = argument => {
    const text = String(argument);
    let equals = -1;
    let quoted = false;
    for (let index = 0; index < text.length; ++index) {
        if (text[index] === "\"")
            quoted = !quoted;
        else if (text[index] === "=" && !quoted) {
            equals = index;
            break;
        }
    }
    let key = unquote(equals === -1 ? text : text.slice(0, equals)).trim();
    // Regex keys and unusual names need explicit watch-attr coverage. HTML attribute matching
    // here is exact and case-sensitive, so only a plain lower-case HTML name is auto-observed.
    if (key.length > MAX_ATTRIBUTE_NAME_LENGTH || !/^[a-z_:][a-z0-9:._-]*$/.test(key))
        return null;
    return key;
};

const compile = operators => {
    if (!Array.isArray(operators) || operators.length === 0 || operators.length > 32)
        throw new TypeError("invalid or oversized procedural selector");
    return operators.map(operator => {
        const argument = operator.arg;
        if (operator.type === "css-selector" && String(argument).length > 1024)
            throw new TypeError("procedural CSS selector exceeds its size limit");
        switch (operator.type) {
        case "css-selector":
            return { type: operator.type, argument, apply: element => relativeCss(String(argument), element) };
        case "has-text": {
            const test = textMatcher(argument, false);
            return { type: operator.type, apply: function* (element) { countOperatorVisit(); if (test(textOf(element))) yield element; } };
        }
        case "min-text-length": {
            const minimum = parseInt(argument, 10);
            return { type: operator.type, apply: function* (element) { countOperatorVisit(); if (textOf(element).length >= minimum) yield element; } };
        }
        case "matches-css":
        case "matches-css-before":
        case "matches-css-after": {
            registerWatchedAttribute("style");
            const pseudo = operator.type === "matches-css" ? null : (operator.type === "matches-css-before" ? "::before" : "::after");
            const text = String(argument);
            const colon = text.indexOf(":");
            if (colon <= 0)
                throw new TypeError("invalid matches-css argument");
            const property = text.slice(0, colon).trim();
            const test = textMatcher(text.slice(colon + 1).trim(), true);
            return {
                type: operator.type,
                apply: function* (element) { countOperatorVisit(); if (test(getComputedStyle(element, pseudo).getPropertyValue(property))) yield element; },
            };
        }
        case "matches-attr": {
            const [keyTest, valueTest] = keyValueMatcher(argument);
            const attributeName = literalAttributeKey(argument);
            if (attributeName !== null)
                registerWatchedAttribute(attributeName);
            return {
                type: operator.type,
                apply: function* (element) {
                    countOperatorVisit();
                    for (let index = 0; index < element.attributes.length; ++index) {
                        countOperatorVisit();
                        yield;
                        const name = element.attributes[index].name;
                        if (keyTest(name) && (valueTest === null || valueTest(element.getAttribute(name) || "")))
                            return yield element;
                    }
                },
            };
        }
        case "matches-property": {
            const [keyTest, valueTest] = keyValueMatcher(argument);
            const text = unquote(String(argument).split("=")[0]);
            const path = regexFrom(text) === null ? text.split(".") : null;
            return {
                type: operator.type,
                apply: function* (element) {
                    countOperatorVisit();
                    if (path === null)
                        return;
                    let value = element;
                    for (const part of path) {
                        if (value === null || value === undefined)
                            return;
                        value = value[part];
                    }
                    if (value === undefined)
                        return;
                    if (valueTest === null || valueTest(String(value)))
                        yield element;
                },
                keyTest,
            };
        }
        case "matches-path": {
            const test = textMatcher(argument, false);
            return { type: operator.type, global: true, apply: function* (element) { countOperatorVisit(); if (test(location.pathname + location.search)) yield element; } };
        }
        case "matches-media": {
            const query = String(argument);
            if (query.length === 0 || query.length > 512)
                throw new TypeError("invalid or oversized media query");
            let mediaQueryList = mediaQueryLists.get(query);
            if (mediaQueryList === undefined) {
                if (mediaQueryLists.size >= MAX_MEDIA_QUERIES)
                    throw new TypeError("procedural media-query limit exceeded");
                mediaQueryList = matchMedia(query);
                mediaQueryLists.set(query, mediaQueryList);
            }
            return { type: operator.type, global: true, apply: function* (element) { countOperatorVisit(); if (mediaQueryList.matches) yield element; } };
        }
        case "watch-attr": {
            const names = String(argument).split(",").map(name => name.trim()).filter(name => name !== "");
            if (names.length === 0)
                watchAllAttributes = true;
            for (const name of names)
                registerWatchedAttribute(name);
            return { type: operator.type, apply: function* (element) { yield element; } };
        }
        case "upward": {
            if (Array.isArray(argument)) {
                const nested = compile(argument);
                return {
                    type: operator.type,
                    apply: function* (element) {
                        for (let ancestor = element.parentElement; ancestor !== null; ancestor = ancestor.parentElement) {
                            countOperatorVisit();
                            if ((yield* applyOperators(nested, [ancestor], 0)).length > 0)
                                return yield ancestor;
                        }
                    },
                };
            }
            const text = String(argument).trim();
            if (/^\d+$/.test(text)) {
                const count = parseInt(text, 10);
                if (count < 1 || count >= 256)
                    throw new TypeError("invalid upward count");
                return {
                    type: operator.type,
                    apply: function* (element) {
                        countOperatorVisit();
                        let ancestor = element;
                        for (let i = 0; i < count && ancestor !== null; ++i)
                            ancestor = ancestor.parentElement;
                        if (ancestor !== null)
                            yield ancestor;
                    },
                };
            }
            return {
                type: operator.type,
                apply: function* (element) {
                    countOperatorVisit();
                    const parent = element.parentElement;
                    if (parent === null)
                        return;
                    try {
                        const ancestor = parent.closest(text);
                        if (ancestor !== null)
                            yield ancestor;
                    } catch {
                    }
                },
            };
        }
        case "xpath": {
            // XPath snapshots can traverse/materialize an unbounded result before the per-pass
            // candidate cap is applied. Reject this operator until it has a bounded evaluator.
            throw new TypeError("XPath procedural filters are temporarily unsupported");
        }
        case "has": {
            if (!Array.isArray(argument)) {
                const text = String(argument).trim();
                return {
                    type: operator.type,
                    apply: function* (element) {
                        countOperatorVisit();
                        try {
                            if (text.startsWith("+") || text.startsWith("~")) {
                                for (const result of relativeCss(text, element)) {
                                    if (result === undefined) {
                                        yield;
                                        continue;
                                    }
                                    yield element;
                                    return;
                                }
                                return;
                            }
                            if (element.querySelector(":scope " + text) !== null)
                                yield element;
                        } catch {
                        }
                    },
                };
            }
            // A leading plain selector inside :has() is relative to the element's descendants.
            const operators = argument.slice();
            if (operators[0].type === "css-selector" && !/^\s*[>+~]/.test(operators[0].arg))
                operators[0] = { type: "css-selector", arg: " " + operators[0].arg };
            const nested = compile(operators);
            if (operators[0].type !== "css-selector")
                throw new TypeError("nested procedural :has without a leading selector is temporarily unsupported");
            return {
                type: operator.type,
                apply: function* (element) {
                    countOperatorVisit();
                    if ((yield* applyOperators(nested, [element], 0)).length > 0)
                        yield element;
                },
            };
        }
        case "not": {
            if (!Array.isArray(argument)) {
                const text = String(argument);
                return {
                    type: operator.type,
                    apply: function* (element) {
                        countOperatorVisit();
                        try {
                            if (!element.matches(text))
                                yield element;
                        } catch {
                        }
                    },
                };
            }
            throw new TypeError("nested procedural :not is temporarily unsupported");
        }
        default:
            throw new TypeError("unsupported procedural operator " + operator.type);
        }
    });
};

// Yield between candidates and emitted results. Undefined is a checkpoint, while
// an Element is a match. Nested operators propagate checkpoints to the same pass.
function* applyOperators(operators, start, startingIndex) {
    let nodes = start;
    for (let index = startingIndex; index < operators.length && nodes.length > 0; ++index) {
        const operator = operators[index];
        const next = [];
        const seen = new Set();
        for (const node of nodes) {
            countOperatorVisit();
            yield;
            for (const result of operator.apply(node)) {
                yield;
                if (result === undefined || seen.has(result))
                    continue;
                if (next.length >= MAX_CANDIDATES)
                    throw new TypeError("procedural candidate limit exceeded");
                seen.add(result);
                next.push(result);
            }
        }
        nodes = next;
    }
    return nodes;
}

// This is deliberately a small value allowlist, not a CSS parser. CSS functions can
// resolve page-controlled custom properties (var()), fetch resources, or hide those
// operations behind escapes/comments. Reject escapes/comments and every function
// except numeric scalar color functions whose arguments cannot name another value.
const forbiddenStyleLexeme = /\\|\/\*|\*\/|[\u0000-\u0008\u000b\u000c\u000e-\u001f\u007f]/;
const safeScalarColorFunction = /^(?:rgb|rgba|hsl|hsla)\(\s*[-+0-9.%\s,\/]+\s*\)$/i;
const isSafeStyleValue = value => {
    if (forbiddenStyleLexeme.test(value) || /@import/i.test(value))
        return false;
    if (/[()]/.test(value))
        return safeScalarColorFunction.test(value);
    return true;
};
const parseDeclarations = text => {
    const declarations = [];
    for (const part of String(text).split(";")) {
        const colon = part.indexOf(":");
        if (colon <= 0)
            continue;
        const property = part.slice(0, colon).trim().toLowerCase();
        let value = part.slice(colon + 1).trim();
        if (!/^-?[a-z][a-z0-9-]*$/.test(property))
            continue;
        value = value.replace(/\s*!important\s*$/i, "");
        if (!isSafeStyleValue(value))
            continue;
        declarations.push([property, value]);
    }
    return declarations;
};

const compiled = [];
for (const filter of filters) {
    const priorAttributes = new Set(watchedAttributes);
    const priorMediaQueries = new Set(mediaQueryLists.keys());
    const priorWatchAllAttributes = watchAllAttributes;
    try {
        const operators = compile(filter.selector);
        const action = filter.action || null;
        let apply;
        if (action === null) {
            apply = element => {
                if (element.style.getPropertyValue("display") !== "none" || element.style.getPropertyPriority("display") !== "important")
                    element.style.setProperty("display", "none", "important");
            };
        } else if (action.type === "remove") {
            apply = element => element.remove();
        } else if (action.type === "style") {
            const declarations = parseDeclarations(action.arg);
            if (declarations.length === 0)
                continue;
            apply = element => {
                for (const [property, value] of declarations) {
                    if (element.style.getPropertyValue(property) !== value || element.style.getPropertyPriority(property) !== "important")
                        element.style.setProperty(property, value, "important");
                }
            };
        } else if (action.type === "remove-attr") {
            const names = String(action.arg).split("|").map(name => name.trim()).filter(name => name !== "");
            apply = element => {
                for (const name of names)
                    element.removeAttribute(name);
            };
        } else if (action.type === "remove-class") {
            const names = String(action.arg).split("|").map(name => name.trim()).filter(name => name !== "");
            apply = element => element.classList.remove(...names);
        } else {
            continue;
        }
        if (operators.length > 32)
            continue;
        compiled.push({ operators, apply, state: null, complete: false, failed: false });
    } catch {
        // Unsupported or malformed filters are skipped individually.
        for (const name of watchedAttributes) {
            if (!priorAttributes.has(name))
                watchedAttributes.delete(name);
        }
        for (const query of mediaQueryLists.keys()) {
            if (!priorMediaQueries.has(query))
                mediaQueryLists.delete(query);
        }
        watchAllAttributes = priorWatchAllAttributes;
    }
}
if (compiled.length === 0)
    return;

let timer = null;
let delay = MIN_DELAY_MS;
let next = 0;
let groupStart = 0;
let dirtyDuringSweep = false;
let detached = false;

const initializeFilter = filter => {
    const first = filter.operators[0];
    const hasGlobalCssSelector = first?.type === "css-selector";
    filter.state = {
        scan: walkElements(document.documentElement, true),
        selector: hasGlobalCssSelector ? String(first.argument) : null,
        operatorIndex: hasGlobalCssSelector ? 1 : 0,
        candidates: [],
        operatorTraversal: null,
        treeVisits: 0,
        operatorVisits: 0,
        finalNodes: null,
        actionIndex: 0,
    };
    filter.complete = false;
    filter.failed = false;
};

const failFilter = filter => {
    filter.failed = true;
    filter.complete = true;
    filter.state = null;
};

const processFilter = (filter, visitBudget, stopAt) => {
    if (filter.complete || filter.failed)
        return 0;
    if (filter.state === null)
        initializeFilter(filter);
    const state = filter.state;
    let work = 0;
    activeOperatorState = state;
    try {
        while (work < visitBudget && performance.now() < stopAt) {
            if (state.finalNodes !== null) {
                if (state.actionIndex === state.finalNodes.length) {
                    filter.complete = true;
                    filter.state = null;
                    break;
                }
                ++work;
                filter.apply(state.finalNodes[state.actionIndex++]);
                continue;
            }

            if (state.operatorTraversal !== null) {
                ++work;
                const step = state.operatorTraversal.next();
                if (step.done) {
                    state.operatorTraversal = null;
                    state.finalNodes = step.value;
                }
                continue;
            }

            const scanned = state.scan.next();
            ++work;
            ++state.treeVisits;
            if (state.treeVisits > MAX_TREE_VISITS_PER_FILTER)
                throw new TypeError("procedural tree visit budget exceeded");
            if (scanned.done) {
                state.operatorVisits = 0;
                state.operatorTraversal = applyOperators(filter.operators, state.candidates, state.operatorIndex);
                state.candidates = [];
                continue;
            }

            if (state.selector !== null) {
                countOperatorVisit();
                if (scanned.value.matches(state.selector))
                    state.candidates.push(scanned.value);
            } else {
                state.candidates.push(scanned.value);
            }
            if (state.candidates.length > MAX_CANDIDATES)
                throw new TypeError("procedural candidate limit exceeded");
        }
    } catch {
        failFilter(filter);
    } finally {
        activeOperatorState = null;
    }
    return work;
};

const run = () => {
    timer = null;
    if (detached || document.documentElement === null)
        return;
    const started = performance.now();
    const stopAt = started + PASS_BUDGET_MS;
    const groupEnd = Math.min(compiled.length, groupStart + MAX_FILTERS_PER_GROUP);
    let work = 0;
    let completedInGroup = 0;
    while (work < MAX_WORK_PER_PASS && performance.now() < stopAt && completedInGroup < groupEnd - groupStart) {
        const filter = compiled[next];
        next++;
        if (next >= groupEnd)
            next = groupStart;
        if (filter.complete || filter.failed) {
            ++completedInGroup;
            continue;
        }
        work += processFilter(filter, Math.min(WORK_PER_FILTER_PER_PASS, MAX_WORK_PER_PASS - work), stopAt);
    }

    const groupComplete = compiled.slice(groupStart, groupEnd).every(filter => filter.complete || filter.failed);
    if (groupComplete) {
        groupStart = groupEnd;
        next = groupStart;
        if (groupStart >= compiled.length) {
            groupStart = 0;
            next = 0;
            if (dirtyDuringSweep) {
                dirtyDuringSweep = false;
                for (const filter of compiled) {
                    filter.state = null;
                    filter.complete = false;
                    filter.failed = false;
                }
                schedule(RESCAN_DELAY_MS);
                return;
            } else {
                return;
            }
        }
    }

    const elapsed = performance.now() - started;
    if (elapsed < PASS_BUDGET_MS)
        delay = Math.max(MIN_DELAY_MS, delay / 2);
    else
        delay = Math.min(delay + MIN_DELAY_MS, MAX_DELAY_MS);
    schedule();
};

function schedule(wait = delay) {
    if (detached)
        return;
    if (timer === null)
        timer = setTimeout(run, wait);
}

const requestRescan = () => {
    if (detached)
        return;
    dirtyDuringSweep = true;
    schedule();
};
const observer = new MutationObserver(requestRescan);
const observe = () => {
    const options = { childList: true, subtree: true, characterData: true, attributes: true };
    if (!watchAllAttributes)
        options.attributeFilter = Array.from(watchedAttributes);
    observer.observe(document, options);
};
observe();
const mediaQueryListeners = [];
for (const mediaQueryList of mediaQueryLists.values()) {
    const listener = requestRescan;
    mediaQueryList.addEventListener("change", listener);
    mediaQueryListeners.push([mediaQueryList, listener]);
}
const onDOMContentLoaded = requestRescan;
if (document.readyState === "loading")
    document.addEventListener("DOMContentLoaded", onDOMContentLoaded, { once: true });
schedule();
return () => {
    if (detached)
        return;
    detached = true;
    if (timer !== null) {
        clearTimeout(timer);
        timer = null;
    }
    observer.disconnect();
    document.removeEventListener("DOMContentLoaded", onDOMContentLoaded);
    for (const [mediaQueryList, listener] of mediaQueryListeners)
        mediaQueryList.removeEventListener("change", listener);
    mediaQueryListeners.length = 0;
};
})
)~~~"sv;

StringView const element_picker_source = R"~~~((function (commit, requestedMode, browserUiFontFamily, browserUiFontSize, externalHint) {
"use strict";
const mode = requestedMode === "zap" ? "zap" : requestedMode === "background" ? "background" : requestedMode === "invert" ? "invert" : "pick";
const root = document.documentElement;
if (root === null || typeof commit !== "function")
    return;

const escape = typeof CSS !== "undefined" && typeof CSS.escape === "function"
    ? CSS.escape
    : text => String(text).replace(/[^a-zA-Z0-9_-]/g, character => "\\" + character);

const host = document.createElement("div");
host.setAttribute("data-ladybird-element-picker", mode);
host.style.cssText = "all: initial !important; position: fixed !important; inset: 0 !important; z-index: 2147483647 !important; pointer-events: none !important; display: block !important;";
const shadow = host.attachShadow({ mode: "closed" });
shadow.innerHTML = `
<style>
:host { all: initial; color-scheme: light dark; }
.box { position: fixed; box-sizing: border-box; border: 2px solid #1a73e8; background: rgba(26, 115, 232, 0.18); pointer-events: none; }
.box.preview { border-color: #d93025; background: rgba(217, 48, 37, 0.18); }
.panel { position: fixed; right: 16px; bottom: 16px; width: min(410px, calc(100vw - 24px)); max-height: calc(100vh - 32px); overflow: auto; box-sizing: border-box; padding: 16px;
    background: Canvas; color: CanvasText; border: 1px solid color-mix(in srgb, CanvasText 24%, transparent); border-radius: 12px; box-shadow: 0 8px 30px rgba(0, 0, 0, 0.28);
    font-family: system-ui, sans-serif; font-size: 14px; line-height: 1.45; pointer-events: auto; }
.panel[hidden] { display: none; }
.title { font-size: 1.05rem; font-weight: 650; margin-bottom: 4px; }
.scope { margin: 0 0 10px; opacity: .78; }
textarea { width: 100%; min-height: 68px; box-sizing: border-box; padding: 8px; border: 1px solid color-mix(in srgb, CanvasText 32%, transparent); border-radius: 6px; background: Canvas; color: CanvasText; font: 13px/1.45 monospace; resize: vertical; }
.row { display: flex; flex-wrap: wrap; gap: 8px; align-items: center; margin-top: 10px; }
.count { flex: 1 1 9rem; }
.status { min-height: 1.4em; }
.preview-toggle { display: inline-flex; align-items: center; gap: 5px; }
button { min-height: 34px; border: 1px solid color-mix(in srgb, CanvasText 24%, transparent); border-radius: 6px; padding: 5px 11px; background: color-mix(in srgb, CanvasText 8%, Canvas); color: inherit; font: inherit; cursor: pointer; }
button:focus-visible, textarea:focus-visible, input:focus-visible { outline: 2px solid #1a73e8; outline-offset: 2px; }
button.primary { background: #1a73e8; border-color: #1a73e8; color: white; }
.hint { position: fixed; left: 50%; top: 12px; transform: translateX(-50%); max-width: calc(100vw - 24px); padding: 7px 12px; border-radius: 8px; background: CanvasText; color: Canvas;
    font-family: system-ui, sans-serif; font-size: 14px; line-height: 1.4; pointer-events: none; box-shadow: 0 3px 14px rgba(0, 0, 0, .24); }
@media (max-width: 480px) { .panel { right: 8px; bottom: 8px; width: calc(100vw - 16px); max-height: calc(100vh - 16px); } .row > button { flex: 1 1 auto; } }
</style>
<div class="hint"></div>
<div class="boxes"></div>
<div class="panel" hidden>
  <div class="title">Block an element on this site</div>
  <p class="scope">Save filter stores a site-scoped rule. Cancel or Escape leaves the page unchanged.</p>
  <textarea spellcheck="false" aria-label="CSS selector"></textarea>
  <div class="row"><span class="count" aria-live="polite"></span><label class="preview-toggle"><input class="preview" type="checkbox" checked /> Preview matches</label><button class="broader" type="button">Broader</button><button class="narrower" type="button">Narrower</button></div>
  <div class="row"><span class="status" role="status" aria-live="polite"></span><button class="cancel" type="button">Cancel</button><button class="create primary" type="button">Save filter</button></div>
</div>`;
const hint = shadow.querySelector(".hint");
if (externalHint) {
    hint.hidden = true;
    shadow.querySelector(".cancel").hidden = true;
    shadow.querySelector(".scope").textContent = "Save adds this site rule to My filters.";
    for (const button of shadow.querySelectorAll("button"))
        button.style.minHeight = "48px";
}
const boxes = shadow.querySelector(".boxes");
const panel = shadow.querySelector(".panel");
const textarea = shadow.querySelector("textarea");
const count = shadow.querySelector(".count");
const status = shadow.querySelector(".status");
// These presentation values came through native browser-owned UI state. Apply them through CSSOM to this closed
// shadow tree only; never read website CSS variables or interpolate values into the injected source string.
const serializeSingleFontFamily = value => {
    if (typeof value !== "string" || value.length === 0 || value.length > 256 || value.trim() === "")
        return null;
    let serialized = "\"";
    for (const character of value) {
        const codePoint = character.codePointAt(0);
        if (codePoint === 0)
            serialized += "\\fffd ";
        else if (codePoint <= 0x1f || codePoint === 0x7f || character === "\"" || character === "\\")
            serialized += `\\${codePoint.toString(16)} `;
        else
            serialized += character;
    }
    return serialized + "\"";
};
const serializedFontFamily = serializeSingleFontFamily(browserUiFontFamily);
for (const element of [panel, hint]) {
    if (serializedFontFamily !== null)
        element.style.fontFamily = serializedFontFamily;
    if (Number.isInteger(browserUiFontSize) && browserUiFontSize > 0 && browserUiFontSize <= 96)
        element.style.fontSize = `${browserUiFontSize}px`;
}
const previewToggle = shadow.querySelector(".preview");
let previewEnabled = true;
hint.textContent = mode === "zap" ? "Click an element to hide it until this page reloads. Press Escape to stop."
    : mode === "background" ? "Click an element to add a translucent background. Pick it again to undo. Press Escape to cancel."
    : mode === "invert" ? "Click an element to apply dark mode. Pick it again to undo. Press Escape to cancel."
    : "Hover to highlight an element, then click to review a site filter. Press Escape to cancel.";
root.appendChild(host);

let target = null;
let selected = null;
let closed = false;

const isOverlay = element => element === host || host.contains(element);
const drawBoxes = (elements, preview) => {
    boxes.replaceChildren();
    if (preview && !previewEnabled)
        return;
    for (const element of elements.slice(0, 200)) {
        const rect = element.getBoundingClientRect();
        if (rect.width === 0 && rect.height === 0)
            continue;
        const box = document.createElement("div");
        box.className = preview ? "box preview" : "box";
        box.style.left = rect.left + "px";
        box.style.top = rect.top + "px";
        box.style.width = rect.width + "px";
        box.style.height = rect.height + "px";
        boxes.appendChild(box);
    }
};

const simpleSelector = element => {
    if (element.id !== "" && /^[A-Za-z][\w-]*$/.test(element.id))
        return "#" + escape(element.id);
    let selector = element.localName;
    const classes = Array.from(element.classList).filter(name => /^[A-Za-z_-][\w-]*$/.test(name)).slice(0, 3);
    for (const name of classes)
        selector += "." + escape(name);
    return selector;
};
const selectorFor = element => {
    let selector = simpleSelector(element);
    let current = element;
    for (let depth = 0; depth < 4 && !selector.startsWith("#") && matchesFor(selector).length > 1; ++depth) {
        current = current.parentElement;
        if (current === null || current === document.body || current === root)
            break;
        selector = simpleSelector(current) + " > " + selector;
    }
    return selector;
};
const matchesFor = selector => {
    try {
        return Array.from(document.querySelectorAll(selector)).filter(element => !isOverlay(element));
    } catch {
        return null;
    }
};

const updatePreview = () => {
    const matches = matchesFor(textarea.value.trim());
    if (matches === null) {
        count.textContent = "Invalid selector";
        drawBoxes([], true);
        return;
    }
    count.textContent = matches.length === 1 ? "1 element" : matches.length + " elements";
    drawBoxes(matches, true);
};

const select = element => {
    selected = element;
    textarea.value = selectorFor(element);
    panel.hidden = false;
    status.textContent = "";
    updatePreview();
    if (!externalHint) textarea.focus();
};

const close = () => {
    if (closed)
        return;
    closed = true;
    removeEventListener("mousemove", onMove, true);
    removeEventListener("click", onClick, true);
    removeEventListener("mousedown", swallow, true);
    removeEventListener("mouseup", swallow, true);
    removeEventListener("keydown", onKey, true);
    host.remove();
};

const elementAt = event => {
    const element = document.elementFromPoint(event.clientX, event.clientY);
    if (element === null || isOverlay(element) || element === root || element === document.body)
        return null;
    return element;
};

function onMove(event) {
    if (selected !== null)
        return;
    target = elementAt(event);
    drawBoxes(target === null ? [] : [target], false);
}

function swallow(event) {
    if (event.composedPath().includes(host))
        return;
    event.preventDefault();
    event.stopImmediatePropagation();
}

function onClick(event) {
    if (event.composedPath().includes(host))
        return;
    event.preventDefault();
    event.stopImmediatePropagation();
    const element = elementAt(event) || target;
    if (element === null)
        return;
    if (mode === "zap") {
        // Zapping is temporary: the element is removed from this document only and no rule is stored.
        element.remove();
        target = null;
        drawBoxes([], false);
        return;
    }
    if (mode === "background" || mode === "invert") {
        if (!commit(selectorFor(element)))
            return;
        close();
        return;
    }
    select(element);
}

function onKey(event) {
    if (event.key === "Escape") {
        event.preventDefault();
        event.stopImmediatePropagation();
        close();
    } else if (event.key === "Enter" && !event.shiftKey && selected !== null) {
        event.preventDefault();
        event.stopImmediatePropagation();
        create();
    }
}

shadow.querySelector(".broader").addEventListener("click", () => {
    if (selected !== null && selected.parentElement !== null && selected.parentElement !== document.body && selected.parentElement !== root)
        select(selected.parentElement);
});
shadow.querySelector(".narrower").addEventListener("click", () => {
    if (selected !== null && selected.firstElementChild !== null)
        select(selected.firstElementChild);
});
previewToggle.addEventListener("change", () => {
    previewEnabled = previewToggle.checked;
    if (selected !== null) updatePreview();
});
shadow.querySelector(".cancel").addEventListener("click", close);
function create() {
    const selector = textarea.value.trim();
    const matches = matchesFor(selector);
    if (selector === "" || matches === null) {
        status.textContent = "Invalid selector";
        return;
    }
    if (!commit(selector)) {
        status.textContent = "This rule could not be saved";
        return;
    }
    if (!externalHint) {
        for (const element of matches)
            element.style.setProperty("display", "none", "important");
    }
    close();
}
shadow.querySelector(".create").addEventListener("click", create);
textarea.addEventListener("input", updatePreview);

addEventListener("mousemove", onMove, true);
addEventListener("click", onClick, true);
addEventListener("mousedown", swallow, true);
addEventListener("mouseup", swallow, true);
addEventListener("keydown", onKey, true);
})
)~~~"sv;

}
