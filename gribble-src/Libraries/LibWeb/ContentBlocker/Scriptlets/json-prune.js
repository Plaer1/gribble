// Copyright (c) 2026-present, the Ladybird developers.
// SPDX-License-Identifier: BSD-2-Clause
//
// json-prune(prunePaths, requiredPaths): removes space-separated property paths from objects returned by
// JSON.parse() and Response.prototype.json() when all required paths exist. "[]" and "*" match every element/key.
function ladybirdJsonPrune(rawPrunePaths, rawRequiredPaths) {
    rawPrunePaths = String(rawPrunePaths === undefined ? "" : rawPrunePaths);
    rawRequiredPaths = String(rawRequiredPaths === undefined ? "" : rawRequiredPaths);
    const prunePaths = rawPrunePaths.split(/ +/).filter(path => path !== "");
    const requiredPaths = rawRequiredPaths.split(/ +/).filter(path => path !== "");
    if (prunePaths.length === 0)
        return;
    const split = path => path.replace(/\[\]/g, ".[]").split(".").filter(part => part !== "");
    const visit = (root, parts, callback) => {
        if (root === null || typeof root !== "object")
            return false;
        const [head, ...rest] = parts;
        const keys = head === "[]" || head === "*" ? Object.keys(root) : (Object.hasOwn(root, head) ? [head] : []);
        let found = false;
        for (const key of keys) {
            if (rest.length === 0) {
                callback(root, key);
                found = true;
            } else if (visit(root[key], rest, callback)) {
                found = true;
            }
        }
        return found;
    };
    const prune = object => {
        if (object === null || typeof object !== "object")
            return object;
        for (const path of requiredPaths) {
            if (!visit(object, split(path), () => {}))
                return object;
        }
        for (const path of prunePaths)
            visit(object, split(path), (owner, key) => { delete owner[key]; });
        return object;
    };
    const originalParse = JSON.parse;
    JSON.parse = new Proxy(originalParse, {
        apply(target, thisArgument, args) {
            return prune(Reflect.apply(target, thisArgument, args));
        },
    });
    if (typeof Response === "function" && Response.prototype && typeof Response.prototype.json === "function") {
        const originalJson = Response.prototype.json;
        Response.prototype.json = new Proxy(originalJson, {
            apply(target, thisArgument, args) {
                return Reflect.apply(target, thisArgument, args).then(prune);
            },
        });
    }
}
