// Run with node --test check-editor-startup.mjs. Drive the same script packaged
// with the Android settings module, with deterministic WebUI and clock events.
import test from "node:test";
import assert from "node:assert/strict";
import { readFileSync } from "node:fs";
import { runInNewContext } from "node:vm";

const source = readFileSync(new URL("android-startup.js", import.meta.url), "utf8");
function fixture() {
    const document = new EventTarget();
    const window = new EventTarget();
    const panels = [{}, {}], requests = [], confirmations = [], timers = new Set();
    document.querySelectorAll = () => panels;
    document.body = { append(node) { this.notice = node; } };
    document.createElement = () => ({
        setAttribute() {},
        append(button) { this.button = button; },
        remove() { delete document.body.notice; },
    });
    runInNewContext(source + "\nwaitForPhoneSettings();", {
        document, window,
        setTimeout(fn, ms) { const item = { fn, ms }; timers.add(item); return item; },
        clearTimeout(item) { timers.delete(item); },
        ladybird: { sendMessage(name) { requests.push(name); } },
        confirm(message) { confirmations.push(message); },
    });
    const fire = ms => {
        const timer = [...timers].find(item => item.ms === ms);
        assert.ok(timer, "missing timer " + ms);
        timers.delete(timer);
        timer.fn();
    };
    const send = (name, data = {}) => document.dispatchEvent(Object.assign(new Event("WebUIMessage"), {detail:{ name, data }}));
    return { panels, requests, confirmations, timers, fire, send, window, body:document.body };
}
const full = { appearance:{}, tabs:{}, content:{} };
test("a partial broadcast cannot unlock Apply, retries repeat only missing reads", () => {
    const f = fixture();
    f.send("loadSettings", { appearance:{} });
    f.send("loadEngines");
    f.fire(1500);
    f.send("loadFeatures");
    f.fire(4500);
    f.fire(5000);
    assert.ok(f.panels.every(p => p.inert));
    assert.deepEqual(f.confirmations, []);
    f.body.notice.button.onclick();
    assert.deepEqual(f.requests, ["loadFeatures","loadCurrentSettings","loadCurrentSettings","loadCurrentSettings"]);
    f.send("loadSettings", full);
    assert.equal(f.body.notice, undefined);
    f.fire(0);
    assert.ok(f.panels.every(p => !p.inert));
    f.send("loadSettings", full);
    assert.deepEqual(f.confirmations, ["phone-settings-loaded"]);
    assert.equal(f.timers.size,0);
});
test("normal startup unlocks once after all handlers, without repeating requests", () => {
    const f = fixture();
    f.send("loadSettings",full);
    f.send("loadFeatures");
    f.send("loadFeatures");
    f.send("loadEngines");
    assert.deepEqual(f.confirmations, []);
    f.fire(0);
    assert.deepEqual(f.confirmations, ["phone-settings-loaded"]);
    assert.deepEqual(f.requests, []);
    assert.equal(f.timers.size,0);
});
test("leaving during startup cancels reads and the delay notice", () => {
    const f = fixture();
    f.window.dispatchEvent(new Event("pagehide"));
    assert.equal(f.timers.size,0);
    assert.deepEqual(f.confirmations, []);
});
