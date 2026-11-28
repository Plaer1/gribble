// Copyright (c) 2026-present, the Ladybird developers.
// SPDX-License-Identifier: BSD-2-Clause
//
// remove-attr(attributes, selector): removes "|"-separated attributes from matching elements.
function ladybirdRemoveAttr(rawAttributes, selector) {
    const attributes = String(rawAttributes === undefined ? "" : rawAttributes).split(/\s*\|\s*/).filter(name => name !== "");
    if (attributes.length === 0)
        return;
    selector = String(selector === undefined ? "" : selector);
    if (selector === "")
        selector = attributes.map(name => `[${CSS.escape(name)}]`).join(",");
    ladybirdDomCleanup(() => {
        for (const element of document.querySelectorAll(selector)) {
            for (const name of attributes)
                element.removeAttribute(name);
        }
    });
}
