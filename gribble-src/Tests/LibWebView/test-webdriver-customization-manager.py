#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

import argparse
import http.server
import json
import runpy
import sqlite3
import subprocess
import tempfile
import threading
import time
from pathlib import Path

helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-delete-session.py")))

SOURCE = """// ==UserScript==
// @name <img src=x onerror=globalThis.injected=true>
// @namespace webdriver-fixture
// @version 1.0
// @match __ORIGIN__/*
// @exclude __ORIGIN__/private/*
// @run-at document-start
// @grant GM.setValues
// @grant GM_getValue
// @grant GM_addValueChangeListener
// @grant GM_removeValueChangeListener
// ==/UserScript==
globalThis.customizationSourceMustNotRun = true;
document.appendChild(document.createComment("customization-order-A"));
const valueDeleteListener = GM_addValueChangeListener("html-like", (key, oldValue, newValue) => {
  if (newValue !== undefined) return;
  GM_removeValueChangeListener(valueDeleteListener);
  document.appendChild(document.createComment(GM_getValue(key, "missing") === "missing"
    ? "customization-value-delete-observed" : "customization-value-delete-stale"));
});
globalThis.customizationValuesSaved = GM.setValues({
  "html-like": "<img src=x onerror=globalThis.valuePayloadExecuted=true>",
  "value-01": "one", "value-02": "two", "value-03": "three", "value-04": "four",
  "value-05": "five", "value-06": "six", "value-07": "seven", "value-08": "eight",
  "value-09": "nine", "value-10": "ten", "value-11": "eleven"
}).then(() => { document.appendChild(document.createComment("customization-values-saved")); });
"""

ORDERING_SOURCE = """// ==UserScript==
// @name Ordering companion
// @namespace webdriver-ordering-fixture
// @version 1.0
// @match __ORIGIN__/*
// @run-at document-start
// @grant none
// ==/UserScript==
globalThis.orderingCompanionMustNotRun = true;
document.appendChild(document.createComment("customization-order-B"));
"""

STYLE_A = """/* ==UserStyle==
@name Ordering style A
@namespace webdriver-ordering-fixture
@version 1.0
==/UserStyle== */
#ordering-style-probe { color: rgb(255, 0, 0); }
"""

STYLE_B = """/* ==UserStyle==
@name Ordering style B
@namespace webdriver-ordering-fixture
@version 1.0
==/UserStyle== */
#ordering-style-probe { color: rgb(0, 0, 255); }
"""

BACKUP_VARIABLE_STYLE = """/* ==UserStyle==
@name Backup variable style
@namespace webdriver-ordering-fixture
@version 1.0
@preprocessor default
@var color accent "Accent" #ff0000
==/UserStyle== */
"""

LARGE_VALUES_SOURCE = """// ==UserScript==
// @name Large values backup limit fixture
// @namespace webdriver-large-values-fixture
// @version 1.0
// @match __ORIGIN__/*
// @run-at document-start
// @grant GM.setValue
// ==/UserScript==
globalThis.largeValuesSaved = (async () => {
  for (let index = 0; index < 9; ++index)
    await GM.setValue(`large-${index}`, "x".repeat(512 * 1024));
    document.appendChild(document.createComment("customization-large-values-saved"));
})();
"""


class OrderingPageHandler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        body = b"""<!doctype html><html><head><script>
window.__authorSawCustomizationOrder = [...document.childNodes]
  .filter(node => node.nodeType === Node.COMMENT_NODE)
  .map(node => node.data)
  .filter(value => value.startsWith("customization-order-"))
  .join(",");
</script></head><body><div id=ordering-style-probe>order probe</div></body></html>"""
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, format, *args):
        pass


def start(webdriver_binary, profile):
    process, port = helpers["launch_webdriver"](webdriver_binary, "--headless", "--profile-path", str(profile))
    session = helpers["create_session"](port)
    return process, port, session


def run_test(webdriver_binary):
    page_server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), OrderingPageHandler)
    page_thread = threading.Thread(target=page_server.serve_forever, daemon=True)
    page_thread.start()
    origin = f"http://127.0.0.1:{page_server.server_address[1]}"
    source = SOURCE.replace("__ORIGIN__", origin)
    ordering_source = ORDERING_SOURCE.replace("__ORIGIN__", origin)
    large_values_source = LARGE_VALUES_SOURCE.replace("__ORIGIN__", origin)
    page_url = f"{origin}/order-probe"

    try:
        with tempfile.TemporaryDirectory(prefix="ladybird-customization-manager-") as directory:
            profile = Path(directory)
            expected_order = None
            for pass_number in range(2):
                process, port, session = start(webdriver_binary, profile)
                try:
                    def request(method, path, body=None):
                        status, payload, raw = helpers["request"](port, method, f"/session/{session}/{path}", body)
                        assert status == 200, f"WebDriver {path} failed with HTTP {status}: {raw}"
                        return payload["value"]

                    def command(path, body=None):
                        return request("POST", path, body or {})

                    def execute(script, *args):
                        return command("execute/sync", {"script": script, "args": list(args)})

                    def execute_async(script, *args):
                        try:
                            result = command("execute/async", {"script": script, "args": list(args)})
                            assert result is not None, "async fixture ended without its result"
                            return result
                        except Exception as error:
                            try:
                                diagnostics = execute("""
                                    return {
                                        phase: window.__customizationFixturePhase || 'phase not set',
                                        secondAsyncEntry: window.__customizationFixtureSecondAsyncEntry || null,
                                        href: location.href,
                                        readyState: document.readyState,
                                        winnerCleanup: window.__winnerCleanup || null,
                                    };
                                """)
                            except Exception:
                                diagnostics = "unavailable after WebDriver failure"
                            raise AssertionError(f"WebDriver async step failed with diagnostics {diagnostics!r}: {error}") from error

                    command("url", {"url": "about:customization"})
                    # The async script drives several real SQLite-backed edits and two
                    # WebDriver tabs. Individual waits below remain bounded; this is
                    # the aggregate WebDriver script deadline, not a per-action wait.
                    # Keep the WebDriver deadline below the shared HTTP client's 60s
                    # deadline so script timeouts return a useful phase diagnostic.
                    command("timeouts", {"script": 45000, "pageLoad": 30000})
                    # The fixture deliberately replaces unsaved drafts. A native modal
                    # interrupts execute/async before the fixture can report its result.
                    execute("""
                        const confirmOther = window.confirm.bind(window);
                        window.confirm = message => message === "Discard the unsaved source draft or review and continue?"
                            || confirmOther(message);
                    """)
                    manager_handle = request("GET", "window")
                    bundle_readiness = execute_async(
                        """
                        const done = arguments[arguments.length - 1];
                        const installationId = "gribble-youtube-windowed-fullscreen";
                        const deadline = Date.now() + 15000;
                        const poll = () => {
                            const rows = [...document.querySelectorAll("#customization-list .list-row")];
                            if (rows.some(row => row.dataset.installationId === installationId))
                                return done({ready: true, installationId});
                            if (Date.now() >= deadline)
                                return done({ready: false, installationId, rows: rows.map(row => row.dataset.installationId)});
                            setTimeout(poll, 25);
                        };
                        poll();
                        """
                    )
                    assert bundle_readiness.get("ready") is True, f"bundled userscript row did not become ready before fixture edits: {bundle_readiness!r}"
                    if pass_number == 0:
                        intent_result = execute_async(
                            """
                            const done = arguments[arguments.length - 1];
                            const waitFor = (predicate, label) => new Promise((resolve, reject) => {
                                window.__customizationFixturePhase = label;
                                const deadline = Date.now() + 15000;
                                const poll = () => {
                                    if (predicate()) return resolve();
                                    if (Date.now() >= deadline) return reject(new Error("Timed out waiting for " + label));
                                    setTimeout(poll, 25);
                                };
                                poll();
                            });
                            void (async () => {
                                let heldCancellationData = null;
                                let holdNextCancellationReply = false;
                                let cancellationRequestCount = 0;
                                const bridge = window.ladybird;
                                const originalSendMessage = bridge.sendMessage;
                                const watchedSendMessage = function(name, data) {
                                    if (name === "cancelCustomizationReview")
                                        ++cancellationRequestCount;
                                    return originalSendMessage.call(bridge, name, data);
                                };
                                bridge.sendMessage = watchedSendMessage;
                                if (bridge.sendMessage !== watchedSendMessage)
                                    throw new Error("could not observe cancellation retries");
                                const delayCancellationReply = event => {
                                    if (!holdNextCancellationReply || event.detail?.name !== "customizationMutationResult"
                                        || !event.detail?.data?.requestId)
                                        return;
                                    holdNextCancellationReply = false;
                                    heldCancellationData = event.detail;
                                    event.stopImmediatePropagation();
                                    setTimeout(() => {
                                        if (heldCancellationData) {
                                            const response = heldCancellationData;
                                            heldCancellationData = null;
                                            document.dispatchEvent(new CustomEvent("WebUIMessage", {detail: response}));
                                        }
                                    }, 3000);
                                };
                                try {
                                    const editor = document.querySelector("#source-editor");
                                    const waitForNewScriptDraft = label => waitFor(() =>
                                        document.querySelector("#review-panel").hidden
                                        && document.querySelector("#editor-context").textContent.startsWith("New source is parsed for metadata only")
                                        && editor.value.includes("@name        New userscript"), label);
                                    document.querySelector("#new-script").click();
                                    await waitForNewScriptDraft("new userscript editor before delayed-cancellation draft");
                                    const oldSource = "// ==UserScript==\\n// @name Delayed cancellation source\\n// @namespace webdriver-intent-fixture\\n// @version 1.0\\n// @grant none\\n// ==/UserScript==\\n";
                                    editor.value = oldSource;
                                    editor.dispatchEvent(new Event("input", {bubbles: true}));
                                    document.querySelector("#stage-source").click();
                                    await waitFor(() => !document.querySelector("#review-panel").hidden, "candidate for delayed cancellation");
                                    document.addEventListener("WebUIMessage", delayCancellationReply, true);
                                    holdNextCancellationReply = true;
                                    document.querySelector("#cancel-review").click();
                                    await waitFor(() => heldCancellationData !== null, "held cancellation acknowledgement");
                                    document.removeEventListener("WebUIMessage", delayCancellationReply, true);
                                    document.querySelector("#new-script").click();
                                    await waitForNewScriptDraft("new userscript editor before winning draft");
                                    const winningSource = "// ==UserScript==\\n// @name Latest cancellation winner\\n// @namespace webdriver-intent-fixture\\n// @version 1.0\\n// @grant none\\n// ==/UserScript==\\n";
                                    editor.value = winningSource;
                                    editor.dispatchEvent(new Event("input", {bubbles: true}));
                                    document.querySelector("#stage-source").click();
                                    await new Promise(resolve => setTimeout(resolve, 150));
                                    if (!document.querySelector("#review-panel").hidden || editor.value !== winningSource)
                                        throw new Error("a newer stage bypassed the pending cancellation or replaced its draft");
                                    const response = JSON.parse(JSON.stringify(heldCancellationData));
                                    response.data.success = false;
                                    response.data.message = "Controlled lost cancellation acknowledgement";
                                    heldCancellationData = null;
                                    document.dispatchEvent(new CustomEvent("WebUIMessage", {detail: response}));
                                    await waitFor(() => document.querySelector("#review-panel").hidden
                                        && document.querySelector("#global-status").textContent.includes("Retry cleanup before staging another candidate"),
                                        "visible failed cancellation cleanup");
                                    // The backend completed the first cancellation, but the
                                    // client saw an ambiguous failure. It must retain the key,
                                    // retry idempotently, and only then stage the newer draft.
                                    document.querySelector("#stage-source").click();
                                    await waitFor(() => !document.querySelector("#review-panel").hidden
                                        && document.querySelector("#review-summary").textContent.includes("Latest cancellation winner"),
                                        "latest candidate after cancellation retry");
                                    if (cancellationRequestCount !== 2)
                                        throw new Error("failed cancellation key was not retried exactly once");
                                    if (editor.value !== winningSource)
                                        throw new Error("the delayed cancellation response overwrote the winning draft");
                                    const cleanup = window.__winnerCleanup = {
                                        clickObserved: false,
                                        requestObserved: false,
                                        replyObserved: false,
                                        heartbeat: 0,
                                        panelHiddenBefore: document.querySelector("#review-panel").hidden,
                                    };
                                    let cleanupRequestId = null;
                                    const cleanupButton = document.querySelector("#cancel-review");
                                    const observeCleanupClick = () => { cleanup.clickObserved = true; };
                                    const observeCleanupReply = event => {
                                        if (event.detail?.name !== "customizationMutationResult"
                                            || event.detail.data?.requestId !== cleanupRequestId)
                                            return;
                                        cleanup.replyObserved = true;
                                        cleanup.replySuccess = event.detail.data.success === true;
                                    };
                                    cleanupButton.addEventListener("click", observeCleanupClick, {once: true, capture: true});
                                    document.addEventListener("WebUIMessage", observeCleanupReply, true);
                                    window.__winnerCleanupTimer = setInterval(() => { ++cleanup.heartbeat; }, 100);
                                    const cancellationObserver = function(name, data) {
                                        if (name === "cancelCustomizationReview" && cleanup.clickObserved) {
                                            cleanup.requestObserved = true;
                                            cleanupRequestId = data?.requestId || null;
                                        }
                                        return originalSendMessage.call(bridge, name, data);
                                    };
                                    bridge.sendMessage = cancellationObserver;
                                    document.querySelector("#cancel-review").click();
                                    await waitFor(() => document.querySelector("#review-panel").hidden, "winning candidate cleanup");
                                    clearInterval(window.__winnerCleanupTimer);
                                    window.__winnerCleanupTimer = null;
                                    cleanup.panelHiddenAfter = document.querySelector("#review-panel").hidden;
                                    cleanup.hiddenWaitReturned = true;
                                    document.removeEventListener("WebUIMessage", observeCleanupReply, true);
                                    bridge.sendMessage = watchedSendMessage;
                                    bridge.sendMessage = originalSendMessage;
                                    cleanup.doneCallStarted = true;
                                    done({intentRace: true});
                                    cleanup.doneCallReturned = true;
                                } catch (error) {
                                    bridge.sendMessage = originalSendMessage;
                                    if (window.__winnerCleanupTimer) {
                                        clearInterval(window.__winnerCleanupTimer);
                                        window.__winnerCleanupTimer = null;
                                    }
                                    if (heldCancellationData) {
                                        const response = heldCancellationData;
                                        heldCancellationData = null;
                                        document.dispatchEvent(new CustomEvent("WebUIMessage", {detail: response}));
                                    }
                                    done({error: String(error)});
                                }
                            })();
                            """
                        )
                        assert intent_result.get("intentRace") is True, intent_result
                    result = execute_async(
                        """
                        window.__customizationFixtureSecondAsyncEntry = {
                            href: location.href,
                            readyState: document.readyState,
                            at: performance.now(),
                        };
                        const fixture = arguments[0];
                        const done = arguments[arguments.length - 1];
                        const waitFor = (predicate, label) => new Promise((resolve, reject) => {
                            window.__customizationFixturePhase = label;
                            const deadline = Date.now() + 15000;
                            const poll = () => {
                                if (predicate()) return resolve();
                                if (Date.now() >= deadline) return reject(new Error(`Timed out waiting for ${label}`));
                                setTimeout(poll, 25);
                            };
                            poll();
                        });
                        const list = document.querySelector("#customization-list");
                        const editor = document.querySelector("#source-editor");
                        const rows = () => [...list.querySelectorAll(".list-row")];
                        const rowNamed = name => rows().find(row => row.querySelector(".item-select")?.textContent.includes(name));
                        const saveSource = async (kind, source, name) => {
                            const tab = document.querySelector(kind === "style" ? "#tab-style" : "#tab-script");
                            tab.click();
                            await waitFor(() => tab.getAttribute("aria-selected") === "true"
                                && rows().every(row => row.dataset.kind === kind), `${kind} list refresh`);
                            document.querySelector(kind === "style" ? "#new-style" : "#new-script").click();
                            const defaultName = kind === "style" ? "@name        New user style" : "@name        New userscript";
                            await waitFor(() => document.querySelector("#review-panel").hidden
                                && document.querySelector("#editor-context").textContent.startsWith("New source is parsed for metadata only")
                                && editor.value.includes(defaultName), `${name} new editor reset`);
                            editor.value = source;
                            editor.dispatchEvent(new Event("input", {bubbles: true}));
                            document.querySelector("#stage-source").click();
                            await waitFor(() => !document.querySelector("#review-panel").hidden, `${name} review`);
                            if (kind === "script" && source.includes("@grant none") && document.querySelector("#grant-options input"))
                                throw new Error(`unexpected grant acknowledgement for ${name}`);
                            if (kind === "script" && (source.includes("GM.setValues") || source.includes("GM.setValue")))
                                document.querySelectorAll("#grant-options input").forEach(input => { input.checked = true; });
                            document.querySelector("#confirm-save").click();
                            try {
                                await waitFor(() => !!rowNamed(name), `${name} saved`);
                            } catch (error) {
                                throw new Error(`${error}; selectedTab=${tab.getAttribute("aria-selected")}; status=${document.querySelector("#global-status")?.textContent}; rows=${rows().map(row => row.querySelector(".item-select")?.textContent).join(" | ")}`);
                            }
                        };
                        (async () => {
                            try {
                                if (fixture.passNumber === 0) {
                                    await waitFor(() => !!document.querySelector("#new-script"), "customization editor");
                                    await saveSource("script", fixture.source, "<img src=x onerror=globalThis.injected=true>");
                                    await saveSource("script", fixture.orderingSource, "Ordering companion");
                                    const mainScript = rowNamed("<img src=x onerror=globalThis.injected=true>");
                                    mainScript.querySelector(".item-select").click();
                                    await waitFor(() => !document.querySelector("#match-preview").hidden, "saved-script match preview");
                                    const matchURL = document.querySelector("#match-preview-url");
                                    const matchFrame = document.querySelector("#match-preview-frame");
                                    const matchResult = document.querySelector("#match-preview-result");
                                    const matchButton = document.querySelector("#run-match-preview");
                                    if (!document.querySelector("#match-preview").textContent.includes("does not predict execution")
                                        || !document.querySelector("#match-preview").textContent.includes("authenticated destination"))
                                        throw new Error("match preview advisory limits are not disclosed");
                                    matchURL.value = fixture.pageUrl;
                                    matchFrame.value = "top";
                                    matchButton.click();
                                    await waitFor(() => matchResult.textContent.includes("metadata matches"), "top-level metadata match");
                                    matchURL.value = fixture.origin + "/private/page";
                                    matchButton.click();
                                    await waitFor(() => matchResult.textContent.includes("does not match"), "excluded URL nonmatch");
                                    matchURL.value = fixture.pageUrl;
                                    matchFrame.value = "subframe";
                                    matchButton.click();
                                    await waitFor(() => matchResult.textContent.includes("metadata matches"), "subframe metadata match");
                                    matchURL.value = "http://[invalid";
                                    matchButton.click();
                                    await waitFor(() => matchResult.dataset.error === "true"
                                        && matchResult.textContent.includes("valid absolute URL"), "invalid URL rejection");
                                    matchURL.value = "https://example.com/" + "a".repeat(8200);
                                    matchButton.click();
                                    await waitFor(() => matchResult.dataset.error === "true"
                                        && matchResult.textContent.includes("up to 8192 bytes"), "oversized URL rejection");
                                    matchURL.value = fixture.pageUrl;
                                    let heldMatchReply = null;
                                    let expectedMatchRequestId = null;
                                    const bridge = window.ladybird;
                                    const originalSendMessage = bridge.sendMessage;
                                    bridge.sendMessage = function(name, data) {
                                        if (name === "previewCustomizationMatch" && data?.id === mainScript.dataset.installationId)
                                            expectedMatchRequestId = data.requestId;
                                        return originalSendMessage.call(bridge, name, data);
                                    };
                                    const holdMatchReply = event => {
                                        if (event.detail?.name !== "customizationMatchPreview") return;
                                        heldMatchReply = event.detail;
                                        event.stopImmediatePropagation();
                                        document.removeEventListener("WebUIMessage", holdMatchReply, true);
                                    };
                                    document.addEventListener("WebUIMessage", holdMatchReply, true);
                                    matchButton.click();
                                    try {
                                        await waitFor(() => heldMatchReply !== null, "captured match preview response");
                                    } finally {
                                        document.removeEventListener("WebUIMessage", holdMatchReply, true);
                                        bridge.sendMessage = originalSendMessage;
                                    }
                                    const newerSelectionRow = rowNamed("Ordering companion");
                                    newerSelectionRow.querySelector(".item-select").click();
                                    await waitFor(() => document.querySelector("#editor-context").textContent.includes("Editing Ordering companion"), "selection change before late preview response");
                                    const heldPreview = heldMatchReply.data;
                                    const currentSelectionId = newerSelectionRow.dataset.installationId;
                                    if (heldPreview?.id !== mainScript.dataset.installationId || heldPreview.id === currentSelectionId
                                        || typeof expectedMatchRequestId !== "string" || heldPreview.requestId !== expectedMatchRequestId)
                                        throw new Error(`race did not capture the old selection response: responseId=${heldPreview?.id}; oldId=${mainScript.dataset.installationId}; currentId=${currentSelectionId}; responseRequestId=${heldPreview?.requestId}; sentRequestId=${expectedMatchRequestId}`);
                                    document.dispatchEvent(new CustomEvent("WebUIMessage", {detail: heldMatchReply}));
                                    await new Promise(resolve => setTimeout(resolve, 100));
                                    const currentEditorContext = document.querySelector("#editor-context").textContent;
                                    if (!currentEditorContext.includes("Editing Ordering companion")
                                        || editor.value !== fixture.orderingSource
                                        || document.querySelector("#match-preview").hidden
                                        || matchResult.textContent !== "")
                                        throw new Error(`late match response changed the newer selection: context=${currentEditorContext}; panelHidden=${document.querySelector("#match-preview").hidden}; result=${matchResult.textContent}; editorMatchesNewSource=${editor.value === fixture.orderingSource}; heldResponseId=${heldPreview.id}; currentId=${currentSelectionId}`);
                                    for (const name of ["<img src=x onerror=globalThis.injected=true>", "Ordering companion"]) {
                                        if (!rowNamed(name).querySelector(".list-enabled input")?.checked)
                                            throw new Error(`${name} was not enabled after save`);
                                    }
                                    const safe = !document.querySelector("img")
                                        && globalThis.injected !== true
                                        && globalThis.customizationSourceMustNotRun !== true;
                                    if (!safe || !list.textContent.includes("<img src=x onerror=globalThis.injected=true>"))
                                        throw new Error("source rendering or execution boundary failed");
                                    await saveSource("style", fixture.styleA, "Ordering style A");
                                    await saveSource("style", fixture.styleB, "Ordering style B");
                                    document.querySelector("#tab-all").click();
                                    await waitFor(() => rows().some(row => row.dataset.kind === "script") && !!rowNamed("Ordering style B"), "combined library");
                                    document.querySelector("#library-test").open = true;
                                    const libraryURL = document.querySelector("#library-test-url");
                                    libraryURL.value = fixture.pageUrl;
                                    libraryURL.dispatchEvent(new Event("input"));
                                    document.querySelector("#library-test-form button").click();
                                    await waitFor(() => rowNamed("Ordering companion")?.querySelector(".library-test-result.matches")
                                        && rowNamed("Ordering style B")?.querySelector(".library-test-result.matches")
                                        && document.querySelector("#library-test-status").textContent.includes("listed items match"), "combined URL check");
                                    if (globalThis.orderingCompanionMustNotRun)
                                        throw new Error("combined library test executed script source");
                                    libraryURL.value = "";
                                    libraryURL.dispatchEvent(new Event("input"));
                                    if (list.querySelector(".library-test-result") || document.querySelector("#library-test-status").textContent)
                                        throw new Error("combined URL results survived a changed URL");
                                    document.querySelector("#library-test").open = false;
                                    for (const name of ["Ordering style A", "Ordering style B"]) {
                                        if (!rowNamed(name).querySelector(".list-enabled input")?.checked)
                                            throw new Error(`${name} was not enabled after save`);
                                    }
                                    document.querySelector("#tab-script").click();
                                    await waitFor(() => rows().length === 4 && !!rowNamed("Ordering companion")
                                        && rowNamed("GitHub Repository File List")?.dataset.installationId === "gribble-github-repository-file-list"
                                        && rowNamed("YouTube Windowed Fullscreen")?.dataset.installationId === "gribble-youtube-windowed-fullscreen",
                                        "script rows including the bundled YouTube installation ID");
                                    const search = document.querySelector("#customization-search");
                                    const searchFor = async (query, kind, expectedNames) => {
                                        document.querySelector(kind === "style" ? "#tab-style" : "#tab-script").click();
                                        search.value = query;
                                        search.dispatchEvent(new Event("input", {bubbles: true}));
                                        await waitFor(() => rows().length === expectedNames.length
                                            && expectedNames.every(name => !!rowNamed(name)), `${kind} search ${query}`);
                                    };
                                    await searchFor("ordering", "script", ["Ordering companion"]);
                                    if (rows()[0].textContent.includes("globalThis") || rows()[0].textContent.includes("customization-order-"))
                                        throw new Error("name search returned source or values");
                                    await searchFor("ordering", "style", ["Ordering style A", "Ordering style B"]);
                                    // Start an asynchronous move, then change the query before its
                                    // response can repaint the list/status from the old view.
                                    rows()[0].querySelector('.order-button[aria-label^="Move later"]').click();
                                    rows()[1].querySelector(".item-select").click();
                                    search.value = "Ordering style B";
                                    search.dispatchEvent(new Event("input", {bubbles: true}));
                                    await waitFor(() => rows().length === 1 && !!rowNamed("Ordering style B"), "newer search after in-flight move");
                                    await waitFor(() => document.querySelector("#editor-context").textContent.includes("Editing "), "newer selected style");
                                    document.querySelector("#global-status").textContent = "Current selected item";
                                    await new Promise(resolve => setTimeout(resolve, 400));
                                    if (document.querySelector("#global-status").textContent !== "Current selected item")
                                        throw new Error("stale move response changed the newer selection status");
                                    await searchFor("<img", "script", ["<img src=x onerror=globalThis.injected=true>"]);
                                    search.value = "";
                                    search.dispatchEvent(new Event("input", {bubbles: true}));
                                    await waitFor(() => rows().length === 4 && !!rowNamed("Ordering companion")
                                        && rowNamed("GitHub Repository File List")?.dataset.installationId === "gribble-github-repository-file-list"
                                        && rowNamed("YouTube Windowed Fullscreen")?.dataset.installationId === "gribble-youtube-windowed-fullscreen",
                                        "cleared name search including the bundled YouTube installation ID");
                                    rowNamed("Ordering companion").querySelector(".item-select").click();
                                    await waitFor(() => document.querySelector("#editor-context").textContent.includes("Editing Ordering companion"), "existing import target selection");
                                    const draft = editor.value + "\\n// draft survives candidate cancellation\\n";
                                    editor.value = draft;
                                    editor.dispatchEvent(new Event("input", {bubbles: true}));
                                    document.querySelector("#stage-source").click();
                                    await waitFor(() => !document.querySelector("#review-panel").hidden, "first existing-installation review");
                                    const newerDraft = draft + "// newer edit cancels the staged candidate\\n";
                                    editor.value = newerDraft;
                                    editor.dispatchEvent(new Event("input", {bubbles: true}));
                                    await waitFor(() => document.querySelector("#review-panel").hidden, "stale candidate cancellation");
                                    if (editor.value !== newerDraft)
                                        throw new Error("cancelling a stale candidate replaced the newer source draft");
                                    document.querySelector("#stage-source").click();
                                    await waitFor(() => !document.querySelector("#review-panel").hidden, "restage with refreshed generation after input cancellation");
                                    document.querySelector("#cancel-review").click();
                                    await waitFor(() => document.querySelector("#review-panel").hidden, "explicit candidate cancellation");
                                    document.querySelector("#stage-source").click();
                                    await waitFor(() => !document.querySelector("#review-panel").hidden, "restage with refreshed generation after explicit cancellation");
                                    if (editor.value !== newerDraft)
                                        throw new Error("restaging after cancellation changed the source draft");
                                    document.querySelector("#cancel-review").click();
                                    await waitFor(() => document.querySelector("#review-panel").hidden, "final candidate cancellation");
                                    done({saved: true, order: rows().map(row => row.dataset.installationId)});
                                } else {
                                    await waitFor(() => !!rowNamed("<img src=x onerror=globalThis.injected=true>") && !!rowNamed("Ordering companion"), "persisted customization rows");
                                    rowNamed("<img src=x onerror=globalThis.injected=true>").querySelector(".item-select").click();
                                    await waitFor(() => document.querySelector("#editor-context").textContent.includes("Editing "), "persisted source selection");
                                    if (editor.value !== fixture.source || globalThis.customizationSourceMustNotRun === true || document.querySelector("img"))
                                        throw new Error("restart, rendering, or execution check failed");
                                    const persistedOrder = rows().filter(row => row.dataset.kind === "script").map(row => row.dataset.installationId);
                                    if (JSON.stringify(persistedOrder) !== JSON.stringify(fixture.expectedOrder))
                                        throw new Error(`order did not persist: expected ${JSON.stringify(fixture.expectedOrder)}, received ${JSON.stringify(persistedOrder)}`);
                                    document.querySelector("#tab-style").click();
                                    await waitFor(() => !!rowNamed("Ordering style A") && !!rowNamed("Ordering style B"), "persisted style rows");

                                    await saveSource("script", fixture.largeValuesSource, "Large values backup limit fixture");

                                    done({persisted: true});
                                }
                            } catch (error) { done({error: String(error)}); }
                        })();
                        """,
                        {"passNumber": pass_number, "source": source, "origin": origin, "orderingSource": ordering_source, "largeValuesSource": large_values_source, "styleA": STYLE_A, "styleB": STYLE_B, "expectedOrder": expected_order, "pageUrl": page_url},
                    )
                    if "error" in result:
                        print(f"WebDriver diagnostic pass {pass_number}: {result['error']}")
                        for database_path in profile.rglob("*"):
                            if not database_path.is_file() or database_path.suffix not in (".sqlite", ".db"):
                                continue
                            try:
                                connection = sqlite3.connect(database_path)
                                tables = {row[0] for row in connection.execute("SELECT name FROM sqlite_master WHERE type='table'")}
                                if "CustomizationInstallations" in tables:
                                    rows = connection.execute("SELECT id, active_revision FROM CustomizationInstallations ORDER BY id").fetchall()
                                    revisions = connection.execute("SELECT id, revision, name, staged FROM CustomizationRevisions ORDER BY id, revision").fetchall()
                                    print(f"Profile database {database_path}: installations={rows!r}, revisions={revisions!r}")
                                connection.close()
                            except sqlite3.Error as database_error:
                                print(f"Could not inspect {database_path}: {database_error}")
                    assert "error" not in result, result

                    if pass_number == 0:
                        assert result.get("saved") is True, result
                        page_handle = command("window/new", {"type": "tab"})["handle"]

                        def switch(handle):
                            command("window", {"handle": handle})

                        def page_state():
                            return execute("return {scriptOrder: [...document.childNodes].filter(node => node.nodeType === Node.COMMENT_NODE).map(node => node.data).filter(value => value.startsWith('customization-order-')).join(','), styleColor: getComputedStyle(document.querySelector('#ordering-style-probe')).color, url: location.href}")

                        def wait_for_page_state(expected, label):
                            deadline = time.monotonic() + 20
                            observed = None
                            while time.monotonic() < deadline:
                                observed = page_state()
                                if observed == expected:
                                    return observed
                                time.sleep(0.05)
                            raise AssertionError(f"Timed out waiting for {label}: observed={observed!r}, expected={expected!r}")

                        initial = {"scriptOrder": "customization-order-A,customization-order-B", "styleColor": "rgb(0, 0, 255)", "url": page_url}
                        reordered = {"scriptOrder": "customization-order-B,customization-order-A", "styleColor": "rgb(255, 0, 0)", "url": page_url + "?reordered"}
                        reversed_state = {"scriptOrder": "customization-order-A,customization-order-B", "styleColor": "rgb(0, 0, 255)", "url": page_url + "?reversed"}
                        first_reorder_live_state = {"scriptOrder": initial["scriptOrder"], "styleColor": "rgb(255, 0, 0)", "url": page_url}
                        second_reorder_live_state = {"scriptOrder": reordered["scriptOrder"], "styleColor": "rgb(0, 0, 255)", "url": page_url + "?reordered"}

                        def move_item(tab_selector, item_name, direction):
                            switch(manager_handle)
                            result = execute_async(
                                """
                                const [tabSelector, itemName, direction] = arguments;
                                const done = arguments[arguments.length - 1];
                                const list = document.querySelector("#customization-list");
                                const rows = () => [...list.querySelectorAll(".list-row")];
                                const rowNamed = () => rows().find(row => row.querySelector(".item-select")?.textContent.includes(itemName));
                                const waitFor = (predicate, label) => new Promise((resolve, reject) => {
                                    const deadline = Date.now() + 15000;
                                    const poll = () => {
                                        if (predicate()) return resolve();
                                        if (Date.now() >= deadline) return reject(new Error(`Timed out waiting for ${label}`));
                                        setTimeout(poll, 25);
                                    };
                                    poll();
                                });
                                (async () => {
                                    try {
                                        document.querySelector(tabSelector).click();
                                        await waitFor(() => !!rowNamed(), `${itemName} row`);
                                        const before = rows().map(row => row.dataset.installationId);
                                        const row = rowNamed();
                                        const button = row.querySelector(`.order-button[aria-label^="Move ${direction}"]`);
                                        if (!button) throw new Error(`${direction} control missing for ${itemName}`);
                                        button.click();
                                        await waitFor(() => {
                                            const after = rows().map(item => item.dataset.installationId);
                                            return after.length === before.length && after.some((id, index) => id !== before[index]);
                                        }, `${itemName} order update`);
                                        done({moved: true});
                                    } catch (error) { done({error: String(error)}); }
                                })();
                                """,
                                tab_selector,
                                item_name,
                                direction,
                            )
                            assert result.get("moved") is True, result

                        def ensure_order(tab_selector, first_name, second_name):
                            switch(manager_handle)
                            execute(f"document.querySelector('{tab_selector}').click(); true")
                            deadline = time.monotonic() + 15
                            names = []
                            while time.monotonic() < deadline:
                                names = execute("return [...document.querySelectorAll('#customization-list .list-row .item-select')].map(item => item.textContent)")
                                if any(first_name in name for name in names) and any(second_name in name for name in names):
                                    break
                                time.sleep(0.05)
                            first_index = next(index for index, name in enumerate(names) if first_name in name)
                            second_index = next(index for index, name in enumerate(names) if second_name in name)
                            if first_index > second_index:
                                move_item(tab_selector, first_name, "earlier")

                        ensure_order("#tab-script", "<img src=x onerror=globalThis.injected=true>", "Ordering companion")
                        ensure_order("#tab-style", "Ordering style A", "Ordering style B")
                        switch(page_handle)
                        command("url", {"url": page_url})
                        wait_for_page_state(initial, "initial script and stylesheet order")

                        move_item("#tab-script", "<img src=x onerror=globalThis.injected=true>", "later")
                        move_item("#tab-style", "Ordering style A", "later")
                        switch(page_handle)
                        wait_for_page_state(first_reorder_live_state, "live stylesheet update without rerunning scripts")
                        command("url", {"url": page_url + "?reordered"})
                        wait_for_page_state(reordered, "reordered script and stylesheet order")

                        move_item("#tab-script", "<img src=x onerror=globalThis.injected=true>", "earlier")
                        move_item("#tab-style", "Ordering style A", "earlier")
                        switch(page_handle)
                        wait_for_page_state(second_reorder_live_state, "reversed live stylesheet update without rerunning scripts")
                        command("url", {"url": page_url + "?reversed"})
                        wait_for_page_state(reversed_state, "reversed script and stylesheet order")
                        switch(manager_handle)
                        execute("document.querySelector('#tab-script').click(); true")
                        deadline = time.monotonic() + 15
                        while time.monotonic() < deadline:
                            expected_order = execute("return [...document.querySelectorAll('#customization-list .list-row')].map(row => row.dataset.installationId)")
                            if len(expected_order) == 4:
                                break
                            time.sleep(0.05)
                        assert len(expected_order) == 4 and {"gribble-youtube-windowed-fullscreen", "gribble-github-repository-file-list"}.issubset(expected_order), f"final script order including both bundled scripts was not available: {expected_order!r}"

                        # Keep this page's list tokens stale while a second manager page
                        # changes one row. The stale DOM checkbox action must be rejected,
                        # refreshed from the store, and reported as unapplied.
                        stale_manager_handle = command("window/new", {"type": "tab"})["handle"]
                        switch(stale_manager_handle)
                        command("url", {"url": "about:customization?kind=script"})
                        stale_update = execute_async(
                            """
                            const done = arguments[arguments.length - 1];
                            const waitFor = (predicate, label) => new Promise((resolve, reject) => {
                                const deadline = Date.now() + 15000;
                                const poll = () => {
                                    if (predicate()) return resolve();
                                    if (Date.now() >= deadline) return reject(new Error(`Timed out waiting for ${label}`));
                                    setTimeout(poll, 25);
                                };
                                poll();
                            });
                            const send = (name, payload, responseName) => new Promise((resolve, reject) => {
                                const requestId = `mutation-race-${Date.now()}-${Math.floor(Math.random() * Number.MAX_SAFE_INTEGER).toString(36)}`;
                                const timeout = setTimeout(() => reject(new Error(`Timed out waiting for ${name}`)), 15000);
                                const listener = event => {
                                    if (event.detail?.name !== responseName || event.detail.data?.requestId !== requestId) return;
                                    clearTimeout(timeout);
                                    document.removeEventListener("WebUIMessage", listener);
                                    if (!event.detail.data.success) return reject(new Error(event.detail.data.message || `${name} failed`));
                                    resolve(event.detail.data);
                                };
                                document.addEventListener("WebUIMessage", listener);
                                ladybird.sendMessage(name, {requestId, ...payload});
                            });
                            (async () => {
                                try {
                                    await waitFor(() => {
                                        const rows = [...document.querySelectorAll("#customization-list .list-row")];
                                        const ids = rows.map(row => row.dataset.installationId);
                                        return ids.length === 4 && ids.includes("gribble-youtube-windowed-fullscreen") && ids.includes("gribble-github-repository-file-list");
                                    }, "second manager list including both bundled scripts");
                                    const result = await send("listCustomizations", {
                                        offset: 0, limit: 100, query: "", kind: "script"
                                    }, "customizationsListed");
                                    const item = result.items.find(candidate => candidate.name === "Ordering companion");
                                    if (!item || !item.enabled) throw new Error("expected enabled companion before concurrent update");
                                    await send("setCustomizationEnabled", {
                                        id: item.id,
                                        activeRevision: item.activeRevision,
                                        installationIncarnation: item.installationIncarnation,
                                        mutationGeneration: item.mutationGeneration,
                                        enabled: false,
                                    }, "customizationMutationResult");
                                    done({updated: true});
                                } catch (error) { done({error: String(error)}); }
                            })();
                            """
                        )
                        assert stale_update.get("updated") is True, stale_update

                        switch(manager_handle)
                        stale_dom_result = execute_async(
                            """
                            const done = arguments[arguments.length - 1];
                            const waitFor = (predicate, label) => new Promise((resolve, reject) => {
                                const deadline = Date.now() + 15000;
                                const poll = () => {
                                    if (predicate()) return resolve();
                                    if (Date.now() >= deadline) return reject(new Error(`Timed out waiting for ${label}`));
                                    setTimeout(poll, 25);
                                };
                                poll();
                            });
                            (async () => {
                                try {
                                    const row = [...document.querySelectorAll("#customization-list .list-row")]
                                        .find(candidate => candidate.querySelector(".item-select")?.textContent.includes("Ordering companion"));
                                    const enabled = row?.querySelector(".list-enabled input");
                                    if (!enabled?.checked) throw new Error("expected stale page to still show the old enabled state");
                                    enabled.click();
                                    await waitFor(() => {
                                        const refreshedRow = [...document.querySelectorAll("#customization-list .list-row")]
                                            .find(candidate => candidate.querySelector(".item-select")?.textContent.includes("Ordering companion"));
                                        return !refreshedRow?.querySelector(".list-enabled input")?.checked
                                            && document.querySelector("#global-status")?.textContent.includes("not applied");
                                    }, "stale mutation rejection and authoritative refresh");
                                    done({staleWriteRejected: true});
                                } catch (error) { done({error: String(error)}); }
                            })();
                            """
                        )
                        assert stale_dom_result.get("staleWriteRejected") is True, stale_dom_result
                    else:
                        assert result.get("persisted") is True, result
                        values_handle = command("window/new", {"type": "tab"})["handle"]
                        command("window", {"handle": values_handle})
                        command("url", {"url": page_url})
                        deadline = time.monotonic() + 20
                        values_saved = False
                        while time.monotonic() < deadline:
                            # The userscript runs in an isolated world, so its global completion
                            # marker is intentionally invisible here. A shared DOM comment is added
                            # only after every write promise settles.
                            values_saved = execute("return [...document.childNodes].some(node => node.nodeType === Node.COMMENT_NODE && node.data === 'customization-values-saved')")
                            if values_saved:
                                break
                            time.sleep(0.05)
                        assert values_saved, "userscript did not write the fixture values"
                        large_values_saved = False
                        deadline = time.monotonic() + 20
                        while time.monotonic() < deadline:
                            large_values_saved = execute("return [...document.childNodes].some(node => node.nodeType === Node.COMMENT_NODE && node.data === 'customization-large-values-saved')")
                            if large_values_saved:
                                break
                            time.sleep(0.05)
                        assert large_values_saved, "large-value userscript did not finish its writes"
                        command("window", {"handle": manager_handle})
                        reveal_result = execute_async(
                            """
                            const done = arguments[arguments.length - 1];
                            const waitFor = (predicate, label) => new Promise((resolve, reject) => {
                                const deadline = Date.now() + 15000;
                                const poll = () => {
                                    if (predicate()) return resolve();
                                    if (Date.now() >= deadline) return reject(new Error(`Timed out waiting for ${label}`));
                                    setTimeout(poll, 25);
                                };
                                poll();
                            });
                            const rows = () => [...document.querySelectorAll("#customization-list .list-row")];
                            const rowNamed = name => rows().find(row => row.querySelector(".item-select")?.textContent.includes(name));
                            (async () => {
                                try {
                                    document.querySelector("#tab-script").click();
                                    await waitFor(() => !!rowNamed("<img src=x onerror=globalThis.injected=true>"), "script values row");
                                    rowNamed("<img src=x onerror=globalThis.injected=true>").querySelector(".item-select").click();
                                    await waitFor(() => document.querySelector("#editor-context").textContent.includes("Editing <img src=x onerror=globalThis.injected=true> at revision"), "stored userscript selection");
                                    const keyList = document.querySelector("#stored-value-keys");
                                    const revealPanel = document.querySelector("#stored-value-reveal");
                                    const valueText = document.querySelector("#stored-value-content");
                                    await waitFor(() => !document.querySelector("#stored-values-panel").hidden
                                        && document.querySelector("#editor-context").textContent.includes("Editing <img src=x onerror=globalThis.injected=true> at revision"), "stored-value script selection completion");
                                    if (!revealPanel.hidden || valueText.textContent !== "")
                                        throw new Error("stored values were revealed before an explicit action");
                                    document.querySelector("#load-stored-value-keys").click();
                                    await waitFor(() => keyList.querySelectorAll("li").length === 10, "first stored-value key page");
                                    if (!revealPanel.hidden || valueText.textContent !== "")
                                        throw new Error("listing keys revealed a stored value");
                                    document.querySelector("#next-value-page").click();
                                    await waitFor(() => keyList.querySelectorAll("li").length === 2, "second stored-value key page");
                                    document.querySelector("#previous-value-page").click();
                                    await waitFor(() => keyList.querySelectorAll("li").length === 10, "return to first stored-value key page");
                                    const htmlRow = [...keyList.querySelectorAll("li")].find(row => row.querySelector("span")?.textContent === "html-like");
                                    if (!htmlRow) throw new Error("HTML-like stored value key was not listed");
                                    htmlRow.querySelector("button").click();
                                    await waitFor(() => !revealPanel.hidden, "explicit stored-value reveal");
                                    if (valueText.textContent !== "<img src=x onerror=globalThis.valuePayloadExecuted=true>"
                                        || document.querySelector("img") || globalThis.valuePayloadExecuted === true)
                                        throw new Error("revealed stored value was interpreted as markup");
                                    const deleteButton = htmlRow.querySelectorAll("button")[1];
                                    deleteButton.click();
                                    const confirmation = document.querySelector("#stored-value-delete-confirm");
                                    await waitFor(() => !confirmation.hidden, "explicit deletion confirmation");
                                    if (!htmlRow.isConnected || confirmation.hidden)
                                        throw new Error("delete request did not remain pending explicit confirmation");
                                    document.querySelector("#cancel-delete-stored-value").click();
                                    if (!htmlRow.isConnected || !confirmation.hidden)
                                        throw new Error("canceling value deletion changed the stored key");

                                    const scriptRow = rows().find(row => row.querySelector(".item-select")?.textContent.includes("<img src=x onerror=globalThis.injected=true>"));
                                    const installationId = scriptRow?.dataset.installationId;
                                    if (!installationId) throw new Error("selected userscript has no installation identity");
                                    const staleDelete = await new Promise(resolve => {
                                        const requestId = `stale-delete-${Date.now()}`;
                                        const onMessage = event => {
                                            if (event.detail?.name !== "customizationValueDeleted" || event.detail.data?.requestId !== requestId) return;
                                            document.removeEventListener("WebUIMessage", onMessage);
                                            resolve(event.detail.data);
                                        };
                                        document.addEventListener("WebUIMessage", onMessage);
                                        ladybird.sendMessage("deleteCustomizationValue", {
                                            requestId,
                                            id: installationId,
                                            key: "html-like",
                                            revision: 0,
                                        });
                                    });
                                    if (staleDelete.success || !htmlRow.isConnected)
                                        throw new Error("stale revision deleted a stored value");

                                    deleteButton.click();
                                    await waitFor(() => !confirmation.hidden, "second value deletion confirmation");
                                    document.querySelector("#confirm-delete-stored-value").click();
                                    await waitFor(() => ![...keyList.querySelectorAll("li")].some(row => row.querySelector("span")?.textContent === "html-like"), "confirmed value deletion");
                                    if (!revealPanel.hidden || valueText.textContent !== "")
                                        throw new Error("deleted value remained visible");
                                    rowNamed("Ordering companion").querySelector(".item-select").click();
                                    if (!document.querySelector("#stored-values-panel").hidden || !revealPanel.hidden || valueText.textContent !== "")
                                        throw new Error("prior value remained visible while a different item was loading");
                                    await waitFor(() => document.querySelector("#editor-context").textContent.includes("Editing Ordering companion"), "other installation selection");
                                    document.querySelector("#load-stored-value-keys").click();
                                    await waitFor(() => keyList.querySelectorAll("li").length === 0, "per-installation value isolation");
                                    if (!revealPanel.hidden || valueText.textContent !== "")
                                        throw new Error("selection change retained a previously revealed value");
                                    done({inspected: true});
                                } catch (error) { done({error: String(error)}); }
                            })();
                            """
                        )
                        assert reveal_result.get("inspected") is True, reveal_result

                        export_result = execute_async(
                            """
                            const done = arguments[arguments.length - 1];
                            const requestId = `oversize-export-${Date.now()}`;
                            const onMessage = event => {
                                if (event.detail?.name !== "customizationBackupExported" || event.detail.data?.requestId !== requestId) return;
                                document.removeEventListener("WebUIMessage", onMessage);
                                done(event.detail.data);
                            };
                            document.addEventListener("WebUIMessage", onMessage);
                            ladybird.sendMessage("exportCustomizationBackup", {requestId, includeValues: true});
                            """
                        )
                        assert export_result.get("success") is False and "No backup was created" in export_result.get("message", ""), export_result
                        assert "backup" not in export_result, "oversize value export returned a partial backup"

                        installation_ids = execute(
                            "return [...document.querySelectorAll('#customization-list .list-row')].map(row => [row.querySelector('.item-select')?.textContent, row.dataset.installationId])"
                        )
                        script_orders = execute_async(
                            """
                            const done = arguments[arguments.length - 1];
                            const requestId = `backup-orders-${Date.now()}`;
                            const onMessage = event => {
                                if (event.detail?.name !== "customizationsListed" || event.detail.data?.requestId !== requestId) return;
                                document.removeEventListener("WebUIMessage", onMessage);
                                done(event.detail.data.items);
                            };
                            document.addEventListener("WebUIMessage", onMessage);
                            ladybird.sendMessage("listCustomizations", {requestId, offset: 0, limit: 100, query: "", kind: "script"});
                            """
                        )
                        order_by_id = {item["id"]: item["order"] for item in script_orders}
                        main_id = next(identity for title, identity in installation_ids if "<img src=x onerror=globalThis.injected=true>" in title)
                        companion_id = next(identity for title, identity in installation_ids if "Ordering companion" in title)
                        import_record = {
                            "id": main_id,
                            "kind": "script",
                            "source": source,
                            "enabled": True,
                            "order": order_by_id[main_id],
                            "values": {"html-like": json.dumps("<img src=x onerror=globalThis.valuePayloadExecuted=true>")},
                            "futureRecordField": "ignored fixture metadata",
                        }
                        ordering_record = {
                            "id": companion_id,
                            "kind": "script",
                            "source": ordering_source,
                            "enabled": True,
                            "order": order_by_id[companion_id],
                        }
                        unsupported_backup_path = profile / "unsupported-version.json"
                        unsupported_backup_path.write_text(json.dumps({"format": "ladybird-customizations", "version": 2, "customizations": []}))
                        input_id = execute("const input = document.querySelector('#source-file'); input.hidden = false; return input")
                        command(f"element/{input_id['element-6066-11e4-a52e-4f735466cecf']}/value", {"text": str(unsupported_backup_path)})
                        unsupported_notice = execute_async(
                            """
                            const done = arguments[arguments.length - 1];
                            const deadline = Date.now() + 15000;
                            const poll = () => {
                                const message = document.querySelector('#global-status').textContent;
                                if (message.includes('Unsupported customization backup version')) return done({message});
                                if (Date.now() >= deadline) return done({error: `version rejection timed out: ${message}`});
                                setTimeout(poll, 25);
                            };
                            poll();
                            """
                        )
                        assert "Unsupported customization backup version" in unsupported_notice.get("message", ""), unsupported_notice
                        duplicate_backup_path = profile / "duplicate-id-backup.json"
                        duplicate_backup_path.write_text(json.dumps({
                            "format": "ladybird-customizations",
                            "version": 1,
                            "customizations": [import_record, {**import_record, "source": ordering_source}],
                        }))
                        input_id = execute("const input = document.querySelector('#source-file'); input.hidden = false; window.__duplicateBackupConfirmationCount = 0; window.confirm = () => { ++window.__duplicateBackupConfirmationCount; return true; }; return input")
                        command(f"element/{input_id['element-6066-11e4-a52e-4f735466cecf']}/value", {"text": str(duplicate_backup_path)})
                        duplicate_notice = execute_async(
                            """
                            const done = arguments[arguments.length - 1];
                            const deadline = Date.now() + 15000;
                            const poll = () => {
                                const message = document.querySelector('#global-status').textContent;
                                if (message.includes('duplicate customization IDs'))
                                    return done({message, confirmationCount: window.__duplicateBackupConfirmationCount || 0});
                                if (Date.now() >= deadline)
                                    return done({error: `duplicate-ID preflight timed out: ${message}`});
                                setTimeout(poll, 25);
                            };
                            poll();
                            """
                        )
                        assert "duplicate customization IDs" in duplicate_notice.get("message", ""), duplicate_notice
                        assert "no items were staged" in duplicate_notice.get("message", ""), duplicate_notice
                        assert duplicate_notice.get("confirmationCount") == 0, duplicate_notice

                        malformed_values_backup = profile / "malformed-values-backup.json"
                        malformed_values_backup.write_text(json.dumps({
                            "format": "ladybird-customizations",
                            "version": 1,
                            "customizations": [{**import_record, "values": {"bad": "not-json"}}],
                        }))
                        input_id = execute("const input = document.querySelector('#source-file'); input.hidden = false; window.__malformedValueConfirmationCount = 0; window.confirm = () => { ++window.__malformedValueConfirmationCount; return true; }; return input")
                        command(f"element/{input_id['element-6066-11e4-a52e-4f735466cecf']}/value", {"text": str(malformed_values_backup)})
                        malformed_notice = execute_async(
                            """
                            const done = arguments[arguments.length - 1];
                            const deadline = Date.now() + 15000;
                            const poll = () => {
                                const message = document.querySelector('#global-status').textContent;
                                if (message.includes('not valid serialized data'))
                                    return done({message, confirmationCount: window.__malformedValueConfirmationCount || 0});
                                if (Date.now() >= deadline) return done({error: `malformed value preflight timed out: ${message}`});
                                setTimeout(poll, 25);
                            };
                            poll();
                            """
                        )
                        assert "not valid serialized data" in malformed_notice.get("message", ""), malformed_notice
                        assert malformed_notice.get("confirmationCount") == 0, malformed_notice

                        invalid_variable_backup = profile / "invalid-style-variable-backup.json"
                        invalid_variable_backup.write_text(json.dumps({
                            "format": "ladybird-customizations",
                            "version": 1,
                            "customizations": [{
                                "kind": "style",
                                "source": BACKUP_VARIABLE_STYLE,
                                "enabled": False,
                                "variables": json.dumps({"accent": "url(https://example.test/image.png)"}),
                            }],
                        }))
                        input_id = execute("const input = document.querySelector('#source-file'); input.hidden = false; window.__invalidVariableConfirmations = 0; window.confirm = () => { ++window.__invalidVariableConfirmations; return true; }; return input")
                        command(f"element/{input_id['element-6066-11e4-a52e-4f735466cecf']}/value", {"text": str(invalid_variable_backup)})
                        invalid_variable_notice = execute_async(
                            """
                            const done = arguments[arguments.length - 1];
                            const deadline = Date.now() + 15000;
                            const poll = () => {
                                const message = document.querySelector('#global-status').textContent;
                                if (message.includes('Style variable backup was rejected before staging'))
                                    return done({message, confirmations: window.__invalidVariableConfirmations || 0});
                                if (Date.now() >= deadline) return done({error: `style variable preflight timed out: ${message}`});
                                setTimeout(poll, 25);
                            };
                            poll();
                            """
                        )
                        assert "Style variable backup was rejected before staging" in invalid_variable_notice.get("message", ""), invalid_variable_notice
                        assert invalid_variable_notice.get("confirmations") == 0, invalid_variable_notice
                        assert execute("return [...document.querySelectorAll('#customization-list .list-row')].some(row => row.querySelector('.item-select')?.textContent.includes('Backup variable style'))") is False

                        backup_path = profile / "values-restore-opt-in.json"
                        variable_style_record = {
                            "kind": "style",
                            "source": BACKUP_VARIABLE_STYLE,
                            "enabled": False,
                            "variables": json.dumps({"accent": "#123456"}),
                        }
                        backup_path.write_text(json.dumps({"format": "ladybird-customizations", "version": 1, "futureBackupField": True, "customizations": [import_record, ordering_record, variable_style_record]}))
                        input_id = execute("const input = document.querySelector('#source-file'); input.hidden = false; window.__backupImportConfirmations = []; window.confirm = message => { window.__backupImportConfirmations.push(message); return window.__backupImportConfirmations.length === 1; }; return input")
                        command(f"element/{input_id['element-6066-11e4-a52e-4f735466cecf']}/value", {"text": str(backup_path)})
                        import_notice = execute_async(
                            """
                            const done = arguments[arguments.length - 1];
                            const deadline = Date.now() + 15000;
                            const poll = () => {
                                if (document.querySelector('#global-status').textContent.includes('Stored values were restored for 0 scripts'))
                                    return done({confirmations: window.__backupImportConfirmations || [], status: document.querySelector('#global-status').textContent});
                                if (Date.now() >= deadline)
                                    return done({error: `import completion did not disclose value behavior: ${document.querySelector('#global-status').textContent}`});
                                setTimeout(poll, 25);
                            };
                            poll();
                            """
                        )
                        confirmations = import_notice.get("confirmations", [])
                        assert len(confirmations) == 2, import_notice
                        assert "asked separately for each script" in confirmations[0], import_notice
                        assert "last member value taking effect" in confirmations[0], import_notice
                        assert "Each style's source and variable overrides commit together" in confirmations[0], import_notice
                        assert "required preprocessor output is compiled before that commit" in confirmations[0], import_notice
                        assert "futureBackupField" in confirmations[0] and "futureRecordField" in confirmations[0], import_notice
                        assert "Promotions happen one at a time" in confirmations[0], import_notice
                        assert "atomically replaces every current stored value for this script" in confirmations[1], import_notice
                        assert "Stored values were restored for 0 scripts" in import_notice.get("status", ""), import_notice
                        assert "Style variable overrides were saved with the source for 1 style" in import_notice.get("status", ""), import_notice
                        post_import_keys = execute_async(
                            """
                            const done = arguments[arguments.length - 1];
                            const deadline = Date.now() + 15000;
                            const rows = [...document.querySelectorAll('#customization-list .list-row')];
                            const row = rows.find(item => item.querySelector('.item-select')?.textContent.includes('<img src=x onerror=globalThis.injected=true>'));
                            if (!row) return done({error: 'imported script row missing'});
                            row.querySelector('.item-select').click();
                            const pollSelection = () => {
                                if (!document.querySelector('#editor-context').textContent.includes('Editing <img src=x onerror=globalThis.injected=true> at revision')) {
                                    if (Date.now() >= deadline) return done({error: 'imported script selection timed out'});
                                    return setTimeout(pollSelection, 25);
                                }
                                document.querySelector('#load-stored-value-keys').click();
                                const pollKeys = () => {
                                    const names = [...document.querySelectorAll('#stored-value-keys li span')].map(item => item.textContent);
                                    if (names.includes('value-01')) return done({names});
                                    if (Date.now() >= deadline) return done({error: 'existing values were not visible after import'});
                                    setTimeout(pollKeys, 25);
                                };
                                pollKeys();
                            };
                            pollSelection();
                            """
                        )
                        assert "value-01" in post_import_keys.get("names", []) and "html-like" not in post_import_keys.get("names", []), post_import_keys

                        restore_path = profile / "values-restore-confirmed.json"
                        restore_path.write_text(json.dumps({"format": "ladybird-customizations", "version": 1, "customizations": [import_record]}))
                        input_id = execute("const input = document.querySelector('#source-file'); input.hidden = false; window.__restoreConfirmations = []; window.confirm = message => { window.__restoreConfirmations.push(message); return true; }; return input")
                        command(f"element/{input_id['element-6066-11e4-a52e-4f735466cecf']}/value", {"text": str(restore_path)})
                        restored_notice = execute_async(
                            """
                            const done = arguments[arguments.length - 1];
                            const deadline = Date.now() + 15000;
                            const poll = () => {
                                const status = document.querySelector('#global-status').textContent;
                                if (status.includes('Stored values were restored for 1 script'))
                                    return done({status, confirmations: window.__restoreConfirmations || []});
                                if (Date.now() >= deadline) return done({error: `value restore timed out: ${status}`});
                                setTimeout(poll, 25);
                            };
                            poll();
                            """
                        )
                        assert "Stored values were restored for 1 script" in restored_notice.get("status", ""), restored_notice
                        assert len(restored_notice.get("confirmations", [])) == 2, restored_notice
                        assert "atomically replaces every current stored value" in restored_notice["confirmations"][1], restored_notice
                        restored_keys = execute_async(
                            """
                            const done = arguments[arguments.length - 1];
                            const rows = [...document.querySelectorAll('#customization-list .list-row')];
                            const row = rows.find(item => item.querySelector('.item-select')?.textContent.includes('<img src=x onerror=globalThis.injected=true>'));
                            if (!row) return done({error: 'restored script row missing'});
                            row.querySelector('.item-select').click();
                            const deadline = Date.now() + 15000;
                            const poll = () => {
                                if (!document.querySelector('#editor-context').textContent.includes('Editing <img src=x onerror=globalThis.injected=true> at revision')) {
                                    if (Date.now() >= deadline) return done({error: 'restored script selection timed out'});
                                    return setTimeout(poll, 25);
                                }
                                document.querySelector('#load-stored-value-keys').click();
                                const waitKeys = () => {
                                    const names = [...document.querySelectorAll('#stored-value-keys li span')].map(item => item.textContent);
                                    if (names.includes('html-like')) {
                                        const valueRow = [...document.querySelectorAll('#stored-value-keys li')].find(item => item.querySelector('span')?.textContent === 'html-like');
                                        valueRow.querySelector('button').click();
                                        const waitReveal = () => {
                                            const panel = document.querySelector('#stored-value-reveal');
                                            if (!panel.hidden) return done({names, value: document.querySelector('#stored-value-content').textContent, markupNodes: document.querySelectorAll('img[onerror]').length, executed: window.__valuePayloadExecuted === true});
                                            if (Date.now() >= deadline) return done({error: 'restored value reveal timed out'});
                                            setTimeout(waitReveal, 25);
                                        };
                                        return waitReveal();
                                    }
                                    if (Date.now() >= deadline) return done({error: 'restored value key was not visible', names});
                                    setTimeout(waitKeys, 25);
                                };
                                waitKeys();
                            };
                            poll();
                            """
                        )
                        assert restored_keys.get("names") == ["html-like"], restored_keys
                        assert restored_keys.get("value") == "<img src=x onerror=globalThis.valuePayloadExecuted=true>", restored_keys
                        assert restored_keys.get("markupNodes") == 0 and restored_keys.get("executed") is False, restored_keys
                        command("window", {"handle": values_handle})
                        deletion_observed = False
                        for _ in range(100):
                            deletion_observed = execute("return [...document.childNodes].some(node => node.nodeType === Node.COMMENT_NODE && node.data === 'customization-value-delete-observed')")
                            if deletion_observed:
                                break
                            time.sleep(0.05)
                        assert deletion_observed, "running sibling userscript did not observe manager deletion and reread the missing key"
                        command("window", {"handle": manager_handle})
                        page_handle = command("window/new", {"type": "tab"})["handle"]
                        command("window", {"handle": page_handle})
                        command("url", {"url": page_url + "?after-restart"})
                        expected_restart_state = {"scriptOrder": "customization-order-A,customization-order-B", "styleColor": "rgb(0, 0, 255)", "url": page_url + "?after-restart"}
                        state = wait_for_page_state(expected_restart_state, "runtime order after restart")
                        assert state == expected_restart_state, f"runtime order did not persist across restart: expected={expected_restart_state!r}, observed={state!r}"
                finally:
                    try:
                        helpers["request"](port, "DELETE", f"/session/{session}", {})
                    except Exception:
                        pass
                    process.terminate()
                    try:
                        process.wait(timeout=10)
                    except subprocess.TimeoutExpired:
                        process.kill()
                        process.wait()
    finally:
        page_server.shutdown()
        page_server.server_close()
        page_thread.join(timeout=2)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("webdriver_binary")
    args = parser.parse_args()
    run_test(args.webdriver_binary)


if __name__ == "__main__":
    main()
