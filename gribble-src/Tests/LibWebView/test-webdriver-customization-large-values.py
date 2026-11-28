#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

"""Exercise >4 MiB userscript value hydration before author JS, across restart/history.

The fixture stores five independent 900,000-byte ASCII values (4,500,000 bytes
of payload, below the per-installation storage/snapshot ceiling). It reports
only presence, lengths, and FNV-1a checksums; it never returns or logs values.
The page's first author script captures the userscript's synchronous document-
start result. A second WebDriver process reuses the isolated profile to prove
the value snapshot survives restart. A later back traversal verifies that history
population also supplies the complete sidecar before the returned page's first
author script.
"""

import argparse
import http.server
import runpy
import subprocess
import tempfile
import threading
import time
from pathlib import Path

helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-delete-session.py")))

VALUE_COUNT = 5
VALUE_LENGTH = 900_000
VALUE_KEYS = [f"large-value-{index}" for index in range(VALUE_COUNT)]


def payload_for(index):
    prefix = f"{index}:"
    pattern = "0123456789abcdef"
    body_length = VALUE_LENGTH - len(prefix)
    body = (pattern * ((body_length + len(pattern) - 1) // len(pattern)))[:body_length]
    return prefix + body


def fnv1a_ascii(value):
    result = 2166136261
    for byte in value.encode("ascii"):
        result ^= byte
        result = (result * 16777619) & 0xFFFFFFFF
    return f"{result:08x}"


EXPECTED = [{"length": VALUE_LENGTH, "checksum": fnv1a_ascii(payload_for(i))} for i in range(VALUE_COUNT)]


def userscript(origin):
    keys = ",".join(f'"{key}"' for key in VALUE_KEYS)
    return f"""// ==UserScript==
// @name Large saved-value hydration fixture
// @namespace ladybird-large-value-fixture
// @version 1.0.0
// @match {origin}/large-value-page*
// @run-at document-start
// @grant GM_getValue
// @grant GM.setValue
// @grant unsafeWindow
// ==/UserScript==
(function() {{
    const keys = [{keys}];
    const payloadLength = {VALUE_LENGTH};
    const values = keys.map(key => GM_getValue(key, null));
    const checksum = value => {{
        let hash = 2166136261;
        for (let i = 0; i < value.length; ++i) {{
            hash ^= value.charCodeAt(i);
            hash = Math.imul(hash, 16777619);
        }}
        return (hash >>> 0).toString(16).padStart(8, "0");
    }};
    const makePayload = index => {{
        const prefix = `${{index}}:`;
        const pattern = "0123456789abcdef";
        const bodyLength = payloadLength - prefix.length;
        return prefix + pattern.repeat(Math.ceil(bodyLength / pattern.length)).slice(0, bodyLength);
    }};
    if (values.every(value => typeof value === "string")) {{
        unsafeWindow.__largeValueHydration = {{
            phase: "hydrated",
            values: values.map(value => ({{ length: value.length, checksum: checksum(value) }})),
        }};
        return;
    }}

    unsafeWindow.__largeValueHydration = {{
        phase: "partial",
        present: values.map(value => typeof value === "string"),
    }};
    if (new URL(location.href).searchParams.get("phase") !== "seed")
        return;

    (async () => {{
        try {{
            // Keep this fixture within ScriptWorld's bounded optimistic-write queue while
            // still persisting more than 4 MiB across the installation.
            for (let index = 0; index < keys.length; ++index)
                await GM.setValue(keys[index], makePayload(index));
            unsafeWindow.__largeValueSeedComplete = true;
        }} catch (error) {{
            unsafeWindow.__largeValueSeedComplete = false;
            unsafeWindow.__largeValueSeedError = String(error?.message || error);
        }}
    }})();
}})();
"""


class FixtureHandler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        path = self.path.split("?", 1)[0]
        self.server.note_request(path)
        if path not in {"/large-value-page", "/other-page"}:
            self.send_error(404)
            return
        body = b"""<!doctype html><meta charset=utf-8><title>Large value fixture</title>
            <script>
            // This is deliberately the first author script. It records only the
            // sanitized report published by the document-start userscript.
            window.authorCapturedLargeValueHydration = window.__largeValueHydration ?? null;
            window.authorSawUserscriptBeforeScript = !!window.__largeValueHydration;
            </script><body>large value fixture
            <script>window.addEventListener("unload", () => {});</script></body>"""
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *_args):
        pass


def start(webdriver_binary, profile):
    port = helpers["unused_port"]()
    process = subprocess.Popen([webdriver_binary, "--headless", "-l", "127.0.0.1", "-p", str(port), "--profile-path", str(profile)])
    helpers["wait_for_port"](port)
    session = helpers["create_session"](port)
    return process, port, session


def run_test(webdriver_binary):
    page_server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), FixtureHandler)
    page_server.request_counts = {}
    page_server.request_counts_lock = threading.Lock()

    def note_request(path):
        with page_server.request_counts_lock:
            page_server.request_counts[path] = page_server.request_counts.get(path, 0) + 1

    def request_count(path):
        with page_server.request_counts_lock:
            return page_server.request_counts.get(path, 0)

    page_server.note_request = note_request
    page_server.count = request_count
    threading.Thread(target=page_server.serve_forever, daemon=True).start()
    origin = f"http://127.0.0.1:{page_server.server_address[1]}"
    source = userscript(origin)

    try:
        with tempfile.TemporaryDirectory(prefix="ladybird-customization-large-values-") as directory:
            profile = Path(directory)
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
                        return command("execute/async", {"script": script, "args": list(args)})

                    command("timeouts", {"script": 30000, "pageLoad": 30000})
                    if pass_number == 0:
                        command("url", {"url": "about:customization"})
                        execute_async(
                            """
                            const source = arguments[0];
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
                                    await waitFor(() => !!document.querySelector("#new-script"), "customization UI");
                                    document.querySelector("#new-script").click();
                                    await waitFor(() => !!document.querySelector("#source-editor"), "script editor");
                                    const editor = document.querySelector("#source-editor");
                                    editor.value = source;
                                    editor.dispatchEvent(new Event("input", {bubbles: true}));
                                    document.querySelector("#stage-source").click();
                                    await waitFor(() => !document.querySelector("#review-panel").hidden, "script review");
                                    // Installation requires an explicit acknowledgement for every new grant.
                                    for (const grant of document.querySelectorAll("#grant-options input"))
                                        grant.checked = true;
                                    document.querySelector("#confirm-save").click();
                                    await waitFor(() => document.querySelector("#status").textContent.startsWith("Saved."), "grant-reviewed install");
                                    await waitFor(() => [...document.querySelectorAll("#customization-list .list-row")]
                                        .some(row => row.querySelector(".item-select")?.textContent.includes("Large saved-value hydration fixture")), "saved script row");
                                    const row = [...document.querySelectorAll("#customization-list .list-row")]
                                        .find(item => item.querySelector(".item-select")?.textContent.includes("Large saved-value hydration fixture"));
                                    if (!row?.querySelector(".list-enabled input")?.checked)
                                        throw new Error("large value fixture script was not enabled");
                                    done({saved: true});
                                } catch (error) { done({error: String(error)}); }
                            })();
                            """,
                            source,
                        )

                    url = f"{origin}/large-value-page?phase={'seed' if pass_number == 0 else 'verify'}"
                    command("url", {"url": url})
                    if pass_number == 0:
                        # Page's first author script must already see the document-start script's partial marker.
                        early_state = execute("return [window.authorSawUserscriptBeforeScript, window.authorCapturedLargeValueHydration]")
                        assert early_state == [True, {"phase": "partial", "present": [False] * VALUE_COUNT}], early_state
                        deadline = time.monotonic() + 30
                        seeded = False
                        while time.monotonic() < deadline:
                            seeded = execute("return window.__largeValueSeedComplete === true")
                            if seeded:
                                break
                            time.sleep(0.05)
                        if seeded is not True:
                            seed_diagnostic = execute("return [window.__largeValueSeedComplete ?? null, window.__largeValueSeedError ?? null]")
                            assert seeded is True, f"large value writes did not finish committing: {seed_diagnostic!r}"
                    else:
                        observed = execute("return [window.authorSawUserscriptBeforeScript, window.authorCapturedLargeValueHydration]")
                        expected_report = {"phase": "hydrated", "values": EXPECTED}
                        assert observed == [True, expected_report], (
                            "saved values were absent, partial, late, or corrupted; report contains only lengths/checksums: "
                            f"{observed!r}"
                        )

                        # Exercise the separate history-population IPC path with the
                        # same >4 MiB value sidecar. The unload listener forces a fresh
                        # document population rather than restoring a cached document.
                        command("url", {"url": f"{origin}/other-page"})
                        prior_count = page_server.count("/large-value-page")
                        command("back")
                        deadline = time.monotonic() + 20
                        while time.monotonic() < deadline and page_server.count("/large-value-page") == prior_count:
                            time.sleep(0.025)
                        assert page_server.count("/large-value-page") > prior_count, "back traversal did not populate a fresh large-value document"
                        history_observed = execute("return [window.authorSawUserscriptBeforeScript, window.authorCapturedLargeValueHydration]")
                        assert history_observed == [True, expected_report], (
                            "history population omitted, delayed, or corrupted the >4 MiB value sidecar before author JS: "
                            f"{history_observed!r}"
                        )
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


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("webdriver_binary")
    run_test(parser.parse_args().webdriver_binary)


if __name__ == "__main__":
    main()
