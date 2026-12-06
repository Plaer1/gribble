// Copyright (c) 2026-present, the Ladybird developers.
// SPDX-License-Identifier: BSD-2-Clause
//
// no-fetch-if(conditions): answers matching fetch() calls with an empty successful response instead of
// performing them. Conditions are space-separated "url:needle", "method:needle" pairs or a bare URL needle.
function ladybirdNoFetchIf(conditions) {
    conditions = String(conditions === undefined ? "" : conditions);
    if (typeof fetch !== "function")
        return;
    const tests = [];
    for (const condition of conditions.split(/\s+/).filter(part => part !== "")) {
        const colon = condition.indexOf(":");
        const key = colon > 0 && /^[a-zA-Z]+$/.test(condition.slice(0, colon)) ? condition.slice(0, colon) : "url";
        const value = key === "url" && colon <= 0 ? condition : condition.slice(colon + 1);
        tests.push([key, ladybirdPattern(value)]);
    }
    if (tests.length === 0)
        tests.push(["url", () => true]);
    const originalFetch = fetch;
    window.fetch = new Proxy(originalFetch, {
        apply(target, thisArgument, args) {
            const [resource, init] = args;
            const details = {
                url: resource instanceof Request ? resource.url : String(resource),
                method: (init && init.method) || (resource instanceof Request ? resource.method : "GET"),
            };
            if (tests.every(([key, test]) => test(details[key] === undefined ? "" : details[key])))
                return Promise.resolve(new Response("", { status: 200, statusText: "OK" }));
            return Reflect.apply(target, thisArgument, args);
        },
    });
}
