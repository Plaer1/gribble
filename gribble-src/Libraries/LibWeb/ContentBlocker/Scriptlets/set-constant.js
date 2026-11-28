// Copyright (c) 2026-present, the Ladybird developers.
// SPDX-License-Identifier: BSD-2-Clause
//
// set-constant(chain, value): makes a (possibly not yet defined) property chain on window read as a constant.
function ladybirdSetConstant(chain, rawValue) {
    chain = String(chain === undefined ? "" : chain);
    rawValue = String(rawValue === undefined ? "" : rawValue);
    if (chain === "")
        return;
    let value;
    switch (rawValue) {
    case "undefined": value = undefined; break;
    case "false": value = false; break;
    case "true": value = true; break;
    case "null": value = null; break;
    case "''": case "\"\"": case "": case "emptyStr": value = ""; break;
    case "[]": case "emptyArr": value = []; break;
    case "{}": case "emptyObj": value = {}; break;
    case "noopFunc": value = function () {}; break;
    case "trueFunc": value = function () { return true; }; break;
    case "falseFunc": value = function () { return false; }; break;
    case "throwFunc": value = function () { throw new TypeError(); }; break;
    case "noopCallbackFunc": value = function () { return function () {}; }; break;
    case "yes": case "no": case "on": case "off": value = rawValue; break;
    default:
        if (!/^-?\d+$/.test(rawValue))
            return;
        value = parseInt(rawValue, 10);
        if (Math.abs(value) > 0x7FFF)
            return;
    }
    const isObject = candidate => (typeof candidate === "object" && candidate !== null) || typeof candidate === "function";
    const defineConstant = (owner, property) => {
        const descriptor = Object.getOwnPropertyDescriptor(owner, property);
        if (descriptor !== undefined && descriptor.configurable === false)
            return;
        Object.defineProperty(owner, property, {
            configurable: true,
            enumerable: descriptor === undefined ? true : descriptor.enumerable,
            get() { return value; },
            set() {},
        });
    };
    const trap = (owner, path) => {
        const dot = path.indexOf(".");
        if (dot === -1) {
            defineConstant(owner, path);
            return;
        }
        const property = path.slice(0, dot);
        const rest = path.slice(dot + 1);
        const current = owner[property];
        if (isObject(current)) {
            trap(current, rest);
            return;
        }
        const descriptor = Object.getOwnPropertyDescriptor(owner, property);
        if (descriptor !== undefined && descriptor.configurable === false)
            return;
        let stored = current;
        Object.defineProperty(owner, property, {
            configurable: true,
            enumerable: true,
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
