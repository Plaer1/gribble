// Copyright (c) 2026-present, the Ladybird developers.
// SPDX-License-Identifier: BSD-2-Clause
//
// prevent-addEventListener(type, handler): ignores addEventListener() calls whose type and handler text match.
function ladybirdPreventAddEventListener(type, handler) {
    const matchesType = ladybirdPattern(type);
    const matchesHandler = ladybirdPattern(handler);
    const original = EventTarget.prototype.addEventListener;
    EventTarget.prototype.addEventListener = new Proxy(original, {
        apply(target, thisArgument, args) {
            const [eventType, listener] = args;
            let listenerText = "";
            try {
                listenerText = typeof listener === "function" ? String(listener) : (listener && typeof listener.handleEvent === "function" ? String(listener.handleEvent) : String(listener));
            } catch {
            }
            if (matchesType(String(eventType)) && matchesHandler(listenerText))
                return undefined;
            return Reflect.apply(target, thisArgument, args);
        },
    });
}
