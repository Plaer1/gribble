#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

import argparse
import http.server
import json
import runpy
import struct
import subprocess
import tempfile
import threading
import zlib
from pathlib import Path

helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-delete-session.py")))


def png_bytes(width, height):
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)

    scanline = b"\0" + bytes((40, 110, 220, 255)) * width
    raw = scanline * height
    header = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b"")


def run_test(webdriver_binary):
    requests = []

    class Handler(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            requests.append(self.path)
            if self.path == "/page":
                body = b"""<!doctype html><meta charset=utf-8><title>Dynamic rule fixture</title>
                    <script>window.inlineRan = true;</script>
                    <img id=probe src=/pixel.png>
                    """
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            if self.path == "/pixel.png":
                body = png_bytes(1, 1)
                self.send_response(200)
                self.send_header("Content-Type", "image/png")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            self.send_error(404)

        def log_message(self, format, *args):
            pass

    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    base_url = f"http://127.0.0.1:{server.server_port}"

    with tempfile.TemporaryDirectory(prefix="ladybird-dynamic-blocking-") as directory:
        config = Path(directory) / "config"
        config.mkdir()
        (config / "Settings.json").write_text(json.dumps({"contentBlockers": {"enabled": True, "builtInLists": {"easyList": False}}}))
        port = helpers["unused_port"]()
        process = subprocess.Popen([webdriver_binary, "--headless", "-l", "127.0.0.1", "-p", str(port), "--profile-path", directory])
        session = None
        try:
            helpers["wait_for_port"](port)
            session = helpers["create_session"](port)

            def command(path, body):
                status, payload, raw = helpers["request"](port, "POST", f"/session/{session}/{path}", body)
                assert status == 200, f"WebDriver {path} failed with HTTP {status}: {raw}"
                return payload["value"]

            next_dynamic_request_id = 1

            def set_policy(filters, rules):
                nonlocal next_dynamic_request_id
                request_id = next_dynamic_request_id
                next_dynamic_request_id += 1
                command("url", {"url": "about:settings#blocking"})
                return command("execute/async", {
                    "script": """
                    const [filters, rules, requestId, done] = arguments;
                    let snapshot = null;
                    let result = null;
                    const finishIfReady = () => {
                        if (!snapshot || !result) return;
                        document.removeEventListener('WebUIMessage', onSettings);
                        document.removeEventListener('WebUIMessage', onResult);
                        done({...snapshot, saveResult: result});
                    };
                    const onSettings = event => {
                        if (event.detail.name !== 'loadSettings') return;
                        const blockers = event.detail.data.contentBlockers;
                        if (!blockers || blockers.customFilters !== filters || blockers.dynamicRules !== rules) return;
                        snapshot = blockers;
                        finishIfReady();
                    };
                    const onResult = event => {
                        if (event.detail.name !== 'dynamicContentBlockingRulesResult') return;
                        const data = event.detail.data;
                        if (!Number.isSafeInteger(data.requestId) || data.requestId !== requestId || data.rules !== rules || !data.success) return;
                        result = data;
                        finishIfReady();
                    };
                    document.addEventListener('WebUIMessage', onSettings);
                    document.addEventListener('WebUIMessage', onResult);
                    ladybird.sendMessage('setCustomContentBlockerFilters', filters);
                    ladybird.sendMessage('setDynamicContentBlockingRules', {requestId, rules});
                    ladybird.sendMessage('loadCurrentSettings');
                    """,
                    "args": [filters, rules, request_id],
                })

            def set_site_enabled(enabled):
                command("url", {"url": "about:settings#blocking"})
                return command("execute/async", {
                    "script": """
                    const [enabled, done] = arguments;
                    const expectedDisabled = enabled ? [] : ['127.0.0.1'];
                    const receive = event => {
                        if (event.detail.name !== 'loadSettings') return;
                        const sites = event.detail.data.contentBlockers?.disabledSites;
                        if (!sites || JSON.stringify([...sites].sort()) !== JSON.stringify(expectedDisabled)) return;
                        document.removeEventListener('WebUIMessage', receive);
                        done(sites);
                    };
                    document.addEventListener('WebUIMessage', receive);
                    ladybird.sendMessage('setContentBlockerEnabledForSite', {site: '127.0.0.1', enabled});
                    ladybird.sendMessage('loadCurrentSettings');
                    """,
                    "args": [enabled],
                })

            def inspect_page():
                return command("execute/async", {
                    "script": """
                    const done = arguments[0];
                    const started = Date.now();
                    const poll = () => {
                        const image = document.querySelector('#probe');
                        if (image?.complete) return done({inlineRan: window.inlineRan === true, imageWidth: image.naturalWidth, imageComplete: image.complete});
                        if (Date.now() - started > 10000) return done({timeout: true, inlineRan: window.inlineRan === true, imageComplete: image?.complete});
                        setTimeout(poll, 50);
                    };
                    poll();
                    """,
                    "args": [],
                })

            command("timeouts", {"script": 15000})
            command("url", {"url": "about:settings#blocking"})

            static_block = "||127.0.0.1^$image"
            dynamic_allow = "127.0.0.1 * image allow"
            snapshot = set_policy(static_block, dynamic_allow)
            assert snapshot["dynamicRules"] == dynamic_allow, snapshot
            command("url", {"url": f"{base_url}/page"})
            allowed = inspect_page()
            assert allowed.get("imageWidth", 0) > 0, f"Dynamic allow failed to bypass static block: {allowed}"
            assert requests.count("/pixel.png") == 1, requests

            noop_rules = "127.0.0.1 * image noop"
            set_policy(static_block, noop_rules)
            command("url", {"url": "about:settings#blocking"})
            command("url", {"url": f"{base_url}/page"})
            noop = inspect_page()
            assert noop.get("imageComplete") and noop.get("imageWidth") == 0, f"Noop should continue into static blocking: {noop}"
            assert requests.count("/pixel.png") == 1, requests

            exception = "@@||127.0.0.1^$image"
            dynamic_block = "127.0.0.1 * image block"
            set_policy(exception, dynamic_block)
            command("url", {"url": "about:settings#blocking"})
            command("url", {"url": f"{base_url}/page"})
            blocked = inspect_page()
            assert blocked.get("imageComplete") and blocked.get("imageWidth") == 0, f"Dynamic block did not override static exception: {blocked}"
            assert requests.count("/pixel.png") == 1, requests

            set_site_enabled(False)
            command("url", {"url": f"{base_url}/page"})
            bypass = inspect_page()
            assert bypass.get("imageWidth", 0) > 0, f"Site disable did not bypass both policies: {bypass}"
            assert requests.count("/pixel.png") == 2, requests
            set_site_enabled(True)

            csp_filter = "||127.0.0.1^$csp=script-src 'none'"
            dynamic_document_allow = "* * * allow"
            set_policy(csp_filter, dynamic_document_allow)
            command("url", {"url": "about:settings#blocking"})
            command("url", {"url": f"{base_url}/page"})
            csp_allowed = inspect_page()
            assert csp_allowed.get("inlineRan") is True, f"Dynamic allow did not bypass static CSP: {csp_allowed}"

            command("url", {"url": "about:settings#blocking"})
            submitted_rules = "* * * allow\n"
            newer_draft = "127.0.0.1 * image block\n"
            save_race = command("execute/async", {
                "script": """
                const [submitted, draft, done] = arguments;
                const editor = document.querySelector('#dynamic-content-blocking-rules');
                let sawSnapshot = false;
                let result = null;
                const onSnapshot = event => {
                    if (event.detail.name !== 'loadSettings') return;
                    if (event.detail.data.contentBlockers?.dynamicRules !== submitted) return;
                    sawSnapshot = true;
                    maybeFinish();
                };
                const onResult = event => {
                    if (event.detail.name !== 'dynamicContentBlockingRulesResult') return;
                    const data = event.detail.data;
                    if (!Number.isSafeInteger(data.requestId) || data.requestId <= 0 || data.rules !== submitted) return;
                    result = data;
                    maybeFinish();
                };
                document.addEventListener('WebUIMessage', onSnapshot);
                document.addEventListener('WebUIMessage', onResult);
                const finish = () => {
                    if (!sawSnapshot || !result) return;
                    document.removeEventListener('WebUIMessage', onSnapshot);
                    document.removeEventListener('WebUIMessage', onResult);
                    done({snapshot: result.rules, success: result.success, requestId: result.requestId, editorValue: editor.value});
                };
                const maybeFinish = finish;
                editor.value = submitted;
                document.querySelector('#save-dynamic-content-blocking-rules').click();
                editor.value = draft;
                ladybird.sendMessage('loadCurrentSettings');
                """,
                "args": [submitted_rules, newer_draft],
            })
            assert save_race.get("success") is True and save_race.get("snapshot") == submitted_rules, save_race
            assert isinstance(save_race.get("requestId"), int) and save_race["requestId"] > 0, save_race
            assert save_race.get("editorValue") == newer_draft, f"Save acknowledgement overwrote a newer draft: {save_race}"

            previous = set_policy(csp_filter, dynamic_document_allow)
            invalid = command("execute/async", {
                "script": """
                const done = arguments[0];
                document.querySelector('#dynamic-content-blocking-rules').value = 'bad*host * image block';
                const receive = event => {
                    if (event.detail.name !== 'dynamicContentBlockingRulesResult') return;
                    document.removeEventListener('WebUIMessage', receive);
                    done(event.detail.data);
                };
                document.addEventListener('WebUIMessage', receive);
                ladybird.sendMessage('setDynamicContentBlockingRules', {requestId: 99001, rules: 'bad*host * image block'});
                """,
                "args": [],
            })
            assert invalid.get("success") is False, f"Invalid edit was accepted: {invalid}"
            assert invalid.get("requestId") == 99001, f"Invalid edit acknowledgement was not correlated: {invalid}"
            persisted = command("execute/async", {
                "script": """
                const done = arguments[0];
                const receive = event => {
                    if (event.detail.name !== 'loadSettings') return;
                    const rules = event.detail.data.contentBlockers?.dynamicRules;
                    if (rules !== 'bad*host * image block') {
                        document.removeEventListener('WebUIMessage', receive);
                        done(rules);
                    }
                };
                document.addEventListener('WebUIMessage', receive);
                ladybird.sendMessage('loadCurrentSettings');
                """,
                "args": [],
            })
            assert persisted == previous["dynamicRules"], f"Invalid edit changed saved rules: {persisted!r}"
            command("url", {"url": f"{base_url}/page"})
            still_allowed = inspect_page()
            assert still_allowed.get("inlineRan") is True, f"Invalid edit changed active policy: {still_allowed}"

            status, payload, raw = helpers["request"](port, "DELETE", f"/session/{session}")
            assert status == 200 and payload == {"value": None}, f"Delete Session failed: {raw}"
            session = None
        finally:
            if session is not None:
                helpers["request"](port, "DELETE", f"/session/{session}")
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
            server.shutdown()
            server.server_close()
        if process.returncode not in (0, -15):
            raise RuntimeError(f"WebDriver exited with status {process.returncode}")


def main():
    parser = argparse.ArgumentParser(description="Verify dynamic content-blocking policy in headless Ladybird")
    parser.add_argument("webdriver_binary")
    args = parser.parse_args()
    run_test(args.webdriver_binary)


if __name__ == "__main__":
    main()
