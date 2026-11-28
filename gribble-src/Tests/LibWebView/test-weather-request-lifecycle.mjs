import assert from "node:assert/strict";
import { createWeatherWidget } from "../../Base/res/ladybird/about-pages/newtab/weather.js";

class Element {
    constructor(tagName) {
        this.tagName = tagName;
        this.children = [];
        this.listeners = new Map();
        this.dataset = {};
        this.hidden = false;
        this.textContent = "";
        this.ownerDocument = document;
    }
    append(...children) { this.children.push(...children); }
    replaceChildren(...children) { this.children = children; }
    addEventListener(type, callback) { this.listeners.set(type, callback); }
    setAttribute() { }
}

const document = { createElement: tagName => new Element(tagName) };
const root = new Element("root");
root.ownerDocument = document;
const requests = [];
const fetchImpl = (_url, options) => new Promise(resolve => requests.push({ resolve, signal: options.signal }));
const timers = new Map();
let nextTimer = 1;
const originalSetTimeout = globalThis.setTimeout;
const originalClearTimeout = globalThis.clearTimeout;
globalThis.setTimeout = callback => {
    const id = nextTimer++;
    timers.set(id, callback);
    return id;
};
globalThis.clearTimeout = id => timers.delete(id);

function response(results) {
    const bytes = new TextEncoder().encode(JSON.stringify({ results }));
    return {
        ok: true,
        headers: { get: () => String(bytes.byteLength) },
        body: { getReader: () => {
            let read = false;
            return {
                read: async () => read ? { done: true } : (read = true, { done: false, value: bytes }),
                releaseLock() { },
            };
        } },
    };
}

const city = name => ({ name, latitude: 1, longitude: 2 });

try {
    const widget = createWeatherWidget({ root, enabled: true, fetchImpl });
    const form = root.children.find(element => element.className === "dashboard-weather-search");
    const input = form.children[0];
    const resultList = root.children.find(element => element.className === "dashboard-weather-results");
    const status = root.children.find(element => element.className === "dashboard-weather-status");
    const search = query => {
        input.value = query;
        form.listeners.get("submit")({ preventDefault() { } });
    };

    search("Old city");
    assert.equal(requests.length, 1);
    const oldRequest = requests[0];
    assert.equal(timers.size, 1);

    search("New city");
    assert.equal(requests.length, 2);
    const newRequest = requests[1];
    assert.equal(oldRequest.signal.aborted, true, "new search aborts the previous request");
    assert.equal(timers.size, 1, "superseding replaces the previous timeout");

    oldRequest.resolve(response([city("Old city")]));
    await new Promise(resolve => originalSetTimeout(resolve, 0));
    assert.equal(resultList.children.length, 0, "stale response cannot render while current request is pending");
    assert.equal(timers.size, 1, "stale finally cannot clear the current request timeout");
    newRequest.resolve(response([city("New city")]));
    await new Promise(resolve => originalSetTimeout(resolve, 0));
    assert.deepEqual(resultList.children.map(choice => choice.textContent), ["New city"]);
    assert.equal(timers.size, 0, "current request completion clears its timeout");

    search("Older completion");
    const staleRequest = requests[2];
    search("Current completion");
    const currentRequest = requests[3];
    currentRequest.resolve(response([city("Current completion")]));
    await new Promise(resolve => originalSetTimeout(resolve, 0));
    assert.equal(timers.size, 0);
    staleRequest.resolve(response([city("Older completion")]));
    await new Promise(resolve => originalSetTimeout(resolve, 0));
    assert.deepEqual(resultList.children.map(choice => choice.textContent), ["Current completion"]);
    assert.equal(timers.size, 0, "stale finally leaves current timeout ownership untouched");
    assert.equal(status.textContent, "Choose a matching city.", "stale completion leaves current status untouched");

    search("Hidden request");
    const hiddenRequest = requests[4];
    widget.setVisible(false);
    assert.equal(hiddenRequest.signal.aborted, true, "hiding aborts active work");
    assert.equal(timers.size, 0, "hiding clears the owned timeout");

    search("Disposed request");
    const disposedRequest = requests[5];
    widget.dispose();
    assert.equal(disposedRequest.signal.aborted, true, "dispose aborts active work");
    assert.equal(timers.size, 0, "dispose clears the owned timeout");
    assert.equal(root.children.length, 0);
} finally {
    globalThis.setTimeout = originalSetTimeout;
    globalThis.clearTimeout = originalClearTimeout;
}

console.log("PASS: weather city searches supersede, reject stale completions, and release owned work on hide/dispose");
