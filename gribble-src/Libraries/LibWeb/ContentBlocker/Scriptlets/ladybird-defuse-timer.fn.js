// Copyright (c) 2026-present, the Ladybird developers.
// SPDX-License-Identifier: BSD-2-Clause
function ladybirdDefuseTimer(name, needle, delay) {
    const matchesCallback = ladybirdPattern(needle);
    delay = String(delay === undefined ? "" : delay);
    let delayNegated = false;
    if (delay.startsWith("!")) {
        delayNegated = true;
        delay = delay.slice(1);
    }
    const delayValue = delay === "" ? null : parseInt(delay, 10);
    const matchesDelay = actual => {
        if (delayValue === null || Number.isNaN(delayValue))
            return true;
        const equal = Number(actual) === delayValue;
        return delayNegated ? !equal : equal;
    };
    const original = window[name];
    if (typeof original !== "function")
        return;
    window[name] = new Proxy(original, {
        apply(target, thisArgument, args) {
            const [callback, actualDelay] = args;
            if (matchesCallback(String(callback)) && matchesDelay(actualDelay === undefined ? 0 : actualDelay))
                args[0] = function () {};
            return Reflect.apply(target, thisArgument, args);
        },
    });
}
