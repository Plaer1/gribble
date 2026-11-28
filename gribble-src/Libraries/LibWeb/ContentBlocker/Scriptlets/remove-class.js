// Copyright (c) 2026-present, the Ladybird developers.
// SPDX-License-Identifier: BSD-2-Clause
//
// remove-class(classes, selector): removes "|"-separated classes from matching elements.
function ladybirdRemoveClass(rawClasses, selector) {
    const classes = String(rawClasses === undefined ? "" : rawClasses).split(/\s*\|\s*/).filter(name => name !== "");
    if (classes.length === 0)
        return;
    selector = String(selector === undefined ? "" : selector);
    if (selector === "")
        selector = classes.map(name => `.${CSS.escape(name)}`).join(",");
    ladybirdDomCleanup(() => {
        for (const element of document.querySelectorAll(selector))
            element.classList.remove(...classes);
    });
}
