/* SPDX-License-Identifier: BSD-2-Clause */

// Only browser-owned markup exists when this script runs. Later renders translate their
// own labels at the call site so a bookmark name or a URL never becomes a message key.
globalThis.uiText = (() => {
    const source = document.getElementById("gribble-ui-messages");
    let messages = {};
    if (source) {
        try {
            const parsed = JSON.parse(source.textContent);
            if (parsed && typeof parsed === "object") {
                messages = parsed;
                document.documentElement.lang = source.lang || "en";
                uiText.locale = source.lang || undefined;
            }
        } catch {
            // An invalid catalog must not stop the browser's own pages from working.
        }
        source.remove();
    }

    // Tagged templates keep the English sentence as the key and let translations
    // reorder its arguments. Substitute once, including for literal $ or % in user data.
    function uiText(text, ...values) {
        if (typeof text !== "string" && !Array.isArray(text?.raw))
            return text;
        const key = typeof text === "string" ? text : text.reduce((s, part, i) => s + "%" + i + part);
        const translated = Object.hasOwn(messages, key) && typeof messages[key] === "string" ? messages[key] : key;
        if (!values.length)
            return translated;
        return translated.replace(/%([1-9]\d*)/g, (match, i) => i <= values.length ? String(values[i - 1]) : match);
    }

    function translateMarkup(node) {
        if (node.nodeType === Node.TEXT_NODE) {
            const key = node.data.trim().replace(/\s+/g, " ");
            if (key && Object.hasOwn(messages, key))
                node.data = node.data.replace(/\S[\s\S]*\S|\S/, () => uiText(key));
            return;
        }
        if (node.nodeType !== Node.ELEMENT_NODE || node.matches("script, style, svg, [translate=no]"))
            return;
        if (node.localName === "option" && !node.hasAttribute("value"))
            node.setAttribute("value", node.value);
        for (const name of ["title", "aria-label", "placeholder", "alt", "aria-description", "data-title"]) {
            const key = node.getAttribute(name);
            if (key && Object.hasOwn(messages, key))
                node.setAttribute(name, uiText(key));
        }
        if (node.matches("textarea, pre, code"))
            return;
        const container = node.localName === "template" ? node.content : node;
        for (const child of container.childNodes)
            translateMarkup(child);
    }

    if (uiText.locale)
        translateMarkup(document.documentElement);
    return uiText;
})();
