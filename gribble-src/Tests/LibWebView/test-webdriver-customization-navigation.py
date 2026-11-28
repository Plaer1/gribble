#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

import argparse
import http.server
import os
import runpy
import subprocess
import tempfile
import threading
import time
from pathlib import Path
from typing import cast

helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-delete-session.py")))


class TestPageServer(http.server.ThreadingHTTPServer):
    def __init__(self):
        super().__init__(("", 0), TestPageHandler)
        self.request_counts = {}
        self.completed_download_counts = {}
        self.request_counts_lock = threading.Lock()

    def note_request(self, path):
        with self.request_counts_lock:
            self.request_counts[path] = self.request_counts.get(path, 0) + 1
            return self.request_counts[path]

    def count(self, path):
        with self.request_counts_lock:
            return self.request_counts.get(path, 0)

    def note_download_complete(self, path):
        with self.request_counts_lock:
            self.completed_download_counts[path] = self.completed_download_counts.get(path, 0) + 1

    def download_complete_count(self, path):
        with self.request_counts_lock:
            return self.completed_download_counts.get(path, 0)


class TestPageHandler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        server = cast(TestPageServer, self.server)
        path = self.path.split("?", 1)[0]
        server.note_request(path)
        if path.startswith("/download-"):
            body = b"customization navigation bridge download fixture\n"
            self.send_response(200)
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("Content-Disposition", f'attachment; filename="{path.rsplit("/", 1)[-1]}.bin"')
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)
            server.note_download_complete(path)
            return
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(
            f"""<!doctype html>
<html><head><title>Customization navigation fixture</title>
<script>
const runCount = localStorage.getItem("customization-runs:{path}");
window.authorSawStartRunCount = runCount;
window.authorSawPrivateGlobal = typeof window.__customizationPrivateGlobal;
window.addEventListener("unload", () => {{}});
</script></head><body><p>{path}</p></body></html>""".encode()
        )

    def log_message(self, *_args):
        pass


def start_webdriver(webdriver_binary, profile):
    port = helpers["unused_port"]()
    downloads_directory = profile / "downloads"
    downloads_directory.mkdir(parents=True, exist_ok=True)
    process = subprocess.Popen([
        webdriver_binary,
        "--headless",
        "-l",
        "127.0.0.1",
        "-p",
        str(port),
        "--profile-path",
        str(profile),
    ], env={**os.environ, "XDG_DOWNLOAD_DIR": str(downloads_directory)})
    helpers["wait_for_port"](port)
    session = helpers["create_session"](port)
    return process, port, session


def run_test(webdriver_binary):
    server = TestPageServer()
    server_thread = threading.Thread(target=server.serve_forever, daemon=True)
    server_thread.start()
    port = server.server_address[1]
    matching_origin = f"http://127.0.0.1:{port}"
    nonmatching_origin = f"http://localhost:{port}"
    source = f"""// ==UserScript==
// @name navigation bridge fixture
// @namespace ladybird-test
// @version 1.0.0
// @match {matching_origin}/*
// @run-at document-start
// @grant none
// ==/UserScript==
const key = "customization-runs:" + location.pathname;
const count = Number(localStorage.getItem(key) || "0") + 1;
localStorage.setItem(key, String(count));
globalThis.__customizationPrivateGlobal = true;
"""

    with tempfile.TemporaryDirectory(prefix="ladybird-customization-navigation-") as directory:
        process, webdriver_port, session = start_webdriver(webdriver_binary, Path(directory))
        try:
            def command(path, body=None):
                status, payload, raw = helpers["request"](webdriver_port, "POST", f"/session/{session}/{path}", body or {})
                assert status == 200, f"WebDriver {path} failed with HTTP {status}: {raw}"
                value = payload["value"]
                if isinstance(value, dict) and value.get("error"):
                    raise AssertionError(f"WebDriver {path} returned {value}")
                return value

            def execute(script):
                return command("execute/sync", {"script": script, "args": []})

            command("timeouts", {"script": 20000, "pageLoad": 30000})
            command("url", {"url": "about:customization"})
            command("execute/async", {
                "script": """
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
                        const editor = document.querySelector("#source-editor");
                        document.querySelector("#new-script").click();
                        editor.value = source;
                        editor.dispatchEvent(new Event("input", {bubbles: true}));
                        document.querySelector("#stage-source").click();
                        await waitFor(() => !document.querySelector("#review-panel").hidden, "script metadata review");
                        document.querySelector("#confirm-save").click();
                        const findRow = () => [...document.querySelectorAll(".list-row")]
                            .find(row => row.textContent.includes("navigation bridge fixture"));
                        await waitFor(() => !!findRow(), "saved enabled script");
                        const row = findRow();
                        if (!row.querySelector(".list-enabled input")?.checked)
                            throw new Error("new script was not enabled after reviewed save");
                        done({saved: true});
                    } catch (error) { done({error: String(error)}); }
                })();
                """,
                "args": [source],
            })

            command("url", {"url": f"{matching_origin}/page-a"})
            observed = execute("return [window.authorSawStartRunCount, window.authorSawPrivateGlobal]")
            assert observed == ["1", "undefined"], f"document-start ordering or world isolation failed: {observed!r}"

            # Trigger each attachment from a timer in the live document. Direct
            # WebDriver navigation to an attachment waits for a page load that
            # correctly never occurs, so it cannot be used as the driver command.
            for download_index in range(10):
                download_path = f"/download-{download_index}"
                execute(f"setTimeout(() => {{ location.href = {download_path!r}; }}, 0); return true")
                downloaded_file = Path(directory) / "downloads" / f"download-{download_index}.bin"
                for _ in range(400):
                    if server.download_complete_count(download_path) == 1 and downloaded_file.exists():
                        break
                    time.sleep(0.025)
                assert server.download_complete_count(download_path) == 1 and downloaded_file.exists(), f"attachment {download_path} did not finish"
                assert downloaded_file.read_bytes() == b"customization navigation bridge download fixture\n", f"attachment {download_path} was not fully saved"
            assert all(server.count(f"/download-{index}") == 1 for index in range(10)), "not all download responses were requested"

            command("url", {"url": f"{matching_origin}/page-b"})
            observed = execute("return [window.authorSawStartRunCount, window.authorSawPrivateGlobal]")
            assert observed == ["1", "undefined"], f"second document start or world isolation failed: {observed!r}"

            command("back")
            deadline = threading.Event()
            for _ in range(200):
                if server.count("/page-a") >= 2:
                    break
                deadline.wait(0.025)
            assert server.count("/page-a") >= 2, "history traversal restored the old document instead of populating a new document"
            observed = execute("return [window.authorSawStartRunCount, window.authorSawPrivateGlobal]")
            assert observed == ["2", "undefined"], f"history population did not receive a fresh isolated snapshot: {observed!r}"

            command("url", {"url": f"{nonmatching_origin}/nonmatching"})
            observed = execute("return [window.authorSawStartRunCount, window.authorSawPrivateGlobal]")
            assert observed == [None, "undefined"], f"host-mismatched script ran: {observed!r}"

            command("url", {"url": "about:customization"})
            command("execute/async", {
                "script": """
                const done = arguments[arguments.length - 1];
                const waitFor = (predicate, label) => new Promise((resolve, reject) => {
                    const deadline = Date.now() + 12000;
                    const poll = () => {
                        try {
                            if (predicate()) return resolve();
                        } catch (error) {
                            return reject(error);
                        }
                        if (Date.now() >= deadline) return reject(new Error(`Timed out waiting for ${label}`));
                        setTimeout(poll, 25);
                    };
                    poll();
                });
                (async () => {
                    try {
                        const findRow = () => [...document.querySelectorAll(".list-row")]
                            .find(candidate => candidate.textContent.includes("navigation bridge fixture"));
                        let disabled = false;
                        await waitFor(() => {
                            const row = findRow();
                            const enabled = row?.querySelector(".list-enabled input");
                            if (!row?.isConnected || !enabled) return false;
                            if (!enabled.checked) throw new Error("script unexpectedly disabled before disable check");
                            // The manager can replace its rows when an earlier
                            // asynchronous list refresh completes. Click in the
                            // same task that observes the connected row so a
                            // stale reference cannot turn readiness into a
                            // misleading disappearance error.
                            enabled.click();
                            disabled = true;
                            return true;
                        }, "connected saved script row after returning to manager");
                        if (!disabled) throw new Error("script disable action did not run");
                        await waitFor(() => document.querySelector("#global-status")?.textContent.includes("Enablement saved"), "disabled stored state");
                        done({disabled: true});
                    } catch (error) { done({error: String(error)}); }
                })();
                """,
                "args": [],
            })
            command("url", {"url": f"{matching_origin}/disabled"})
            observed = execute("return [window.authorSawStartRunCount, window.authorSawPrivateGlobal]")
            assert observed == [None, "undefined"], f"disabled script ran: {observed!r}"
        finally:
            try:
                helpers["request"](webdriver_port, "DELETE", f"/session/{session}", {})
            except Exception:
                pass
            process.terminate()
            try:
                process.wait(timeout=10)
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
