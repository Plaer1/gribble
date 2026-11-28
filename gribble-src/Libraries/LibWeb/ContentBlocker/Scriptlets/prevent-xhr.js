// Copyright (c) 2026-present, the Ladybird developers.
// SPDX-License-Identifier: BSD-2-Clause
//
// Bounded literal subset of uBO's untrusted prevent-xhr/no-xhr-if: matching asynchronous or
// synchronous XMLHttpRequests complete with its safe empty response and do not reach the network.
// Unsupported patterns are inert. No page-provided response body is evaluated or returned.
function ladybirdPreventXhr(propsToMatch) {
    // Capture the mutable main-world intrinsics used by matching before page scripts run.
    const stringIncludes = Function.call.bind(String.prototype.includes);
    const stringCharCodeAt = Function.call.bind(String.prototype.charCodeAt);
    const mapGet = Function.call.bind(Map.prototype.get);
    const mapSet = Function.call.bind(Map.prototype.set);
    if (arguments.length !== 1 || typeof propsToMatch !== "string" || propsToMatch.length === 0 || propsToMatch.length > 512)
        return;
    if (/[\u0000-\u001f\u007f]/.test(propsToMatch))
        return;

    const predicates = [];
    const tokens = propsToMatch.trim().split(/\s+/);
    if (tokens.length > 4)
        return;
    for (const token of tokens) {
        let property = "url";
        let value = token;
        if (token.startsWith("url:")) {
            value = token.slice(4);
        } else if (token.startsWith("method:")) {
            property = "method";
            value = token.slice(7);
        } else if (stringIncludes(token, ":")) {
            return;
        }
        if (value.length === 0 || value.length > 256 || value.startsWith("!"))
            return;
        const regexStart = value.startsWith("/");
        const regexEnd = value.lastIndexOf("/");
        if (regexStart && regexEnd > 0) {
            const flags = value.slice(regexEnd + 1);
            if (flags !== "" && flags !== "i")
                return;
            const body = value.slice(1, regexEnd);
            if (body.length === 0)
                return;

            // Keep only regexes that are exactly equivalent to a bounded OR of literal
            // substring checks. There are no quantifiers, groups, classes, anchors, or
            // backtracking constructs in this grammar.
            const alternatives = [];
            let alternative = "";
            let decodedCharacters = 0;
            for (let index = 0; index < body.length; ++index) {
                let character = body[index];
                if (character === "|") {
                    if (alternative.length === 0 || alternatives.length >= 15)
                        return;
                    alternatives.push(alternative);
                    alternative = "";
                    continue;
                }
                if (character === "\\") {
                    if (++index >= body.length)
                        return;
                    character = body[index];
                    if (!stringIncludes("\\/.*+?()[]{}^$|-", character))
                        return;
                } else if (!/[A-Za-z0-9_:-]/.test(character)) {
                    return;
                }
                if (stringCharCodeAt(character, 0) > 0x7f)
                    return;
                alternative += character;
                if (++decodedCharacters > 256)
                    return;
            }
            if (alternative.length === 0)
                return;
            alternatives.push(alternative);
            predicates.push([property, alternatives, flags === "i", true]);
        } else {
            // Existing literal substring behavior remains unchanged. A slash-prefixed value
            // with a malformed regex suffix is rejected rather than treated as a rule.
            if (regexStart && regexEnd > 0)
                return;
            if (stringIncludes(value, "*"))
                return;
            predicates.push([property, [value], false, false]);
        }
    }
    if (predicates.length === 0)
        return;

    const toDOMString = value => {
        if (typeof value === "symbol")
            throw new TypeError("A Symbol cannot be converted to a DOMString");
        return String(value);
    };
    const toUSVString = value => {
        const string = toDOMString(value);
        let result = "";
        for (let index = 0; index < string.length; ++index) {
            const codeUnit = stringCharCodeAt(string, index);
            if (codeUnit >= 0xd800 && codeUnit <= 0xdbff) {
                const next = stringCharCodeAt(string, index + 1);
                if (next >= 0xdc00 && next <= 0xdfff) {
                    result += string[index] + string[index + 1];
                    ++index;
                } else {
                    result += "\ufffd";
                }
            } else if (codeUnit >= 0xdc00 && codeUnit <= 0xdfff) {
                result += "\ufffd";
            } else {
                result += string[index];
            }
        }
        return result;
    };

    const Constructor = window.XMLHttpRequest;
    if (typeof Constructor !== "function")
        return;
    const prototype = Constructor.prototype;
    const stateKey = Symbol.for("ladybird.prevent-xhr.state");
    const existingRegistrar = prototype[stateKey];
    if (typeof existingRegistrar === "function") {
        existingRegistrar(predicates);
        return;
    }
    if (existingRegistrar !== undefined)
        return;

    // Keep native methods and rule contents closure-private. The discoverable
    // function can only add validated suppression predicates; it cannot inspect,
    // remove, or replace the private state. This is not protection from a page
    // that replaces the main-world XHR prototype methods themselves.
    const maximumRuleGroups = 1024;
    const maximumPredicateCharacters = 65536;
    const makeRegexNode = () => ({ edges: new Map(), failure: 0, outputLink: -1, outputs: [], processedScanToken: 0 });
    const compileRegexAutomaton = regexPredicates => {
        const nodes = [makeRegexNode()];
        for (const predicate of regexPredicates) {
            for (const alternative of predicate.alternatives) {
                let current = 0;
                for (let index = 0; index < alternative.length; ++index) {
                    let code = stringCharCodeAt(alternative, index);
                    if (predicate.ignoreAsciiCase && code >= 0x41 && code <= 0x5a)
                        code += 0x20;
                    let next = mapGet(nodes[current].edges, code);
                    if (next === undefined) {
                        next = nodes.length;
                        mapSet(nodes[current].edges, code, next);
                        nodes.push(makeRegexNode());
                    }
                    current = next;
                }
                nodes[current].outputs.push({ predicate_id: predicate.id, property: predicate.property, ignore_ascii_case: predicate.ignoreAsciiCase });
            }
        }

        const pending = [];
        for (const child of nodes[0].edges.values()) {
            nodes[child].failure = 0;
            nodes[child].outputLink = -1;
            pending.push(child);
        }
        for (let offset = 0; offset < pending.length; ++offset) {
            const current = pending[offset];
            for (const [code, child] of nodes[current].edges) {
                let fallback = nodes[current].failure;
                let matching = mapGet(nodes[fallback].edges, code);
                while (fallback !== 0 && matching === undefined) {
                    fallback = nodes[fallback].failure;
                    matching = mapGet(nodes[fallback].edges, code);
                }
                nodes[child].failure = matching !== undefined && matching !== child ? matching : 0;
                const failure = nodes[child].failure;
                nodes[child].outputLink = nodes[failure].outputs.length !== 0 ? failure : nodes[failure].outputLink;
                pending.push(child);
            }
        }
        return nodes;
    };

    const state = {
        rules: [],
        predicateCharacters: 0,
        regexPredicates: [],
        regexNodes: [makeRegexNode()],
        regexMatches: new Uint32Array(0),
        matchEpoch: 0,
        scanToken: 0,
        instances: new WeakMap(),
        instanceAccessors: new WeakMap(),
        native: {
            open: prototype.open,
            send: prototype.send,
            abort: prototype.abort,
            setRequestHeader: prototype.setRequestHeader,
            overrideMimeType: prototype.overrideMimeType,
            getResponseHeader: prototype.getResponseHeader,
            getAllResponseHeaders: prototype.getAllResponseHeaders,
            responseType: Object.getOwnPropertyDescriptor(prototype, "responseType"),
            properties: Object.fromEntries(["readyState", "status", "statusText", "responseURL", "response", "responseText", "responseXML"].map(name => [name, Object.getOwnPropertyDescriptor(prototype, name)])),
        },
    };
    const registerPredicates = candidate => {
        try {
            if (!Array.isArray(candidate) || candidate.length === 0 || candidate.length > 4 || state.rules.length >= maximumRuleGroups)
                return false;
            const copied = [];
            const addedRegexPredicates = [];
            let addedCharacters = 0;
            for (let index = 0; index < candidate.length; ++index) {
                const predicate = candidate[index];
                if (!Array.isArray(predicate) || predicate.length !== 4)
                    return false;
                const property = predicate[0];
                const alternatives = predicate[1];
                const ignoreAsciiCase = predicate[2];
                const isRegex = predicate[3];
                if ((property !== "url" && property !== "method") || !Array.isArray(alternatives) || alternatives.length === 0 || alternatives.length > 16 || typeof ignoreAsciiCase !== "boolean" || typeof isRegex !== "boolean" || (!isRegex && (alternatives.length !== 1 || ignoreAsciiCase)))
                    return false;
                const copiedAlternatives = [];
                for (const value of alternatives) {
                    if (typeof value !== "string" || value.length === 0 || value.length > 256 || /[\u0000-\u001f\u007f]/.test(value) || (isRegex && /[^\x20-\x7e]/.test(value)))
                        return false;
                    addedCharacters += value.length;
                    copiedAlternatives.push(value);
                }
                let regexPredicateId = -1;
                if (isRegex) {
                    regexPredicateId = state.regexPredicates.length + addedRegexPredicates.length;
                    addedRegexPredicates.push({ id: regexPredicateId, property, alternatives: copiedAlternatives, ignoreAsciiCase });
                }
                copied.push([property, copiedAlternatives, ignoreAsciiCase, isRegex, regexPredicateId]);
            }
            if (state.predicateCharacters + addedCharacters > maximumPredicateCharacters)
                return false;

            // Publish only after the bounded replacement matcher has been constructed.
            const regexPredicates = state.regexPredicates.concat(addedRegexPredicates);
            const regexNodes = compileRegexAutomaton(regexPredicates);
            const regexMatches = new Uint32Array(regexPredicates.length);
            state.rules.push(copied);
            state.predicateCharacters += addedCharacters;
            state.regexPredicates = regexPredicates;
            state.regexNodes = regexNodes;
            state.regexMatches = regexMatches;
            return true;
        } catch {
            return false;
        }
    };
    const scanRegexAutomaton = (haystack, property, ignoreAsciiCase, epoch, scanToken) => {
        const nodes = state.regexNodes;
        let current = 0;
        for (let index = 0; index < haystack.length; ++index) {
            let code = stringCharCodeAt(haystack, index);
            if (code > 0x7f) {
                current = 0;
                continue;
            }
            if (ignoreAsciiCase && code >= 0x41 && code <= 0x5a)
                code += 0x20;
            let next = mapGet(nodes[current].edges, code);
            while (current !== 0 && next === undefined) {
                current = nodes[current].failure;
                next = mapGet(nodes[current].edges, code);
            }
            current = next === undefined ? 0 : next;

            let outputNode = nodes[current].outputs.length !== 0 ? current : nodes[current].outputLink;
            while (outputNode !== -1 && nodes[outputNode].processedScanToken !== scanToken) {
                const output = nodes[outputNode];
                output.processedScanToken = scanToken;
                for (const match of output.outputs) {
                    if (match.property === property && match.ignore_ascii_case === ignoreAsciiCase)
                        state.regexMatches[match.predicate_id] = epoch;
                }
                outputNode = output.outputLink;
            }
        }
    };
    const matchesPredicates = (rules, url, method) => {
        if (state.matchEpoch === 0xffffffff) {
            state.regexMatches.fill(0);
            state.matchEpoch = 0;
        }
        const epoch = ++state.matchEpoch;
        if (state.regexPredicates.length !== 0) {
            const scan = (haystack, property, ignoreAsciiCase) => {
                if (state.scanToken === 0xffffffff) {
                    for (const node of state.regexNodes)
                        node.processedScanToken = 0;
                    state.scanToken = 0;
                }
                scanRegexAutomaton(haystack, property, ignoreAsciiCase, epoch, ++state.scanToken);
            };
            scan(url, "url", false);
            scan(url, "url", true);
            scan(method, "method", false);
            scan(method, "method", true);
        }
        for (const rule of rules) {
            let matches = true;
            for (const [property, alternatives, , isRegex, regexPredicateId] of rule) {
                if (isRegex) {
                    if (state.regexMatches[regexPredicateId] !== epoch) {
                        matches = false;
                        break;
                    }
                } else if (!stringIncludes(property === "url" ? url : method, alternatives[0])) {
                    matches = false;
                    break;
                }
            }
            if (matches)
                return true;
        }
        return false;
    };
    if (!registerPredicates(predicates))
        return;
    Object.defineProperty(prototype, stateKey, { value: registerPredicates, writable: false, configurable: false });

        const native = state.native;
        const propertyNames = Object.keys(native.properties);
        const accessorNames = [...propertyNames, "responseType"];
        const ensureInstanceAccessors = xhr => {
            const prior = state.instanceAccessors.get(xhr);
            if (prior && accessorNames.every(name => Object.getOwnPropertyDescriptor(xhr, name)?.get === prior[name]))
                return true;
            if (!Object.isExtensible(xhr) || accessorNames.some(name => Object.hasOwn(xhr, name)))
                return false;

            const installed = [];
            const accessors = {};
            try {
                for (const name of propertyNames) {
                    const descriptor = native.properties[name];
                    if (!descriptor || typeof descriptor.get !== "function")
                        throw new TypeError("unsupported native XHR property shape");
                    const getter = function() {
                        const current = state.instances.get(this);
                        if (current?.synthetic && Object.hasOwn(current.synthetic, name)) {
                            if (name === "responseText" && current.responseType !== "" && current.responseType !== "text")
                                throw new DOMException("responseText is unavailable for this responseType", "InvalidStateError");
                            return current.synthetic[name];
                        }
                        return Reflect.apply(descriptor.get, this, []);
                    };
                    Object.defineProperty(xhr, name, {
                        configurable: true,
                        enumerable: descriptor.enumerable,
                        get: getter,
                    });
                    installed.push(name);
                    accessors[name] = getter;
                }

                const responseTypeDescriptor = native.responseType;
                if (!responseTypeDescriptor?.get || !responseTypeDescriptor?.set)
                    throw new TypeError("unsupported native XHR responseType property shape");
                const responseTypeGetter = function() { return Reflect.apply(responseTypeDescriptor.get, this, []); };
                Object.defineProperty(xhr, "responseType", {
                    configurable: true,
                    enumerable: responseTypeDescriptor.enumerable,
                    get: responseTypeGetter,
                    set(value) {
                        const current = state.instances.get(this);
                        if (current?.sent)
                            throw new DOMException("The response type cannot change after send", "InvalidStateError");
                        return Reflect.apply(responseTypeDescriptor.set, this, [value]);
                    },
                });
                installed.push("responseType");
                accessors.responseType = responseTypeGetter;
                state.instanceAccessors.set(xhr, accessors);
                return true;
            } catch {
                for (const name of installed)
                    delete xhr[name];
                return false;
            }
        };
        state.scheduleTask ||= window.setTimeout.bind(window);

        prototype.open = new Proxy(native.open, {
            apply(target, thisArgument, args) {
                // Convert Web IDL string arguments exactly once before changing
                // instance state. This covers URL/String objects without running
                // author conversion hooks twice, and preserves old state if a
                // conversion throws.
                const openArgs = args.slice();
                let method;
                let url;
                if (args.length >= 2) {
                    method = toDOMString(args[0]);
                    url = toUSVString(args[1]);
                    openArgs[0] = method;
                    openArgs[1] = url;
                    for (const index of [3, 4]) {
                        if (args.length > index && args[index] !== undefined && args[index] !== null)
                            openArgs[index] = toDOMString(args[index]);
                    }
                }
                let responseURL = url;
                if (typeof url === "string") {
                    try {
                        const resolved = new URL(url, document.baseURI);
                        resolved.hash = "";
                        responseURL = resolved.href;
                    } catch {
                        // Native open remains authoritative for URL validity.
                    }
                }
                const previousRecord = state.instances.get(thisArgument);
                let previousReadyState;
                if (previousRecord) {
                    try {
                        previousReadyState = Reflect.apply(native.properties.readyState.get, thisArgument, []);
                    } catch {
                    }
                }
                state.instances.delete(thisArgument);
                let record;
                if (typeof method === "string" && typeof url === "string") {
                    const rules = state.rules.slice();
                    if (matchesPredicates(rules, url, method)) {
                        // Install the provisional record before native open(): its synchronous
                        // OPENED/readystatechange event can reenter send().
                        record = {
                            rules,
                            method,
                            async: args.length < 3 || args[2] === undefined || Boolean(args[2]),
                            url,
                            responseURL,
                            sent: false,
                            aborted: false,
                            completed: false,
                            accessorsReady: false,
                            synthetic: null,
                        };
                        state.instances.set(thisArgument, record);
                    }
                }
                try {
                    const result = Reflect.apply(target, thisArgument, openArgs);
                    if (record && state.instances.get(thisArgument) === record)
                        record.accessorsReady = ensureInstanceAccessors(thisArgument);
                    return result;
                } catch (error) {
                    if (state.instances.get(thisArgument) === record) {
                        let currentReadyState;
                        try {
                            currentReadyState = Reflect.apply(native.properties.readyState.get, thisArgument, []);
                        } catch {
                        }
                        if (previousRecord && currentReadyState === previousReadyState)
                            state.instances.set(thisArgument, previousRecord);
                        else
                            state.instances.delete(thisArgument);
                    }
                    throw error;
                }
            },
        });

        prototype.send = new Proxy(native.send, {
            apply(target, thisArgument, args) {
                const record = state.instances.get(thisArgument);
                if (record?.sent)
                    throw new DOMException("The request has already been sent", "InvalidStateError");
                if (!record || thisArgument.readyState !== thisArgument.OPENED || record.aborted)
                    return Reflect.apply(target, thisArgument, args);
                if (!record.accessorsReady)
                    record.accessorsReady = ensureInstanceAccessors(thisArgument);
                if (!record.accessorsReady)
                    throw new DOMException("The matched request cannot be represented safely", "NetworkError");

                let responseType;
                let response = "";
                let responseText = "";
                let responseXML = null;
                let contentType = "text/plain";
                try {
                    responseType = thisArgument.responseType;
                    switch (responseType) {
                    case "":
                    case "text":
                        break;
                    case "json":
                        response = {};
                        responseText = "{}";
                        contentType = "application/json";
                        break;
                    case "arraybuffer":
                        response = new ArrayBuffer(0);
                        contentType = "application/octet-stream";
                        break;
                    case "blob":
                        response = new Blob([]);
                        contentType = "application/octet-stream";
                        break;
                    case "document": {
                        const document = new DOMParser().parseFromString("", "text/html");
                        response = document;
                        responseXML = document;
                        contentType = "text/html";
                        break;
                    }
                    default:
                        throw new DOMException("The matched request has an unsupported responseType", "NetworkError");
                    }
                } catch (error) {
                    if (error instanceof DOMException && error.name === "NetworkError")
                        throw error;
                    throw new DOMException("The matched request response cannot be represented safely", "NetworkError");
                }

                record.sent = true;
                record.responseType = responseType;
                const async = record.async;
                record.synthetic = {
                    readyState: async ? thisArgument.OPENED : thisArgument.DONE,
                    status: async ? 0 : 200,
                    statusText: async ? "" : "OK",
                    responseURL: record.responseURL,
                    response,
                    responseText,
                    responseXML,
                    headers: {
                        date: new Date().toUTCString(),
                        "content-type": contentType,
                        // XHR.getResponseHeader() returns a ByteString; keep every
                        // synthetic header value string-valued, including length.
                        "content-length": String(responseText.length),
                    },
                };
                record.completed = !async;
                if (!async)
                    return undefined;

                const dispatch = type => thisArgument.dispatchEvent(new Event(type));
                state.scheduleTask(() => {
                    if (state.instances.get(thisArgument) !== record || record.aborted)
                        return;
                    record.synthetic.readyState = thisArgument.HEADERS_RECEIVED;
                    record.synthetic.status = 200;
                    record.synthetic.statusText = "OK";
                    dispatch("readystatechange");
                    if (record.aborted || state.instances.get(thisArgument) !== record)
                        return;
                    record.synthetic.readyState = thisArgument.LOADING;
                    dispatch("readystatechange");
                    if (record.aborted || state.instances.get(thisArgument) !== record)
                        return;
                    record.synthetic.readyState = thisArgument.DONE;
                    dispatch("readystatechange");
                    if (record.aborted || state.instances.get(thisArgument) !== record)
                        return;
                    record.completed = true;
                    dispatch("load");
                    if (!record.aborted && state.instances.get(thisArgument) === record)
                        dispatch("loadend");
                }, 0);
                return undefined;
            },
        });

        prototype.abort = new Proxy(native.abort, {
            apply(target, thisArgument, args) {
                const record = state.instances.get(thisArgument);
                if (!record || !record.sent)
                    return Reflect.apply(target, thisArgument, args);
                if (record.aborted)
                    return undefined;
                if (record.completed)
                    return undefined;
                record.aborted = true;
                record.synthetic = {
                    readyState: thisArgument.DONE,
                    status: 0,
                    statusText: "",
                    responseURL: "",
                    response: null,
                    responseText: "",
                    responseXML: null,
                    headers: {},
                };
                thisArgument.dispatchEvent(new Event("readystatechange"));
                if (state.instances.get(thisArgument) === record) {
                    thisArgument.dispatchEvent(new Event("abort"));
                    thisArgument.dispatchEvent(new Event("loadend"));
                    record.synthetic.readyState = thisArgument.UNSENT;
                    record.completed = true;
                }
                return undefined;
            },
        });

        prototype.setRequestHeader = new Proxy(native.setRequestHeader, {
            apply(target, thisArgument, args) {
                const record = state.instances.get(thisArgument);
                if (record?.sent)
                    throw new DOMException("The request is no longer open for headers", "InvalidStateError");
                return Reflect.apply(target, thisArgument, args);
            },
        });
        prototype.overrideMimeType = new Proxy(native.overrideMimeType, {
            apply(target, thisArgument, args) {
                const record = state.instances.get(thisArgument);
                if (record?.sent)
                    throw new DOMException("The request is no longer open for MIME overrides", "InvalidStateError");
                return Reflect.apply(target, thisArgument, args);
            },
        });
        prototype.getResponseHeader = new Proxy(native.getResponseHeader, {
            apply(target, thisArgument, args) {
                const record = state.instances.get(thisArgument);
                if (!record?.synthetic || thisArgument.readyState < thisArgument.HEADERS_RECEIVED)
                    return Reflect.apply(target, thisArgument, args);
                const value = record.synthetic.headers[String(args[0]).toLowerCase()];
                return value === undefined || value === "" ? null : value;
            },
        });
        prototype.getAllResponseHeaders = new Proxy(native.getAllResponseHeaders, {
            apply(target, thisArgument, args) {
                const record = state.instances.get(thisArgument);
                if (!record?.synthetic || thisArgument.readyState < thisArgument.HEADERS_RECEIVED)
                    return Reflect.apply(target, thisArgument, args);
                const headers = Object.entries(record.synthetic.headers)
                    .filter(([, value]) => value !== "")
                    .map(([name, value]) => `${name}: ${value}`);
                if (headers.length !== 0)
                    headers.push("");
                return headers.join("\r\n");
            },
        });
}
