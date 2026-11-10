// Copyright (c) 2026-present, the Ladybird developers.
// SPDX-License-Identifier: BSD-2-Clause
//
// abort-on-property-read(chain): throws when the page reads the property chain.
function ladybirdAbortOnPropertyRead(chain) {
    chain = String(chain === undefined ? "" : chain);
    if (chain === "")
        return;
    const abort = () => { throw new ReferenceError("Blocked by Ladybird"); };
    const trap = (owner, path) => {
        const dot = path.indexOf(".");
        const property = dot === -1 ? path : path.slice(0, dot);
        const descriptor = Object.getOwnPropertyDescriptor(owner, property);
        if (descriptor !== undefined && descriptor.configurable === false)
            return;
        if (dot === -1) {
            Object.defineProperty(owner, property, { configurable: true, get: abort, set() {} });
            return;
        }
        const rest = path.slice(dot + 1);
        let stored = owner[property];
        if ((typeof stored === "object" && stored !== null) || typeof stored === "function") {
            trap(stored, rest);
            return;
        }
        Object.defineProperty(owner, property, {
            configurable: true,
            get() { return stored; },
            set(newValue) {
                stored = newValue;
                if ((typeof newValue === "object" && newValue !== null) || typeof newValue === "function")
                    trap(newValue, rest);
            },
        });
    };
    trap(window, chain);
}
