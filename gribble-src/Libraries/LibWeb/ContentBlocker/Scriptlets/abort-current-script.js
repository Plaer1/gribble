// Copyright (c) 2026-present, the Ladybird developers.
// SPDX-License-Identifier: BSD-2-Clause
//
// abort-current-script(chain, needle): throws when a script whose text matches the needle accesses the chain.
function ladybirdAbortCurrentScript(chain, needle) {
    chain = String(chain === undefined ? "" : chain);
    if (chain === "")
        return;
    const matches = ladybirdPattern(needle);
    const thisScript = document.currentScript;
    const shouldAbort = () => {
        const script = document.currentScript;
        if (!(script instanceof HTMLScriptElement) || script === thisScript)
            return false;
        const text = script.src !== "" ? script.src : script.textContent;
        return matches(text);
    };
    const abort = () => { throw new ReferenceError("Blocked by Ladybird"); };
    const isObject = candidate => (typeof candidate === "object" && candidate !== null) || typeof candidate === "function";
    const trap = (owner, path) => {
        const dot = path.indexOf(".");
        const property = dot === -1 ? path : path.slice(0, dot);
        const descriptor = Object.getOwnPropertyDescriptor(owner, property);
        if (descriptor !== undefined && descriptor.configurable === false)
            return;
        let stored = owner[property];
        if (dot === -1) {
            const getter = descriptor !== undefined ? descriptor.get : undefined;
            const setter = descriptor !== undefined ? descriptor.set : undefined;
            Object.defineProperty(owner, property, {
                configurable: true,
                get() {
                    if (shouldAbort())
                        abort();
                    return getter !== undefined ? getter.call(this) : stored;
                },
                set(newValue) {
                    if (shouldAbort())
                        abort();
                    if (setter !== undefined)
                        setter.call(this, newValue);
                    else
                        stored = newValue;
                },
            });
            return;
        }
        const rest = path.slice(dot + 1);
        if (isObject(stored)) {
            trap(stored, rest);
            return;
        }
        Object.defineProperty(owner, property, {
            configurable: true,
            get() { return stored; },
            set(newValue) {
                stored = newValue;
                if (isObject(newValue))
                    trap(newValue, rest);
            },
        });
    };
    trap(window, chain);
}
