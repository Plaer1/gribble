// Copyright (c) 2026-present, the Ladybird developers.
// SPDX-License-Identifier: BSD-2-Clause
//
// prevent-window-open(needle): window.open() calls whose URL matches the needle return null instead of opening.
function ladybirdPreventWindowOpen(needle) {
    const matches = ladybirdPattern(needle);
    const original = window.open;
    if (typeof original !== "function")
        return;
    window.open = new Proxy(original, {
        apply(target, thisArgument, args) {
            if (matches(args.length > 0 ? String(args[0]) : ""))
                return null;
            return Reflect.apply(target, thisArgument, args);
        },
    });
}
