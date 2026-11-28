// Copyright (c) 2026-present, the Ladybird developers.
// SPDX-License-Identifier: BSD-2-Clause
//
// abort-on-property-write(property): throws when the page assigns the window property.
function ladybirdAbortOnPropertyWrite(property) {
    property = String(property === undefined ? "" : property);
    if (property === "" || property.includes("."))
        return;
    const descriptor = Object.getOwnPropertyDescriptor(window, property);
    if (descriptor !== undefined && descriptor.configurable === false)
        return;
    delete window[property];
    Object.defineProperty(window, property, {
        configurable: true,
        get() { return undefined; },
        set() { throw new ReferenceError("Blocked by Ladybird"); },
    });
}
