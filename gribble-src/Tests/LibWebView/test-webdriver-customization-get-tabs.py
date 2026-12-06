#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

"""Exercise the userscript-owned GM_getTabs/GM.getTabs snapshot on real pages."""

import argparse
import http.server
import json
import os
import runpy
import subprocess
import tempfile
import threading
import time
from pathlib import Path

helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-delete-session.py")))


class FixtureHandler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        body = f"<!doctype html><html><head><title>GM tabs {self.path}</title></head><body>fixture</body></html>".encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *_args):
        pass


def install_script(execute_async, name, source):
    result = execute_async("""
        const [source, name, done] = arguments;
        const deadline = Date.now() + 15000;
        const wait = (predicate, label) => new Promise((resolve, reject) => {
            const poll = () => predicate() ? resolve()
                : Date.now() >= deadline ? reject(new Error(`timed out waiting for ${label}; status=${document.querySelector('#global-status')?.textContent || ''}; review=${document.querySelector('#review-summary')?.textContent || ''}`))
                : setTimeout(poll, 20);
            poll();
        });
        (async () => {
            try {
                await wait(() => !!document.querySelector('#new-script'), 'manager');
                document.querySelector('#new-script').click();
                await wait(() => document.querySelector('#editor-context').textContent.includes('New source is parsed'), 'editor');
                const editor = document.querySelector('#source-editor');
                editor.value = source;
                editor.dispatchEvent(new Event('input', {bubbles: true}));
                document.querySelector('#stage-source').click();
                await wait(() => !document.querySelector('#review-panel').hidden
                    && !document.querySelector('#confirm-save').disabled, 'review');
                for (const grant of document.querySelectorAll('#grant-options input[type=checkbox]'))
                    grant.checked = true;
                document.querySelector('#confirm-save').click();
                const row = () => [...document.querySelectorAll('#customization-list .list-row')]
                    .find(item => item.querySelector('.item-select')?.textContent.includes(name));
                await wait(() => !!row(), 'saved row');
                if (!row().querySelector('.list-enabled input')?.checked) throw new Error('script was not enabled');
                done({saved: true});
            } catch (error) { done({error: String(error)}); }
        })();
    """, source, name)
    assert result.get("saved") is True, result


def run_test(webdriver_binary):
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), FixtureHandler)
    server_thread = threading.Thread(target=server.serve_forever, daemon=True)
    server_thread.start()
    origin = f"http://127.0.0.1:{server.server_address[1]}"
    main_source = f"""// ==UserScript==
// @name GM getTabs snapshot fixture
// @namespace ladybird-gm-get-tabs
// @version 1.0.0
// @match {origin}/*
// @run-at document-end
// @grant GM_getTab
// @grant GM_saveTab
// @grant GM_getTabs
// @grant GM.getTab
// @grant GM.saveTab
// @grant GM.getTabs
// ==/UserScript==
(() => {{
    const root = document.documentElement;
    const owner = location.pathname === '/first' || location.pathname === '/first-reload' ? 'first' : 'second';
    const update = async () => {{
        const current = await GM.getTab();
        current.storage = {{ owner, revision: current.storage?.revision || 1, nested: {{ count: 1 }} }};
        await GM.saveTab(current);
        const snapshot = await GM.getTabs();
        root.dataset.ready = 'true';
        root.dataset.initialCount = String(Object.keys(snapshot).length);
    }};
    document.addEventListener('x04-read', async () => {{
        try {{
            const modern = await GM.getTabs();
            let callbackCount = 0;
            const legacy = await new Promise(resolve => GM_getTabs(tabs => {{ callbackCount += 1; resolve(tabs); }}));
            const keys = Object.keys(modern);
            const legacyMatchesPromise = JSON.stringify(modern) === JSON.stringify(legacy);
            const firstKey = keys.find(key => modern[key].storage?.owner === 'first');
            if (firstKey) modern[firstKey].storage.nested.count = 999;
            const afterMutation = await GM.getTabs();
            const current = await GM.getTab();
            current.storage.revision += 1;
            await GM.saveTab(current);
            const afterSave = await GM.getTabs();
            root.dataset.read = JSON.stringify({{
                keys, canonicalKeys: keys.every(key => /^[1-9][0-9]*$/.test(key)),
                callbackCount, same: legacyMatchesPromise,
                copyStable: !firstKey || afterMutation[firstKey].storage.nested.count === 1,
                owners: keys.map(key => modern[key].storage?.owner).sort(),
                savedRevision: afterSave[keys.find(key => afterSave[key].storage?.owner === owner)].storage.revision
            }});
        }} catch (error) {{ root.dataset.readError = String(error); }}
    }});
    if (owner === 'first') document.addEventListener('x04-count', async () => {{
        const tabs = await GM.getTabs();
        root.dataset.countAfterClose = String(Object.keys(tabs).length);
    }});
    update().catch(error => root.dataset.error = String(error));
}})();
"""
    isolated_source = f"""// ==UserScript==
// @name Independent getTabs installation fixture
// @namespace ladybird-gm-get-tabs
// @version 1.0.0
// @match {origin}/*
// @run-at document-end
// @grant GM.getTabs
// ==/UserScript==
GM.getTabs().then(tabs => document.documentElement.dataset.independentCount = String(Object.keys(tabs).length));
"""
    same_capability_source = f"""// ==UserScript==
// @name getTabs exact grant fixture
// @namespace ladybird-gm-get-tabs
// @version 1.0.0
// @match {origin}/*
// @run-at document-end
// @grant GM_getTab
// @grant GM_saveTab
// ==/UserScript==
document.documentElement.dataset.ungrantedGetTabs = `${{typeof GM_getTabs}}:${{typeof GM.getTabs}}`;
"""

    with tempfile.TemporaryDirectory(prefix="ladybird-gm-get-tabs-") as directory:
        profile = Path(directory)
        (profile / "config").mkdir()
        port = helpers["unused_port"]()
        process = subprocess.Popen([
            webdriver_binary, "--headless", "-l", "127.0.0.1", "-p", str(port), "--profile-path", str(profile),
        ], env={**os.environ, "XDG_DOWNLOAD_DIR": str(profile / "downloads")})
        session = None
        try:
            helpers["wait_for_port"](port)
            session = helpers["create_session"](port)

            def request(method, path, body=None):
                status, payload, raw = helpers["request"](port, method, f"/session/{session}/{path}", body)
                assert status == 200, f"WebDriver {method} {path} failed HTTP {status}: {raw}"
                value = payload["value"]
                if isinstance(value, dict) and value.get("error"):
                    raise AssertionError(f"WebDriver {path} returned {value}")
                return value

            def command(path, body=None):
                return request("POST", path, body or {})

            def execute(script):
                return command("execute/sync", {"script": script, "args": []})

            def execute_async(script, *args):
                return command("execute/async", {"script": script, "args": [*args]})

            def wait_script(script, description, timeout=15):
                deadline = time.monotonic() + timeout
                while time.monotonic() < deadline:
                    result = execute(script)
                    if result:
                        return result
                    time.sleep(0.05)
                raise AssertionError(f"timed out waiting for {description}")

            command("timeouts", {"script": 20000, "pageLoad": 20000})
            primary = request("GET", "window")
            command("url", {"url": "about:customization"})
            install_script(execute_async, "GM getTabs snapshot fixture", main_source)
            install_script(execute_async, "Independent getTabs installation fixture", isolated_source)
            install_script(execute_async, "getTabs exact grant fixture", same_capability_source)

            command("url", {"url": f"{origin}/first"})
            wait_script("return document.documentElement.dataset.ready === 'true'", "first tab storage save")
            wait_script("return document.documentElement.dataset.independentCount !== undefined", "isolated installation snapshot")
            assert execute("return document.documentElement.dataset.initialCount") == "1"
            assert execute("return document.documentElement.dataset.independentCount") == "0", "getTabs leaked another installation's tab data"
            assert execute("return document.documentElement.dataset.ungrantedGetTabs") == "undefined:undefined", "getTab/saveTab grants exposed getTabs"

            second = command("window/new", {"type": "tab"})["handle"]
            command("window", {"handle": second})
            command("url", {"url": f"{origin}/second"})
            wait_script("return document.documentElement.dataset.ready === 'true'", "second tab storage save")
            assert execute("return document.documentElement.dataset.initialCount") == "2", "two same-script tab records were not enumerated"
            execute("document.dispatchEvent(new Event('x04-read')); return true")
            wait_script("return !!document.documentElement.dataset.read || !!document.documentElement.dataset.readError", "snapshot and callback comparison")
            assert execute("return document.documentElement.dataset.readError") is None
            comparison = json.loads(execute("return document.documentElement.dataset.read"))
            assert len(comparison["keys"]) == 2 and len(set(comparison["keys"])) == 2, comparison
            assert comparison["canonicalKeys"] is True, comparison
            assert comparison["callbackCount"] == 1, comparison
            assert comparison["same"] is True, "legacy callback and Promise snapshots differ"
            assert comparison["copyStable"] is True, "mutating a returned nested object changed stored data"
            assert comparison["owners"] == ["first", "second"], comparison
            assert comparison["savedRevision"] == 2, "GM_saveTab update was not reflected by a fresh getTabs snapshot"

            command("window", {"handle": primary})
            command("url", {"url": f"{origin}/first-reload"})
            wait_script("return document.documentElement.dataset.ready === 'true'", "view-owned data after full navigation")
            assert execute("return document.documentElement.dataset.initialCount") == "2", "full navigation discarded view-owned tab data"

            command("window", {"handle": second})
            request("DELETE", "window")
            command("window", {"handle": primary})
            execute("document.dispatchEvent(new Event('x04-count')); return true")
            wait_script("return document.documentElement.dataset.countAfterClose === '1'", "closed view removal from getTabs")
            print("PASS: per-installation getTabs callback/Promise snapshots, copy isolation, updates, close cleanup, and view-owned navigation continuity")
        finally:
            if session is not None:
                try:
                    helpers["request"](port, "DELETE", f"/session/{session}")
                except OSError:
                    pass
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
            server.shutdown()
            server.server_close()
            server_thread.join(timeout=5)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("webdriver_binary")
    args = parser.parse_args()
    run_test(args.webdriver_binary)


if __name__ == "__main__":
    main()
