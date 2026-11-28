/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Base64.h>
#include <AK/HashMap.h>
#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonParser.h>
#include <AK/JsonValue.h>
#include <AK/NeverDestroyed.h>
#include <LibGC/Heap.h>
#include <LibGC/Root.h>
#include <LibGC/Weak.h>
#include <LibJS/Runtime/Error.h>
#include <LibJS/Runtime/ExecutionContext.h>
#include <LibJS/Runtime/NativeFunction.h>
#include <LibJS/Runtime/PrimitiveString.h>
#include <LibJS/Runtime/VM.h>
#include <LibWeb/Bindings/HostDefined.h>
#include <LibWeb/Bindings/Intrinsics.h>
#include <LibWeb/Bindings/MainThreadVM.h>
#include <LibWeb/Bindings/PrincipalHostDefined.h>
#include <LibWeb/Bindings/Wrappable.h>
#include <LibWeb/Bindings/WrapperWorld.h>
#include <LibWeb/Customization/ScriptWorld.h>
#include <LibWeb/DOM/Document.h>
#include <LibWeb/DOM/DocumentLoading.h>
#include <LibWeb/XML/XMLDocumentBuilder.h>
#include <LibWeb/DOM/MutationObserver.h>
#include <LibWeb/DOM/XMLDocument.h>
#include <LibWeb/HTML/HTMLDocument.h>
#include <LibWeb/HTML/Parser/HTMLParser.h>
#include <LibWeb/HTML/Parser/HTMLEncodingDetection.h>
#include <LibWeb/HTML/Parser/ParserScriptingMode.h>
#include <LibWebCommon/MimeSniff/MimeType.h>
#include <LibTextCodec/Decoder.h>
#include <LibURL/Parser.h>
#include <LibWeb/DOM/Node.h>
#include <LibWeb/HTML/BrowsingContext.h>
#include <LibWeb/HTML/LocalNavigable.h>
#include <LibWeb/HTML/Scripting/ClassicScript.h>
#include <LibWeb/HTML/Scripting/Environments.h>
#include <LibWeb/HTML/Window.h>
#include <LibWeb/HTML/WindowProxy.h>
#include <LibWeb/Page/Page.h>
#include <LibWeb/WebIDL/AbstractOperations.h>
#include <LibWeb/WebIDL/CallbackType.h>

namespace Web::Customization {

GC_DEFINE_ALLOCATOR(ScriptWorld);

static constexpr size_t maximum_gm_request_payload_bytes = 16 * 1024 * 1024;
static constexpr size_t maximum_gm_operation_bytes = 64;
static constexpr size_t maximum_gm_requires = 256;

// Live worlds that received a GM capability token, keyed by that token. Entries are weak so a
// world that becomes unreachable without an explicit detach cannot be resurrected by a message.
static HashMap<String, GC::Weak<ScriptWorld>>& gm_worlds()
{
    static NeverDestroyed<HashMap<String, GC::Weak<ScriptWorld>>> worlds;
    return *worlds;
}

static u64 next_gm_request_id()
{
    static u64 next_id = 0;
    return ++next_id;
}

// The GM prelude runs inside the isolated world before any @require or userscript source. It receives
// one native primitive that forwards requests to the browser; the primitive is removed from the
// global object before userscript code can observe it. Every API family is only defined when the
// approved @grant list names it, and the browser independently re-checks each forwarded operation.
static constexpr auto gm_prelude_source = R"~~~((function () {
"use strict";
const g = globalThis;
const native = g.__ladybirdGMNative;
const data = JSON.parse(g.__ladybirdGMData);
delete g.__ladybirdGMNative;
delete g.__ladybirdGMData;
const grants = new Set(data.grants || []);
const has = (...names) => names.some(name => grants.has(name));
const unsafeWindowObject = has("unsafeWindow") ? native("unsafeWindow", "") : undefined;
const installationRevision = Number(data.revision || 0);
const values = new Map(Object.entries(g.__ladybirdGMValues || {}));
delete g.__ladybirdGMValues;
const committedValues = new Map(values);
const valueChangeOriginId = String(data.valueChangeOriginId || "");
const installationIncarnation = String(data.installationIncarnation || "");
const resources = data.resources || {};
const resourceNames = new Set(Object.keys(resources));
// Resource blobs belong to this document's environment, just like script-created object URLs.
// Cache by resource name so repeated calls in this world return one URL per declared resource.
const resourceBlobURLs = new Map();
const pending = new Map();
// A mutation unit is either one legacy/modern single-key call or one bulk call.
// Each key has its own FIFO. A batch is dispatched only when it is at the head
// of every key queue it touches, so overlapping operations preserve invocation
// order while independent keys retain the legacy ability to progress separately.
const valueMutationUnits = [];
const valueMutationQueuesByKey = new Map();
const valueMutationsByRequestId = new Map();
const pendingValueMutationCountsByKey = new Map();
const maximumPendingValueWrites = 1024;
const maximumPendingValueWritesPerKey = 128;
const maximumValueKeyBytes = 1024;
const maximumStoredValueBytes = 1024 * 1024;
const maximumPendingValueWriteBytes = 4 * 1024 * 1024;
let pendingValueWriteCount = 0;
let pendingValueWriteBytes = 0;
let valueMutationPumpRunning = false;
let valueMutationPumpSuspended = 0;
let revoked = false;
const utf8Encoder = new TextEncoder();
const xhrs = new Map();
const xhrResponseTypes = new Map();
const xhrReadyStates = new Map();
const xhrAbortRequests = new Set();
const xhrTerminalCallbacks = new Set();
const downloads = new Map();
const openedTabs = new Map();
const valueListeners = new Map();
const valueNotificationQueue = [];
let notifyingValueChanges = false;
const menuCommands = new Map();
const ownedNodes = new Set();
const maximumOwnedNodes = 1024;
const pendingOwnedNodeObservers = new Map();
const ownedTimeouts = new Set();
const notificationCancellers = new Set();
const clearOwnedTimeout = clearTimeout.bind(globalThis);
let nextListenerId = 1;
let nextMenuId = 1;
const send = (operation, payload) => {
    if (revoked)
        throw new Error("GM capabilities were revoked");
    return native(operation, JSON.stringify(payload === undefined ? {} : payload));
};
const awaitResponse = requestId => new Promise((resolve, reject) => {
    if (revoked) {
        reject(new Error("GM capabilities were revoked"));
        return;
    }
    if (pending.has(requestId)) {
        reject(new Error("Duplicate pending GM request ID"));
        return;
    }
    pending.set(requestId, { resolve, reject });
});
const request = (operation, payload) => {
    try {
        return awaitResponse(send(operation, payload));
    } catch (error) {
        return Promise.reject(error);
    }
};
const revokeGMState = () => {
    if (revoked)
        return;
    revoked = true;
    const error = new Error("GM capabilities were revoked");
    for (const entry of pending.values())
        entry.reject(error);
    pending.clear();
    for (const unit of valueMutationUnits) {
        if (unit.reject)
            unit.reject(error);
    }
    valueMutationUnits.length = 0;
    valueMutationQueuesByKey.clear();
    valueMutationsByRequestId.clear();
    pendingValueMutationCountsByKey.clear();
    pendingValueWriteCount = 0;
    pendingValueWriteBytes = 0;
    for (const details of xhrs.values()) {
        if (details.__ladybirdSettle)
            details.__ladybirdSettle("error", error);
    }
    xhrs.clear();
    xhrResponseTypes.clear();
    xhrReadyStates.clear();
    xhrAbortRequests.clear();
    xhrTerminalCallbacks.clear();
    for (const details of downloads.values()) {
        if (details.__ladybirdSettle)
            details.__ladybirdSettle("error", error);
    }
    downloads.clear();
    for (const handle of openedTabs.values())
        handle.closed = true;
    openedTabs.clear();
    valueListeners.clear();
    menuCommands.clear();
    for (const observer of pendingOwnedNodeObservers.values())
        disconnectOwnedObserver(observer);
    pendingOwnedNodeObservers.clear();
    for (const timeout of ownedTimeouts)
        clearOwnedTimeout(timeout);
    ownedTimeouts.clear();
    for (const cancel of [...notificationCancellers])
        cancel();
    notificationCancellers.clear();
    for (const node of [...ownedNodes])
        node.remove();
    ownedNodes.clear();
    values.clear();
    committedValues.clear();
    // Resource accessors may have been deliberately shared with the page while unsafeWindow
    // was granted. Drop the payload as well as making those accessors inert, so a later call
    // cannot recover bytes from a revoked installation.
    for (const name of Object.keys(resources))
        delete resources[name];
    resourceNames.clear();
    // Do not revoke these URLs here: callers may already have assigned them to DOM nodes.
    // The Blob URL store removes document-environment entries at document unload.
    resourceBlobURLs.clear();
};
const decodeStored = (stored, fallback) => {
    if (stored === undefined)
        return fallback;
    try {
        return JSON.parse(stored);
    } catch {
        return fallback;
    }
};
const encodeValue = value => {
    const text = JSON.stringify(value);
    if (text === undefined)
        throw new TypeError("GM values must be JSON-serializable");
    return text;
};
const dispatchValueListenerChange = (key, oldStored, newStored, remote) => {
    for (const listener of [...valueListeners.values()]) {
        if (listener.key !== key)
            continue;
        try {
            listener.callback(key, decodeStored(oldStored, undefined), decodeStored(newStored, undefined), remote);
        } catch (error) {
            try { console.error(error); } catch (_) { }
        }
    }
};
const notifyValueListeners = (key, oldStored, newStored, remote) => {
    valueNotificationQueue.push({ key, oldStored, newStored, remote });
    if (notifyingValueChanges)
        return;
    notifyingValueChanges = true;
    try {
        while (valueNotificationQueue.length && !revoked) {
            const change = valueNotificationQueue.shift();
            dispatchValueListenerChange(change.key, change.oldStored, change.newStored, change.remote);
        }
    } finally {
        notifyingValueChanges = false;
        if (revoked)
            valueNotificationQueue.length = 0;
    }
};
const base64ToBytes = base64 => {
    const binary = atob(base64 || "");
    const bytes = new Uint8Array(binary.length);
    for (let i = 0; i < binary.length; ++i)
        bytes[i] = binary.charCodeAt(i);
    return bytes;
};
const bytesToBase64 = bytes => {
    let binary = "";
    for (let i = 0; i < bytes.length; i += 0x8000)
        binary += String.fromCharCode.apply(null, bytes.subarray(i, i + 0x8000));
    return btoa(binary);
};
const absoluteURL = url => String(new URL(String(url), document.baseURI));
const ownNode = node => {
    if (revoked)
        throw new Error("GM capabilities were revoked");
    if (ownedNodes.size >= maximumOwnedNodes)
        throw new RangeError("This userscript exceeded its owned DOM node limit");
    native("trackOwnedNode", "", node);
    ownedNodes.add(node);
};
const disconnectOwnedObserver = observer => {
    observer.disconnect();
    native("untrackOwnedObserver", "", observer);
};
const appendWhenPossible = node => {
    if (revoked || !ownedNodes.has(node))
        return;
    const parent = document.head || document.documentElement;
    if (parent) {
        parent.appendChild(node);
        return;
    }
    const observer = new MutationObserver(() => {
        if (revoked || !ownedNodes.has(node)) {
            disconnectOwnedObserver(observer);
            pendingOwnedNodeObservers.delete(node);
            return;
        }
        const target = document.head || document.documentElement;
        if (!target)
            return;
        disconnectOwnedObserver(observer);
        pendingOwnedNodeObservers.delete(node);
        target.appendChild(node);
    });
    pendingOwnedNodeObservers.set(node, observer);
    native("trackOwnedObserver", "", observer);
    observer.observe(document, { childList: true, subtree: true });
};

const setValue = (key, value) => {
    key = String(key);
    const stored = encodeValue(value);
    return queueValueMutations([{ key, value: stored }], false);
};
const deleteValue = key => {
    return queueValueMutations([{ key: String(key), value: undefined }], false);
};
const setValueAsync = (key, value) => {
    key = String(key);
    const stored = encodeValue(value);
    return queueValueMutations([{ key, value: stored }], true);
};
const deleteValueAsync = key => {
    try {
        return queueValueMutations([{ key: String(key), value: undefined }], true);
    } catch (error) {
        return Promise.reject(error);
    }
};
const requestMutationUnit = unit => {
    if (!unit.isBulk) {
        const entry = unit.entries[0];
        return send(entry.value === undefined ? "deleteValue" : "setValue", entry.value === undefined ? { key: entry.key } : { key: entry.key, value: entry.value });
    }
    const is_delete = unit.entries[0].value === undefined;
    const entries = unit.entries.map(entry => is_delete
        ? { key: entry.key }
        : { key: entry.key, dataBase64: bytesToBase64(utf8Encoder.encode(entry.value)) });
    return send(is_delete ? "deleteValues" : "setValues", { entries });
};
const sendNextValueMutation = () => {
    if (revoked || valueMutationPumpRunning || valueMutationPumpSuspended > 0)
        return;
    valueMutationPumpRunning = true;
    try {
        // A unit is eligible only if it heads every key queue it touches. No
        // partial locks are acquired, so batches cannot deadlock one another.
        while (!revoked) {
            const unit = valueMutationUnits.find(candidate => !candidate.inFlight &&
                candidate.entries.every(entry => valueMutationQueuesByKey.get(entry.key)?.[0] === candidate));
            if (!unit)
                break;
            unit.inFlight = true;
            try {
                const requestId = requestMutationUnit(unit);
                unit.requestId = requestId;
                valueMutationsByRequestId.set(String(requestId), unit);
            } catch (error) {
                finishValueMutation(unit, false, error);
            }
        }
    } finally {
        valueMutationPumpRunning = false;
    }
};
const queueValueMutations = (inputEntries, awaitCommit, isBulk = false) => {
    if (revoked) {
        const error = new Error("GM capabilities were revoked");
        if (awaitCommit)
            return Promise.reject(error);
        throw error;
    }
    if (!inputEntries || typeof inputEntries[Symbol.iterator] !== "function")
        throw new TypeError("GM value batch requires an iterable");
    const entries = [];
    const seen = new Set();
    let retainedBytes = 64;
    for (const input of inputEntries) {
        if (entries.length >= maximumPendingValueWrites)
            throw new RangeError("GM value batch exceeds the bounded entry limit");
        const key = String(input.key);
        if (key.length === 0 || utf8Encoder.encode(key).byteLength > maximumValueKeyBytes)
            throw new RangeError("GM value key is empty or exceeds the 1 KiB limit");
        if (seen.has(key))
            throw new TypeError("GM value batch contains duplicate keys");
        seen.add(key);
        const value = input.value;
        const valueBytes = value === undefined ? 0 : utf8Encoder.encode(value).byteLength;
        if (valueBytes > maximumStoredValueBytes)
            throw new RangeError("GM value exceeds the 1 MiB limit");
        retainedBytes += utf8Encoder.encode(key).byteLength + valueBytes + 64;
        if (retainedBytes > maximumPendingValueWriteBytes)
            throw new RangeError("Pending GM value writes exceed the bounded queue byte limit");
        entries.push({ key, value });
    }
    if (entries.length === 0)
        return awaitCommit ? Promise.resolve() : undefined;
    for (const entry of entries) {
        if ((pendingValueMutationCountsByKey.get(entry.key) || 0) >= maximumPendingValueWritesPerKey)
            throw new RangeError("Pending GM value writes exceed the per-key queue limit");
    }
    if (pendingValueWriteCount + entries.length > maximumPendingValueWrites || pendingValueWriteBytes + retainedBytes > maximumPendingValueWriteBytes)
        throw new RangeError("Pending GM value writes exceed the bounded queue limit");

    const previousVisibleValues = entries.map(entry => values.get(entry.key));
    const unit = { entries, retainedBytes, isBulk, requestId: undefined, inFlight: false, resolve: undefined, reject: undefined, reportFailure: !awaitCommit };
    if (awaitCommit) {
        unit.promise = new Promise((resolve, reject) => {
            unit.resolve = resolve;
            unit.reject = reject;
        });
    }
    valueMutationUnits.push(unit);
    for (const entry of entries) {
        let queue = valueMutationQueuesByKey.get(entry.key);
        if (!queue) {
            queue = [];
            valueMutationQueuesByKey.set(entry.key, queue);
        }
        queue.push(unit);
    }
    pendingValueWriteCount += entries.length;
    pendingValueWriteBytes += retainedBytes;
    for (const entry of entries)
        pendingValueMutationCountsByKey.set(entry.key, (pendingValueMutationCountsByKey.get(entry.key) || 0) + 1);
    for (const entry of entries) {
        if (entry.value === undefined)
            values.delete(entry.key);
        else
            values.set(entry.key, entry.value);
    }
    // The full optimistic unit and queue position are visible before callbacks can reenter.
    ++valueMutationPumpSuspended;
    try {
        for (let index = 0; index < entries.length; ++index) {
            const entry = entries[index];
            const nextValue = entry.value;
            if (previousVisibleValues[index] !== nextValue)
                notifyValueListeners(entry.key, previousVisibleValues[index], nextValue, false);
        }
    } finally {
        --valueMutationPumpSuspended;
    }
    sendNextValueMutation();
    return unit.promise;
};
const latestPendingValueForKey = key => {
    const queue = valueMutationQueuesByKey.get(key);
    if (queue && queue.length)
        return { found: true, value: queue[queue.length - 1].entries.find(entry => entry.key === key).value };
    return { found: false, value: undefined };
};
const finishValueMutation = (unit, succeeded, error) => {
    if (!unit.inFlight || !valueMutationUnits.includes(unit))
        return;
    if (!unit.entries.every(entry => valueMutationQueuesByKey.get(entry.key)?.[0] === unit))
        return;
    valueMutationUnits.splice(valueMutationUnits.indexOf(unit), 1);
    for (const entry of unit.entries) {
        const queue = valueMutationQueuesByKey.get(entry.key);
        queue.shift();
        if (queue.length === 0)
            valueMutationQueuesByKey.delete(entry.key);
    }
    pendingValueWriteCount -= unit.entries.length;
    pendingValueWriteBytes -= unit.retainedBytes;
    const previousValues = unit.entries.map(entry => values.get(entry.key));
    if (succeeded) {
        for (const entry of unit.entries) {
            if (entry.value === undefined)
                committedValues.delete(entry.key);
            else
                committedValues.set(entry.key, entry.value);
        }
    } else {
        if (unit.reject)
            unit.reject(error instanceof Error ? error : new Error(String(error || "GM value write failed")));
        else if (unit.reportFailure) {
            try { console.error(error || "GM value write failed"); } catch (_) { }
        }
    }
    for (const entry of unit.entries) {
        const remaining = (pendingValueMutationCountsByKey.get(entry.key) || 1) - 1;
        if (remaining === 0)
            pendingValueMutationCountsByKey.delete(entry.key);
        else
            pendingValueMutationCountsByKey.set(entry.key, remaining);
        const pending = latestPendingValueForKey(entry.key);
        const visible = pending.found ? pending.value : committedValues.get(entry.key);
        if (visible === undefined)
            values.delete(entry.key);
        else
            values.set(entry.key, visible);
    }
    ++valueMutationPumpSuspended;
    try {
        for (let index = 0; index < unit.entries.length; ++index) {
            const entry = unit.entries[index];
            const nextValue = values.get(entry.key);
            if (previousValues[index] !== nextValue)
                notifyValueListeners(entry.key, previousValues[index], nextValue, false);
        }
    } finally {
        --valueMutationPumpSuspended;
    }
    if (unit.resolve)
        unit.resolve();
    sendNextValueMutation();
};

const makeResponse = (details, message, type) => {
    const contentType = String(message.contentType || "");
    const mimeType = contentType.split(";", 1)[0].trim().toLowerCase();
    const isXmlMimeType = mimeType === "text/xml" || mimeType === "application/xml" || mimeType.endsWith("+xml");
    const parseNativeResponseDocument = message => {
        // DOMParser binds its document URL to the requesting document. XHR documents instead
        // use the browser-brokered response URL and decode the original response bytes.
        return native("parseXhrDocument", message.body, {
            contentType,
            finalUrl: String(message.finalUrl || ""),
        });
    };
    const decodeResponseText = (bytes, contentType) => {
        const charset = /(?:^|;)\s*charset\s*=\s*(?:"([^"]*)"|'([^']*)'|([^;\s]*))/i.exec(contentType);
        const label = charset ? (charset[1] || charset[2] || charset[3]) : "utf-8";
        try {
            return new TextDecoder(label).decode(bytes);
        } catch {
            // XHR falls back to UTF-8 when its declared encoding label is unsupported.
            return new TextDecoder("utf-8").decode(bytes);
        }
    };
    const responseTextIsAvailable = type === "" || type === "text";
    const response = {
        readyState: message.readyState ?? 4,
        status: message.status ?? 0,
        statusText: message.statusText ?? "",
        finalUrl: message.finalUrl ?? "",
        responseHeaders: message.responseHeaders ?? "",
        loaded: message.loaded ?? 0,
        total: message.total ?? 0,
        lengthComputable: (message.total ?? 0) > 0,
        context: details.context,
        response: responseTextIsAvailable ? "" : null,
        responseText: responseTextIsAvailable ? "" : null,
        responseXML: null,
    };
    if (message.body !== undefined) {
        const bytes = base64ToBytes(message.body);
        const text = responseTextIsAvailable
            ? decodeResponseText(bytes, contentType)
            : type === "json" ? new TextDecoder("utf-8").decode(bytes) : null;
        if (responseTextIsAvailable)
            response.responseText = text;
        if (type === "arraybuffer")
            response.response = bytes.buffer;
        else if (type === "blob")
            response.response = new Blob([bytes], { type: message.contentType || "" });
        else if (type === "json") {
            try {
                // XHR's JSON response parses UTF-8 bytes; HTTP charset applies to text responses.
                response.response = JSON.parse(text);
            } catch {
                // XHR's JSON response is null when the body cannot be parsed.
                response.response = null;
            }
        } else if (type === "document") {
            const parsedDocument = (mimeType === "text/html" || isXmlMimeType)
                ? parseNativeResponseDocument(message)
                : null;
            response.response = parsedDocument;
            if (isXmlMimeType && parsedDocument)
                response.responseXML = parsedDocument;
        } else if (type === "" && isXmlMimeType) {
            response.response = text;
            response.responseXML = parseNativeResponseDocument(message);
        } else
            response.response = text;
    }
    if (message.error !== undefined)
        response.error = message.error;
    return response;
};

const xmlHttpRequest = details => {
    if (!details || details.url === undefined)
        throw new TypeError("GM_xmlhttpRequest requires a url");
    const responseType = String(details.responseType || "").toLowerCase();
    const payload = {
        method: String(details.method || "GET").toUpperCase(),
        url: absoluteURL(details.url),
        headers: {},
        timeout: Number(details.timeout) > 0 ? Number(details.timeout) : 0,
        anonymous: !!details.anonymous,
    };
    for (const [name, value] of Object.entries(details.headers || {}))
        payload.headers[String(name)] = String(value);
    const body = details.data;
    if (body !== undefined && body !== null) {
        if (typeof body === "string")
            payload.body = bytesToBase64(new TextEncoder().encode(body));
        else if (body instanceof ArrayBuffer)
            payload.body = bytesToBase64(new Uint8Array(body));
        else if (ArrayBuffer.isView(body))
            payload.body = bytesToBase64(new Uint8Array(body.buffer, body.byteOffset, body.byteLength));
        else if (body instanceof URLSearchParams) {
            payload.body = bytesToBase64(new TextEncoder().encode(body.toString()));
            if (!Object.keys(payload.headers).some(name => name.toLowerCase() === "content-type"))
                payload.headers["Content-Type"] = "application/x-www-form-urlencoded;charset=UTF-8";
        } else
            payload.body = bytesToBase64(new TextEncoder().encode(String(body)));
    }
    const id = send("xhr", payload);
    xhrs.set(id, details);
    xhrResponseTypes.set(id, responseType);
    // The broker's loadstart notification carries state 1 asynchronously. Record state 0 here
    // so an immediate queued response is still recognized as the initial transition.
    xhrReadyStates.set(id, 0);
    return {
        abort() {
            if (revoked || !xhrs.has(id) || xhrAbortRequests.has(id) || (xhrReadyStates.get(id) || 0) >= 4)
                return;
            xhrAbortRequests.add(id);
            try {
                send("xhrAbort", { requestId: id });
            } catch {
                // Revocation settles the Promise and clears the local request state.
                xhrAbortRequests.delete(id);
            }
        },
    };
};

const reportXhrCallbackError = error => {
    try { console.error(error); } catch { }
};
const handleXhrEvent = message => {
    const details = xhrs.get(message.requestId);
    if (!details)
        return;
    const terminal = message.event === "load" || message.event === "error" || message.event === "timeout" || message.event === "abort";
    // An abort requested by userscript code wins over nonterminal notifications that were already
    // queued for delivery. The final abort event below is still processed normally.
    if (!terminal && xhrAbortRequests.has(message.requestId))
        return;
    if (xhrTerminalCallbacks.has(message.requestId))
        return;
    if (terminal)
        xhrTerminalCallbacks.add(message.requestId);
    const response = makeResponse(details, message, xhrResponseTypes.get(message.requestId) || "");
    const readyState = Number(message.readyState);
    if (Number.isInteger(readyState) && xhrReadyStates.get(message.requestId) !== readyState) {
        xhrReadyStates.set(message.requestId, readyState);
        if (typeof details.onreadystatechange === "function") {
            try {
                details.onreadystatechange.call(details, response);
            } catch (error) {
                reportXhrCallbackError(error);
            }
        }
    }
    // A readystatechange callback can synchronously abort or revoke the live request. The
    // current state transition has already been delivered; do not follow it with a stale
    // progress/loadstart event. Terminal responses are already complete and continue below.
    if (revoked || xhrs.get(message.requestId) !== details) {
        if (terminal) {
            xhrResponseTypes.delete(message.requestId);
            xhrReadyStates.delete(message.requestId);
            xhrAbortRequests.delete(message.requestId);
            xhrTerminalCallbacks.delete(message.requestId);
        }
        return;
    }
    if (!terminal && xhrAbortRequests.has(message.requestId))
        return;
    // Claim a completed request after its state-change callback. Revocation during that callback
    // can still reject the Promise and suppress the remaining callbacks; once claimed, a callback
    // cannot make revoke/abort settle the completed operation a second time.
    if (terminal)
        xhrs.delete(message.requestId);
    const handler = details["on" + message.event];
    if (typeof handler === "function") {
        try {
            handler.call(details, response);
        } catch (error) {
            reportXhrCallbackError(error);
        }
    }
    if (terminal) {
        if (typeof details.onloadend === "function") {
            try {
                details.onloadend.call(details, response);
            } catch (error) {
                reportXhrCallbackError(error);
            }
        }
        xhrResponseTypes.delete(message.requestId);
        xhrReadyStates.delete(message.requestId);
        xhrAbortRequests.delete(message.requestId);
        xhrTerminalCallbacks.delete(message.requestId);
        if (details.__ladybirdSettle)
            details.__ladybirdSettle(message.event, response);
    }
};

const download = (detailsOrUrl, name) => {
    const details = typeof detailsOrUrl === "object" && detailsOrUrl !== null ? detailsOrUrl : { url: detailsOrUrl, name };
    if (details.url === undefined)
        throw new TypeError("GM_download requires a url");
    const id = send("download", { url: absoluteURL(details.url), name: String(details.name || "") });
    downloads.set(id, details);
    return {
        abort() {
            send("downloadAbort", { requestId: id });
        },
    };
};

const handleDownloadEvent = message => {
    const details = downloads.get(message.requestId);
    if (!details)
        return;
    const handler = details["on" + message.event];
    if (typeof handler === "function") {
        try {
            handler.call(details, { error: message.error, details: message.details, loaded: message.loaded, total: message.total });
        } catch (error) {
            console.error(error);
        }
    }
    if (message.event !== "progress") {
        downloads.delete(message.requestId);
        if (details.__ladybirdSettle)
            details.__ladybirdSettle(message.event, message);
    }
};

native("dispatcher", "", messageText => {
    const message = JSON.parse(messageText);
    if (revoked && message.type !== "revoke")
        return;
    switch (message.type) {
    case "response": {
        // A refused xmlHttpRequest/download surfaces as that operation's error event.
        if (!message.ok && xhrs.has(message.requestId)) {
            handleXhrEvent({ type: "xhr", requestId: message.requestId, event: "error", readyState: 4, status: 0, error: message.error });
            return;
        }
        if (!message.ok && downloads.has(message.requestId)) {
            handleDownloadEvent({ type: "download", requestId: message.requestId, event: "error", error: message.error });
            return;
        }
        const valueMutation = valueMutationsByRequestId.get(String(message.requestId));
        if (valueMutation) {
            valueMutationsByRequestId.delete(String(message.requestId));
            valueMutation.requestId = undefined;
            finishValueMutation(valueMutation, !!message.ok, message.ok ? undefined : new Error(message.error || "GM value write failed"));
            return;
        }
        const entry = pending.get(message.requestId);
        if (!entry)
            return;
        pending.delete(message.requestId);
        if (message.ok)
            entry.resolve(message.result);
        else
            entry.reject(new Error(message.error || "GM operation failed"));
        return;
    }
    case "value-changed": {
        if (Number(message.revision) !== installationRevision || String(message.installationIncarnation || "") !== installationIncarnation)
            return;
        if (valueChangeOriginId !== "" && String(message.originId || "") === valueChangeOriginId && message.originRequestId !== undefined)
            return;
        const key = String(message.key);
        const old = committedValues.get(key);
        const next = message.value === null ? undefined : String(message.value);
        if (next === undefined)
            committedValues.delete(key);
        else
            committedValues.set(key, next);
        if (!pendingValueMutationCountsByKey.has(key)) {
            if (next === undefined)
                values.delete(key);
            else
                values.set(key, next);
        }
        if (old !== next)
            notifyValueListeners(key, old, next, true);
        return;
    }
    case "value-changed-batch": {
        if (Number(message.revision) !== installationRevision || String(message.installationIncarnation || "") !== installationIncarnation)
            return;
        if (valueChangeOriginId !== "" && String(message.originId || "") === valueChangeOriginId && message.originRequestId !== undefined)
            return;
        if (!Array.isArray(message.changes) || message.changes.length > maximumPendingValueWrites)
            return;
        const parsedChanges = [];
        const seen = new Set();
        for (const change of message.changes) {
            if (!change || typeof change !== "object" || typeof change.key !== "string" || (change.value !== null && typeof change.value !== "string") || seen.has(change.key))
                return;
            seen.add(change.key);
            parsedChanges.push({ key: change.key, value: change.value === null ? undefined : change.value });
        }
        const listenerChanges = [];
        for (const change of parsedChanges) {
            const oldCommitted = committedValues.get(change.key);
            if (change.value === undefined)
                committedValues.delete(change.key);
            else
                committedValues.set(change.key, change.value);
            if (!pendingValueMutationCountsByKey.has(change.key)) {
                const oldVisible = values.get(change.key);
                if (change.value === undefined)
                    values.delete(change.key);
                else
                    values.set(change.key, change.value);
                if (oldCommitted !== change.value)
                    listenerChanges.push({ key: change.key, oldValue: oldCommitted, newValue: change.value });
            } else if (oldCommitted !== change.value) {
                listenerChanges.push({ key: change.key, oldValue: oldCommitted, newValue: change.value });
            }
        }
        // Apply every committed/visible key before any sibling listener can inspect the cache.
        for (const change of listenerChanges)
            notifyValueListeners(change.key, change.oldValue, change.newValue, true);
        return;
    }
    case "tab-closed": {
        const handle = openedTabs.get(String(message.handleId));
        if (!handle || handle.closed)
            return;
        handle.closed = true;
        openedTabs.delete(String(message.handleId));
        try {
            if (typeof handle.onclose === "function")
                handle.onclose();
        } catch (error) {
            console.error(error);
        }
        return;
    }
    case "revoke":
        if (String(message.installationIncarnation || "") !== installationIncarnation)
            return;
        revokeGMState();
        return;
    case "menu": {
        const command = menuCommands.get(String(message.id));
        if (command) {
            try {
                command.callback.call(g, new MouseEvent("click"));
            } catch (error) {
                console.error(error);
            }
        }
        return;
    }
    case "xhr":
        handleXhrEvent(message);
        return;
    case "download":
        handleDownloadEvent(message);
        return;
    }
});

const info = Object.freeze({
    ...data.info,
    script: Object.freeze({ ...(data.info?.script || {}) }),
});
const define = (name, value) => Object.defineProperty(g, name, { value, writable: false, enumerable: false, configurable: false });
const GM = {};
GM.info = info;
define("GM_info", info);
if (has("unsafeWindow"))
    define("unsafeWindow", unsafeWindowObject);
define("GM_log", (...args) => console.log(`[${info.script.name || "userscript"}]`, ...args));

const getValue = (key, fallback) => revoked ? fallback : decodeStored(values.get(String(key)), fallback);
const listValues = () => revoked ? [] : [...values.keys()];
const getValues = keysOrDefaults => {
        const result = {};
        if (revoked)
            return result;
        if (Array.isArray(keysOrDefaults)) {
            for (const key of keysOrDefaults) {
                if (values.has(String(key)))
                    result[key] = getValue(key);
            }
        } else {
            for (const [key, fallback] of Object.entries(keysOrDefaults || {}))
                result[key] = getValue(key, fallback);
        }
        return result;
    };
if (has("GM_getValue"))
    define("GM_getValue", getValue);
if (has("GM.getValue"))
    GM.getValue = async (key, fallback) => getValue(key, fallback);
if (has("GM_listValues"))
    define("GM_listValues", listValues);
if (has("GM.listValues"))
    GM.listValues = async () => listValues();
if (has("GM_getValues"))
    define("GM_getValues", getValues);
if (has("GM.getValues"))
    GM.getValues = async keysOrDefaults => getValues(keysOrDefaults);
const addValueChangeListener = (key, callback) => {
        if (revoked)
            throw new Error("GM capabilities were revoked");
        if (typeof callback !== "function")
            throw new TypeError("GM_addValueChangeListener requires a callback");
        const id = nextListenerId++;
        valueListeners.set(id, { key: String(key), callback });
        return id;
    };
const removeValueChangeListener = id => valueListeners.delete(id);
if (has("GM_addValueChangeListener"))
    define("GM_addValueChangeListener", addValueChangeListener);
if (has("GM.removeValueChangeListener"))
    GM.removeValueChangeListener = async id => removeValueChangeListener(id);
if (has("GM_removeValueChangeListener"))
    define("GM_removeValueChangeListener", removeValueChangeListener);
if (has("GM.addValueChangeListener"))
    GM.addValueChangeListener = async (key, callback) => addValueChangeListener(key, callback);
if (has("GM_getTab")) {
    define("GM_getTab", callback => {
        if (callback !== undefined && typeof callback !== "function")
            throw new TypeError("GM_getTab callback must be a function");
        request("getTab", {}).then(tab => {
            if (typeof callback === "function")
                callback(tab);
        }).catch(error => console.error(error));
    });
}
if (has("GM.getTab"))
    GM.getTab = async () => request("getTab", {});
if (has("GM_getTabs")) {
    define("GM_getTabs", callback => {
        if (typeof callback !== "function")
            throw new TypeError("GM_getTabs callback must be a function");
        request("getTabs", {}).then(tabs => callback(tabs)).catch(error => console.error(error));
    });
}
if (has("GM.getTabs"))
    GM.getTabs = async () => request("getTabs", {});
if (has("GM_saveTab")) {
    define("GM_saveTab", tab => {
        if (!tab || typeof tab !== "object" || Array.isArray(tab))
            throw new TypeError("GM_saveTab requires an object");
        request("saveTab", { tab }).catch(error => console.error(error));
    });
}
if (has("GM.saveTab"))
    GM.saveTab = async tab => request("saveTab", { tab }).then(() => undefined);
if (has("GM_setValue")) {
    define("GM_setValue", (key, value) => {
        setValue(key, value);
    });
}
if (has("GM_setValues")) {
    define("GM_setValues", object => {
        const entries = [];
        const source = Object(object || {});
        for (const key in source) {
            if (!Object.prototype.hasOwnProperty.call(source, key))
                continue;
            if (entries.length >= maximumPendingValueWrites)
                throw new RangeError("GM value batch exceeds the bounded entry limit");
            entries.push({ key, value: encodeValue(source[key]) });
        }
        queueValueMutations(entries, false, true);
    });
}
if (has("GM.setValue")) {
    GM.setValue = (key, value) => {
        try {
            return setValueAsync(key, value);
        } catch (error) {
            return Promise.reject(error);
        }
    };
}
if (has("GM.setValues")) {
    GM.setValues = object => {
        try {
            const entries = [];
            const source = Object(object || {});
            for (const key in source) {
                if (!Object.prototype.hasOwnProperty.call(source, key))
                    continue;
                if (entries.length >= maximumPendingValueWrites)
                    throw new RangeError("GM value batch exceeds the bounded entry limit");
                entries.push({ key, value: encodeValue(source[key]) });
            }
            return queueValueMutations(entries, true, true);
        } catch (error) {
            return Promise.reject(error);
        }
    };
}
if (has("GM_deleteValue")) {
    define("GM_deleteValue", key => {
        deleteValue(key);
    });
}
if (has("GM_deleteValues")) {
    define("GM_deleteValues", keys => {
        keys = keys || [];
        if (keys == null || typeof keys[Symbol.iterator] !== "function")
            throw new TypeError("GM_deleteValues requires an iterable of keys");
        const entries = [];
        for (const key of keys) {
            if (entries.length >= maximumPendingValueWrites)
                throw new RangeError("GM value batch exceeds the bounded entry limit");
            entries.push({ key: String(key), value: undefined });
        }
        queueValueMutations(entries, false, true);
    });
}
if (has("GM.deleteValue"))
    GM.deleteValue = key => deleteValueAsync(key);
if (has("GM.deleteValues"))
    GM.deleteValues = keys => {
        try {
            keys = keys || [];
            if (!Array.isArray(keys))
                throw new TypeError("GM.deleteValues requires an array of keys");
            const entries = [];
            for (const key of keys) {
                if (entries.length >= maximumPendingValueWrites)
                    throw new RangeError("GM value batch exceeds the bounded entry limit");
                entries.push({ key: String(key), value: undefined });
            }
            return queueValueMutations(entries, true, true);
        } catch (error) {
            return Promise.reject(error);
        }
    };
const resourceText = name => {
    if (revoked)
        return null;
    const resourceName = String(name);
    const resource = resourceNames.has(resourceName) ? resources[resourceName] : null;
    return resource ? new TextDecoder().decode(base64ToBytes(resource.body)) : null;
};
const resourceURL = (name, isBlobUrl) => {
    if (revoked)
        return null;
    const resourceName = String(name);
    const resource = resourceNames.has(resourceName) ? resources[resourceName] : null;
    if (!resource)
        return null;
    if (isBlobUrl === false)
        return `data:${resource.contentType || "application/octet-stream"};base64,${resource.body}`;
    if (resourceBlobURLs.has(resourceName))
        return resourceBlobURLs.get(resourceName);
    const blob = new Blob([base64ToBytes(resource.body)], { type: resource.contentType || "application/octet-stream" });
    const url = URL.createObjectURL(blob);
    resourceBlobURLs.set(resourceName, url);
    return url;
};
if (has("GM_getResourceText"))
    define("GM_getResourceText", resourceText);
if (has("GM.getResourceText"))
    GM.getResourceText = async name => resourceText(name);
if (has("GM_getResourceURL"))
    define("GM_getResourceURL", (name, isBlobUrl) => resourceURL(name, isBlobUrl));
if (has("GM.getResourceUrl"))
    GM.getResourceUrl = async (name, isBlobUrl) => resourceURL(name, isBlobUrl);
if (has("GM.getResourceURL"))
    GM.getResourceURL = async (name, isBlobUrl) => resourceURL(name, isBlobUrl);
if (has("GM_addStyle", "GM.addStyle")) {
    const addStyle = css => {
        if (revoked)
            throw new Error("GM capabilities were revoked");
        const style = document.createElement("style");
        style.textContent = String(css);
        ownNode(style);
        appendWhenPossible(style);
        return style;
    };
    if (has("GM_addStyle"))
        define("GM_addStyle", addStyle);
    if (has("GM.addStyle"))
        GM.addStyle = css => addStyle(css);
}
if (has("GM_addElement", "GM.addElement")) {
    const addElement = (...args) => {
        if (revoked)
            throw new Error("GM capabilities were revoked");
        const parent = typeof args[0] === "string" ? null : args.shift();
        const [tagName, attributes] = args;
        const element = document.createElement(String(tagName));
        ownNode(element);
        for (const [name, value] of Object.entries(attributes || {})) {
            if (name === "textContent")
                element.textContent = String(value);
            else
                element.setAttribute(name, String(value));
        }
        if (parent)
            parent.appendChild(element);
        else if (document.head && !["script", "style", "link", "meta"].includes(element.localName) && document.body)
            document.body.appendChild(element);
        else
            appendWhenPossible(element);
        return element;
    };
    if (has("GM_addElement"))
        define("GM_addElement", addElement);
    if (has("GM.addElement"))
        GM.addElement = (...args) => addElement(...args);
}
if (has("GM_setClipboard", "GM.setClipboard")) {
    const clipboardPayload = (text, info) => {
        let format = "text";
        let mimeType;
        if (typeof info === "string") {
            format = info;
        } else if (info !== null && typeof info === "object") {
            if (Object.hasOwn(info, "type")) {
                format = info.type;
            } else if (Object.hasOwn(info, "mimetype")) {
                format = info.mimetype === "text/html" ? "html" : info.mimetype === "text/plain" ? "text" : null;
            }
            if (Object.hasOwn(info, "mimetype"))
                mimeType = info.mimetype;
        } else if (info !== undefined) {
            throw new TypeError("GM_setClipboard format must be text, html, or a format object");
        }

        const expectedMimeType = format === "text" || format === "text/plain"
            ? "text/plain"
            : format === "html" || format === "text/html"
                ? "text/html"
                : null;
        if (!expectedMimeType || (mimeType !== undefined && mimeType !== expectedMimeType))
            throw new TypeError("GM_setClipboard supports only text/plain and text/html");
        return { data: String(text), mimeType: expectedMimeType };
    };
    const setClipboard = (text, info) => send("setClipboard", clipboardPayload(text, info));
    define("GM_setClipboard", (text, type) => {
        setClipboard(text, type);
    });
    GM.setClipboard = (text, type) => {
        let payload;
        try {
            payload = clipboardPayload(text, type);
        } catch (error) {
            return Promise.reject(error);
        }
        return request("setClipboard", payload).then(() => undefined);
    };
}
if (has("GM_openInTab", "GM.openInTab")) {
    const makeTabHandle = handleId => {
        const state = { closed: false, onclose: null, closePending: false };
        const tab = {};
        Object.defineProperties(tab, {
            closed: { enumerable: true, get: () => state.closed },
            onclose: { enumerable: true, get: () => state.onclose, set: callback => { state.onclose = callback; } },
            close: { enumerable: true, value: () => {
                if (state.closed || state.closePending)
                    return;
                state.closePending = true;
                awaitResponse(send("closeTab", { handleId })).then(() => {
                    state.closePending = false;
                }, error => {
                    state.closePending = false;
                    console.error(error);
                });
            } },
        });
        openedTabs.set(String(handleId), state);
        return { state, tab };
    };
    const openInTab = (url, options) => {
        // Legacy APIs accept openInBackground as a boolean; modern options accept `active`.
        // `loadInBackground` is the inverse fallback when `active` was not supplied. Do not
        // apply `!undefined` before the defaulting step: that turns an omitted option into true.
        const active = typeof options === "boolean"
            ? !options
            : typeof options?.active === "boolean"
                ? options.active
                : typeof options?.loadInBackground === "boolean"
                    ? !options.loadInBackground
                    : true;
        const id = send("openInTab", { url: absoluteURL(url), active: active !== false });
        const { state, tab } = makeTabHandle(id);
        const completion = awaitResponse(id);
        completion.catch(() => {
            if (state.closed)
                return;
            state.closed = true;
            openedTabs.delete(String(id));
        });
        return { id, tab, state, completion };
    };
    define("GM_openInTab", (url, options) => openInTab(url, options).tab);
    GM.openInTab = (url, options) => {
        const opened = openInTab(url, options);
        return opened.completion.then(() => opened.tab);
    };
}
if (has("GM_notification", "GM.notification")) {
    const notification = (detailsOrText, title, image, onclick) => {
        const details = typeof detailsOrText === "object" && detailsOrText !== null ? detailsOrText : { text: detailsOrText, title, image, onclick };
        if (revoked)
            return Promise.reject(new Error("GM capabilities were revoked"));
        let completeNotification = () => { };
        const notificationPromise = new Promise(resolve => {
            const host = document.createElement("div");
            ownNode(host);
            const root = host.attachShadow({ mode: "closed" });
            const box = document.createElement("div");
            box.setAttribute("role", "status");
            box.style.cssText = "position:fixed;right:16px;bottom:16px;z-index:2147483647;max-width:360px;padding:12px 14px;border-radius:8px;background:#1f2937;color:#f9fafb;font:13px/1.4 system-ui,sans-serif;box-shadow:0 4px 16px rgba(0,0,0,.35);cursor:pointer;";
            const heading = document.createElement("strong");
            heading.textContent = String(details.title || info.script.name || "Userscript");
            const body = document.createElement("div");
            body.textContent = String(details.text ?? "");
            box.append(heading, body);
            root.append(box);
            let finished = false;
            let timeoutId;
            const clearNotification = () => {
                if (timeoutId !== undefined) {
                    clearOwnedTimeout(timeoutId);
                    ownedTimeouts.delete(timeoutId);
                    timeoutId = undefined;
                }
                notificationCancellers.delete(cancelNotification);
                ownedNodes.delete(host);
                host.remove();
            };
            const cancelNotification = () => {
                if (finished)
                    return;
                finished = true;
                clearNotification();
                resolve(false);
            };
            notificationCancellers.add(cancelNotification);
            const finish = clicked => {
                if (finished)
                    return;
                finished = true;
                clearNotification();
                try {
                    if (clicked && typeof details.onclick === "function")
                        details.onclick();
                } catch (error) {
                    // Reporting must not break completion; page/user code may replace console.error.
                    try { console.error(error); } catch { }
                }
                try {
                    if (typeof details.ondone === "function")
                        details.ondone(clicked);
                } catch (error) {
                    try { console.error(error); } catch { }
                }
                resolve(clicked);
            };
            completeNotification = finish;
            // Clicks composed out of the closed shadow root reach this host listener. Keeping the
            // completion handler on the owned host also makes reentrant callback/revoke paths one-shot.
            host.addEventListener("click", () => finish(true));
            appendWhenPossible(host);
            if (finished || revoked)
                return;
            timeoutId = setTimeout(() => {
                ownedTimeouts.delete(timeoutId);
                finish(false);
            }, Number(details.timeout) > 0 ? Number(details.timeout) : 6000);
            ownedTimeouts.add(timeoutId);
        });
        // Preserve Ladybird's Promise<boolean> result while exposing the modern API's removal
        // operation. This is an additive handle method, not full reference return-type parity.
        notificationPromise.remove = () => {
            completeNotification(false);
            return Promise.resolve();
        };
        return notificationPromise;
    };
    define("GM_notification", (...args) => {
        notification(...args);
    });
    GM.notification = (...args) => notification(...args);
}
if (has("GM_registerMenuCommand", "GM.registerMenuCommand")) {
    const register = (name, callback, options) => {
        if (typeof callback !== "function")
            throw new TypeError("GM_registerMenuCommand requires a callback");
        const id = String(typeof options === "object" && options?.id !== undefined ? options.id : nextMenuId++);
        menuCommands.set(id, { callback });
        send("registerMenu", { id, name: String(name) });
        return id;
    };
    const unregister = id => {
        id = String(id);
        if (menuCommands.delete(id))
            send("unregisterMenu", { id });
    };
    define("GM_registerMenuCommand", register);
    define("GM_unregisterMenuCommand", unregister);
    GM.registerMenuCommand = async (name, callback, options) => register(name, callback, options);
    GM.unregisterMenuCommand = async id => unregister(id);
}
if (has("GM_xmlhttpRequest", "GM.xmlHttpRequest", "GM.xmlhttpRequest")) {
    define("GM_xmlhttpRequest", xmlHttpRequest);
    GM.xmlHttpRequest = details => {
        let control;
        let settled = false;
        let abortRequested = false;
        const promise = new Promise((resolve, reject) => {
            const wrapped = Object.assign(Object.create(null), details, {
                __ladybirdSettle(event, response) {
                    if (settled)
                        return;
                    settled = true;
                    if (event === "load")
                        resolve(response);
                    else
                        reject(response);
                },
            });
            control = xmlHttpRequest(wrapped);
        });
        promise.abort = () => {
            if (settled || abortRequested || !control)
                return;
            abortRequested = true;
            control.abort();
        };
        return promise;
    };
    GM.xmlhttpRequest = GM.xmlHttpRequest;
}
if (has("GM_download", "GM.download")) {
    define("GM_download", download);
    GM.download = (detailsOrUrl, name) => {
        let control;
        let settled = false;
        let abortRequested = false;
        const promise = new Promise((resolve, reject) => {
            const details = typeof detailsOrUrl === "object" && detailsOrUrl !== null ? { ...detailsOrUrl } : { url: detailsOrUrl, name };
            details.__ladybirdSettle = (event, message) => {
                if (settled)
                    return;
                settled = true;
                if (event === "load")
                    resolve(message);
                else
                    reject(message);
            };
            control = download(details);
        });
        promise.abort = () => {
            // The Promise executor runs before GM.download returns. The optional check also
            // makes abort harmless if argument validation rejected before creating a control.
            if (settled || abortRequested || !control)
                return;
            abortRequested = true;
            control.abort();
        };
        return promise;
    };
}
define("GM", Object.freeze(GM));
})();
)~~~"sv;

ScriptWorld::ScriptWorld(GC::Ref<DOM::Document> document, GC::Ref<HTML::Window> window, GC::Ref<JS::Realm> principal_realm, GC::Ref<Bindings::WrapperWorld> wrapper_world, NonnullOwnPtr<JS::ExecutionContext> execution_context)
    : m_document(document)
    , m_window(window)
    , m_principal_realm(principal_realm)
    , m_wrapper_world(wrapper_world)
    , m_realm(*execution_context->realm())
    , m_execution_context(move(execution_context))
{
}

ScriptWorld::~ScriptWorld() = default;

void ScriptWorld::visit_edges(Cell::Visitor& visitor)
{
    Base::visit_edges(visitor);
    visitor.visit(m_document);
    visitor.visit(m_window);
    visitor.visit(m_principal_realm);
    visitor.visit(m_wrapper_world);
    visitor.visit(m_realm);
    visitor.visit(m_gm_dispatcher);
    visitor.visit(m_gm_owned_nodes);
    visitor.visit(m_gm_owned_observers);
    m_execution_context->visit_edges(visitor);
}

WebIDL::ExceptionOr<GC::Ref<ScriptWorld>> ScriptWorld::create(DOM::Document& document)
{
    auto window = document.window();
    auto browsing_context = document.browsing_context();
    if (!document.is_fully_active() || !window || !browsing_context)
        return WebIDL::SimpleException { WebIDL::SimpleExceptionType::TypeError, "Cannot create a script world for an inactive document"_utf16 };

    auto wrapper_world = GC::Heap::the().allocate<Bindings::WrapperWorld>(Bindings::WrapperWorld::Type::Extension);
    wrapper_world->enable_mutation_observer_tracking();
    auto execution_context = Bindings::create_a_new_javascript_realm(
        Bindings::main_thread_vm(),
        HTML::CrossOriginIsolationMode::None,
        [&](JS::Realm& realm) -> GC::Ref<JS::Object> {
            return Bindings::create_global_object_wrapper(realm, GC::Ref { *window });
        },
        [&](JS::Realm& realm) -> GC::Ref<JS::Object> {
            return browsing_context->window_proxy_for(*wrapper_world, realm)->object();
        });

    auto& realm = *execution_context->realm();
    auto intrinsics = realm.create<Bindings::Intrinsics>(realm);
    realm.set_host_defined(realm.heap().allocate<Bindings::HostDefined>(intrinsics, *wrapper_world, window->principal_realm()));
    Bindings::cache_global_object_wrapper(realm);

    auto initialization = Bindings::initialize_window_web_interfaces(*window, realm);
    if (initialization.is_exception()) {
        wrapper_world->detach();
        return initialization.exception();
    }

    return GC::Heap::the().allocate<ScriptWorld>(document, *window, window->principal_realm(), *wrapper_world, move(execution_context));
}

ErrorOr<JS::Completion> ScriptWorld::run(Utf16View source)
{
    auto fail = [] { return Error::from_string_literal("Script world is detached or its document is no longer active"); };
    if (m_gm_api_revoked || m_wrapper_world->is_detached() || !m_document->is_fully_active() || m_document->window().ptr() != m_window.ptr())
        return fail();
    if (&m_window->associated_document() != m_document.ptr())
        return fail();
    auto navigable = m_document->navigable();
    if (!navigable || navigable->active_document().ptr() != m_document.ptr())
        return fail();

    auto filename = ByteString("userscript-world.js");
    auto script_result = HTML::ClassicScript::create_in_isolated_world(move(filename), source, m_document->relevant_settings_object(), *m_realm, m_document->base_url());
    if (script_result.is_error())
        return Error::from_string_literal("Could not create a script in the isolated world");
    return script_result.release_value()->run(HTML::ClassicScript::RethrowErrors::Yes);
}

ErrorOr<Vector<String>> ScriptWorld::install_gm_api(StringView installation_id, StringView gm_payload, ReadonlySpan<WireDocumentScriptStoredValue> stored_values)
{
    if (m_gm_installed)
        return Error::from_string_literal("GM API is already installed in this world");
    if (m_gm_api_revoked)
        return Error::from_string_literal("Cannot reinstall a revoked GM API in this world");
    if (m_wrapper_world->is_detached())
        return Error::from_string_literal("Cannot install GM API into a detached world");

    auto parsed = TRY(JsonParser::parse(gm_payload));
    if (!parsed.is_object())
        return Error::from_string_literal("GM payload must be an object");
    auto const& payload = parsed.as_object();
    auto token = payload.get_string("token"sv);
    auto data = payload.get_object("data"sv);
    if (!data.has_value())
        return Error::from_string_literal("GM payload has no data object");

    if (stored_values.size() > 10'000)
        return Error::from_string_literal("GM stored-value snapshot exceeds its entry limit");
    HashTable<String> stored_value_keys;
    size_t stored_value_bytes = 0;
    for (auto const& value : stored_values) {
        auto key_bytes = value.key.bytes().size();
        auto data_bytes = value.serialized_value.bytes().size();
        if (key_bytes == 0 || key_bytes > 1024 || data_bytes > 1024 * 1024
            || key_bytes + data_bytes > 16 * MiB - min(stored_value_bytes, 16 * MiB)
            || stored_value_keys.set(value.key) != AK::HashSetResult::InsertedNewEntry)
            return Error::from_string_literal("GM stored-value snapshot is invalid or oversized");
        stored_value_bytes += key_bytes + data_bytes;
    }

    Vector<String> require_sources;
    if (auto require_list = payload.get_array("requires"sv); require_list.has_value()) {
        if (require_list->size() > maximum_gm_requires)
            return Error::from_string_literal("GM payload lists too many @require sources");
        for (auto const& value : require_list->values()) {
            if (!value.is_string())
                return Error::from_string_literal("GM @require source must be a string");
            require_sources.append(value.as_string());
        }
    }

    m_gm_installed = true;
    m_gm_installation_id = TRY(String::from_utf8(installation_id));
    m_gm_installation_incarnation = data->get_string("installationIncarnation"sv).value_or(String {});
    if (token.has_value() && !token->is_empty()) {
        m_gm_token = *token;
        gm_worlds().remove_all_matching([](auto&, auto& weak) { return !weak; });
        gm_worlds().set(m_gm_token, GC::Weak<ScriptWorld> { *this });
    }

    auto& vm = m_realm->vm();
    // NB: Allocating functions and defining properties needs this world's realm to be current.
    vm.push_execution_context(*m_execution_context);
    auto native_behavior = GC::create_function<JS::ThrowCompletionOr<JS::Value>(JS::VM&)>(m_realm->heap(), GC::captures(GC::Weak<ScriptWorld> { *this }), [](GC::Weak<ScriptWorld>& world, JS::VM& vm) -> JS::ThrowCompletionOr<JS::Value> {
        if (!world || world->is_detached())
            return vm.throw_completion<JS::TypeError>("Userscript world is no longer active"_utf16);
        auto operation = TRY(vm.argument(0).to_utf16_string(vm)).to_utf8();
        if (operation == "parseXhrDocument"sv) {
            if (world->m_gm_api_revoked || world->m_gm_token.is_empty() || !vm.argument(2).is_object())
                return JS::js_null();

            constexpr size_t maximum_response_bytes = 16 * MiB;
            constexpr size_t maximum_base64_bytes = ((maximum_response_bytes + 2) / 3) * 4;
            auto body_base64 = TRY(vm.argument(1).to_utf16_string(vm)).to_utf8();
            if (body_base64.bytes().size() > maximum_base64_bytes)
                return JS::js_null();

            auto& metadata = vm.argument(2).as_object();
            auto content_type_value = TRY(metadata.get("contentType"_utf16_fly_string));
            auto final_url_value = TRY(metadata.get("finalUrl"_utf16_fly_string));
            if (!content_type_value.is_string() || !final_url_value.is_string())
                return JS::js_null();
            auto content_type = TRY(content_type_value.to_utf16_string(vm)).to_utf8();
            auto final_url_text = TRY(final_url_value.to_utf16_string(vm)).to_utf8();
            if (content_type.bytes().size() > 8192 || final_url_text.bytes().size() > 64 * 1024)
                return JS::js_null();

            auto final_url = URL::Parser::basic_parse(final_url_text.bytes_as_string_view());
            if (!final_url.has_value() || (final_url->scheme() != "http"sv && final_url->scheme() != "https"sv))
                return JS::js_null();
            auto final_mime = MimeSniff::MimeType::parse(content_type.bytes_as_string_view());
            if (!final_mime.has_value() || (!final_mime->is_html() && !final_mime->is_xml()))
                return JS::js_null();

            auto response_bytes = decode_base64(body_base64.bytes_as_string_view());
            if (response_bytes.is_error() || response_bytes.value().size() > maximum_response_bytes)
                return JS::js_null();

            Optional<StringView> final_encoding;
            if (auto charset = final_mime->parameters().find("charset"sv); charset != final_mime->parameters().end())
                final_encoding = TextCodec::get_standardized_encoding(charset->value);

            auto document = final_mime->is_html()
                ? DOM::Document::create(world->m_document->page(), GC::Ref { *world->m_window }, *final_url)
                : GC::Ref<DOM::Document> { DOM::XMLDocument::create(world->m_document->page(), GC::Ref { *world->m_window }, *final_url) };

            Optional<Utf16String> document_encoding;
            if (final_encoding.has_value())
                document_encoding = Utf16String::from_utf8(*final_encoding);

            if (final_mime->is_html()) {
                if (!document_encoding.has_value()) {
                    if (auto sniffed_encoding = HTML::run_prescan_byte_stream_algorithm(*document, response_bytes.value()); sniffed_encoding.has_value())
                        document_encoding = Utf16String::from_utf8(MUST(String::from_byte_string(sniffed_encoding.value())));
                }
                if (!document_encoding.has_value())
                    document_encoding = "UTF-8"_utf16;
                auto parser = HTML::HTMLParser::create_from_byte_string(*document, response_bytes.value(), HTML::ParserScriptingMode::Disabled, document_encoding->to_utf8());
                parser->run(*final_url);
                document->set_document_type(DOM::Document::Type::HTML);
            } else {
                // The XML byte parser honors the HTTP charset, BOM and XML declaration, and
                // reports malformed/unsupported encodings instead of returning parsererror DOMs.
                if (!build_xml_document(*document, response_bytes.value(), final_encoding, XMLScriptingSupport::Disabled))
                    return JS::js_null();
                if (!document_encoding.has_value()) {
                    if (auto xml_encoding = HTML::get_an_xml_encoding(response_bytes.value()); xml_encoding.has_value()) {
                        if (auto standardized = TextCodec::get_standardized_encoding(StringView { xml_encoding->bytes() }); standardized.has_value())
                            document_encoding = Utf16String::from_utf8(*standardized);
                    }
                }
                if (!document_encoding.has_value())
                    document_encoding = "UTF-8"_utf16;
            }

            document->set_url(*final_url);
            document->set_origin(world->m_document->origin());
            document->set_content_type(Utf16FlyString::from_utf8(final_mime->serialized()));
            document->set_encoding(move(document_encoding));
            return Bindings::wrap(world->m_wrapper_world, *world->m_realm, GC::Ref { *document });
        }
        if (operation == "trackOwnedNode"sv || operation == "trackOwnedObserver"sv || operation == "untrackOwnedObserver"sv) {
            auto object_value = vm.argument(2);
            auto* object = object_value.is_object() ? &object_value.as_object() : nullptr;
            auto* wrappable = object ? Bindings::wrappable_impl_from(object) : nullptr;
            if (operation == "trackOwnedNode"sv) {
                auto* node = as_if<DOM::Node>(wrappable);
                if (!node || node->owner_document().ptr() != world->m_document.ptr() || !world->m_document->is_fully_active())
                    return vm.throw_completion<JS::TypeError>("Cannot track a node outside the active userscript document"_utf16);
                if (world->m_gm_api_revoked)
                    return vm.throw_completion<JS::TypeError>("Userscript capabilities were revoked"_utf16);
                if (world->m_gm_owned_nodes.size() >= 1024)
                    return vm.throw_completion<JS::RangeError>("This userscript exceeded its owned DOM node limit"_utf16);
                world->m_gm_owned_nodes.append(*node);
                return JS::js_undefined();
            }
            auto* observer = as_if<DOM::MutationObserver>(wrappable);
            if (!observer)
                return vm.throw_completion<JS::TypeError>("Cannot track an invalid mutation observer"_utf16);
            if (world->m_gm_api_revoked && operation != "untrackOwnedObserver"sv)
                return JS::js_undefined();
            if (operation == "untrackOwnedObserver"sv) {
                world->m_gm_owned_observers.remove_all_matching([&](auto const& registered) { return registered.ptr() == observer; });
                return JS::js_undefined();
            }
            if (world->m_gm_owned_observers.size() >= 1024)
                return vm.throw_completion<JS::RangeError>("This userscript exceeded its pending observer limit"_utf16);
            world->m_gm_owned_observers.append(*observer);
            return JS::js_undefined();
        }
        if (operation == "dispatcher"sv) {
            auto callback = vm.argument(2);
            if (!callback.is_function())
                return vm.throw_completion<JS::TypeError>("GM dispatcher must be a function"_utf16);
            world->m_gm_dispatcher = vm.heap().allocate<WebIDL::CallbackType>(callback.as_function(), *world->m_realm);
            return JS::js_undefined();
        }
        if (world->m_gm_api_revoked)
            return vm.throw_completion<JS::TypeError>("Userscript capabilities were revoked"_utf16);
        if (operation == "unsafeWindow"sv) {
            auto browsing_context = world->m_document->browsing_context();
            if (!browsing_context || !browsing_context->window_proxy())
                return JS::js_undefined();
            return JS::Value(&browsing_context->window_proxy()->object());
        }
        auto payload = TRY(vm.argument(1).to_utf16_string(vm)).to_utf8();
        if (operation.bytes().size() > maximum_gm_operation_bytes)
            return vm.throw_completion<JS::TypeError>("GM operation name is too long"_utf16);
        if (payload.bytes().size() > maximum_gm_request_payload_bytes)
            return vm.throw_completion<JS::RangeError>("GM request payload exceeds 16 MiB"_utf16);
        if (world->m_gm_token.is_empty())
            return vm.throw_completion<JS::TypeError>("This userscript has no granted browser capabilities"_utf16);
        auto request_id = next_gm_request_id();
        world->m_document->page().client().customization_send_gm_request(world->m_gm_token, request_id, operation, payload);
        return JS::Value(static_cast<double>(request_id));
    });
    auto native = JS::NativeFunction::create(*m_realm, native_behavior, 3, "__ladybirdGMNative"_utf16_fly_string);

    auto& global = m_realm->global_object();
    (void)global.create_data_property_or_throw(JS::PropertyKey { "__ladybirdGMNative"_utf16_fly_string }, native);
    auto value_snapshot = JS::Object::create(*m_realm, nullptr);
    for (auto const& value : stored_values) {
        (void)value_snapshot->create_data_property_or_throw(
            JS::PropertyKey { Utf16FlyString::from_utf8(value.key) },
            JS::PrimitiveString::create(vm, Utf16String::from_utf8(value.serialized_value)));
    }
    (void)global.create_data_property_or_throw(JS::PropertyKey { "__ladybirdGMValues"_utf16_fly_string }, value_snapshot);
    auto data_json = data->serialized();
    (void)global.create_data_property_or_throw(JS::PropertyKey { "__ladybirdGMData"_utf16_fly_string }, JS::PrimitiveString::create(vm, Utf16String::from_utf8(data_json)));
    vm.pop_execution_context();

    auto prelude = Utf16String::from_utf8(gm_prelude_source);
    auto completion = run(prelude);
    vm.push_execution_context(*m_execution_context);
    (void)global.internal_delete(JS::PropertyKey { "__ladybirdGMNative"_utf16_fly_string });
    (void)global.internal_delete(JS::PropertyKey { "__ladybirdGMData"_utf16_fly_string });
    (void)global.internal_delete(JS::PropertyKey { "__ladybirdGMValues"_utf16_fly_string });
    vm.pop_execution_context();
    if (completion.is_error())
        return completion.release_error();
    if (completion.value().type() == JS::Completion::Type::Throw)
        return Error::from_string_literal("GM prelude threw during installation");
    return require_sources;
}

void ScriptWorld::deliver_gm_message(StringView payload)
{
    if (!m_gm_dispatcher || m_wrapper_world->is_detached())
        return;
    if (!m_document->is_fully_active())
        return;
    auto& vm = m_realm->vm();
    JS::Value argument = JS::PrimitiveString::create(vm, Utf16String::from_utf8(payload));
    (void)WebIDL::invoke_callback(*m_gm_dispatcher, {}, WebIDL::ExceptionBehavior::Report, { &argument, 1 });
}

void ScriptWorld::clear_gm_owned_dom_state()
{
    // Clear the traced registries before invoking DOM hooks. Removing a custom element can run
    // script and re-enter revocation; the local rooted snapshots keep only this bounded cleanup
    // set alive until the operation finishes.
    GC::RootVector<GC::Ref<DOM::MutationObserver>> observers;
    for (auto observer : m_gm_owned_observers)
        observers.append(*observer);
    m_gm_owned_observers.clear();

    GC::RootVector<GC::Ref<DOM::Node>> nodes;
    for (auto node : m_gm_owned_nodes)
        nodes.append(*node);
    m_gm_owned_nodes.clear();

    for (auto observer : observers)
        observer->disconnect();
    for (auto node : nodes) {
        // Ownership follows the exact node object, including if a script adopted it into another
        // document. Never use a page-controlled marker to decide what to remove.
        if (node->is_connected())
            node->remove();
    }
}

void ScriptWorld::revoke_gm_api()
{
    if (m_gm_api_revoked)
        return;
    m_gm_api_revoked = true;
    if (!m_gm_token.is_empty())
        gm_worlds().remove(m_gm_token);
    JsonObject message;
    message.set("type"sv, "revoke"sv);
    message.set("installationIncarnation"sv, m_gm_installation_incarnation);
    // WebIDL refuses callbacks into inactive documents. Their JS cleanup would never run, so
    // retained DOM ownership and observers are cleaned natively below instead.
    if (m_document->is_fully_active())
        deliver_gm_message(message.serialized());
    m_gm_dispatcher = nullptr;
    clear_gm_owned_dom_state();
}

void ScriptWorld::dispatch_gm_message(Page const& page, StringView token, StringView installation_id, StringView payload)
{
    Optional<String> revoke_incarnation;
    auto parsed_message = JsonParser::parse(payload);
    if (!parsed_message.is_error() && parsed_message.value().is_object()) {
        auto const& message = parsed_message.value().as_object();
        auto type = message.get_string("type"sv);
        if (type.has_value() && *type == "revoke"sv) {
            auto incarnation = message.get_string("installationIncarnation"sv);
            if (!incarnation.has_value() || incarnation->is_empty())
                return;
            revoke_incarnation = *incarnation;
        }
    }

    if (!token.is_empty()) {
        auto world = gm_worlds().get(token);
        if (!world.has_value() || !world.value())
            return;
        GC::Ref<ScriptWorld> target = world.value().as_nonnull();
        if (&target->m_document->page() != &page)
            return;
        if (revoke_incarnation.has_value() && target->m_gm_installation_incarnation == *revoke_incarnation)
            target->revoke_gm_api();
        else
            if (!revoke_incarnation.has_value())
                target->deliver_gm_message(payload);
        return;
    }

    Vector<GC::Root<ScriptWorld>> targets;
    for (auto& entry : gm_worlds()) {
        if (!entry.value)
            continue;
        auto& world = *entry.value;
        if (world.m_gm_installation_id == installation_id && &world.m_document->page() == &page
            && (!revoke_incarnation.has_value() || world.m_gm_installation_incarnation == *revoke_incarnation))
            targets.append(GC::make_root(world));
    }
    for (auto& target : targets) {
        if (revoke_incarnation.has_value())
            target->revoke_gm_api();
        else
            target->deliver_gm_message(payload);
    }
}

void ScriptWorld::detach()
{
    auto self_root = GC::make_root(*this);
    if (!m_wrapper_world->is_detached()) {
        // Disconnect arbitrary extension-world observers before running the GM revoke prelude.
        // That prelude enters JavaScript and can reach a microtask checkpoint; queued observer
        // callbacks must not run during teardown while the world is still enterable.
        m_wrapper_world->disconnect_mutation_observers();
    }
    revoke_gm_api();
    if (!m_wrapper_world->is_detached()) {
        m_window->clear_timers_for_world(*m_wrapper_world);
        m_wrapper_world->detach();
    }
}

}
