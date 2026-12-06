#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

"""Exercise only the browser's navigation-to-.user.js install review flow."""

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
from typing import cast

helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-delete-session.py")))


def userscript(port, name, required_path=None):
    require = f"// @require http://127.0.0.1:{port}{required_path}\n" if required_path else ""
    return f"""// ==UserScript==
// @name {name}
// @namespace ladybird-userjs-install-fixture
// @version 1.0.0
// @match http://127.0.0.1:{port}/never
{require}// @grant none
// ==/UserScript==
void 0;
"""


class FixtureServer(http.server.ThreadingHTTPServer):
    def __init__(self):
        super().__init__(("127.0.0.1", 0), FixtureHandler)
        self.request_counts = {}
        self.completed_counts = {}
        self.lock = threading.Lock()

    def note_request(self, path):
        with self.lock:
            self.request_counts[path] = self.request_counts.get(path, 0) + 1

    def note_completed(self, path):
        with self.lock:
            self.completed_counts[path] = self.completed_counts.get(path, 0) + 1

    def count(self, path):
        with self.lock:
            return self.request_counts.get(path, 0)

    def completed_count(self, path):
        with self.lock:
            return self.completed_counts.get(path, 0)


class FixtureHandler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        server = cast(FixtureServer, self.server)
        path = self.path.split("?", 1)[0]
        if path not in {"/baseline.user.js", "/required.user.js", "/fixture-dependency.js"}:
            self.send_error(404)
            return
        server.note_request(path)
        if path == "/baseline.user.js":
            body = userscript(server.server_address[1], "Dependency-free .user.js fixture").encode()
        elif path == "/required.user.js":
            body = userscript(server.server_address[1], "@require .user.js fixture", "/fixture-dependency.js").encode()
        else:
            body = b"var isolatedInstallDependency = 'loaded';\n"
        self.send_response(200)
        self.send_header("Content-Type", "text/javascript; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        try:
            self.wfile.write(body)
            self.wfile.flush()
        except (BrokenPipeError, ConnectionResetError):
            return
        server.note_completed(path)

    def log_message(self, *_args):
        pass


def run_test(webdriver_binary):
    server = FixtureServer()
    server_thread = threading.Thread(target=server.serve_forever, daemon=True)
    server_thread.start()
    server_port = server.server_address[1]

    with tempfile.TemporaryDirectory(prefix="ladybird-userjs-install-") as directory:
        profile = Path(directory)
        (profile / "config").mkdir()
        webdriver_port = helpers["unused_port"]()
        process = subprocess.Popen([
            webdriver_binary,
            "--headless",
            "-l", "127.0.0.1",
            "-p", str(webdriver_port),
            "--profile-path", str(profile),
        ])
        session = None
        try:
            helpers["wait_for_port"](webdriver_port)
            session = helpers["create_session"](webdriver_port)

            def request(method, path, body=None):
                status, payload, raw_text = helpers["request"](webdriver_port, method, f"/session/{session}/{path}", body)
                assert status == 200, f"WebDriver {method} {path} failed with HTTP {status}: {raw_text}"
                value = payload.get("value")
                if isinstance(value, dict) and value.get("error"):
                    raise AssertionError(f"WebDriver {path} returned {value}")
                return value

            def command(path, body=None):
                return request("POST", path, body or {})

            def execute(script):
                return command("execute/sync", {"script": script, "args": []})

            def wait_for(script, label, timeout=15):
                deadline = time.monotonic() + timeout
                last_value = None
                while time.monotonic() < deadline:
                    last_value = execute(script)
                    if last_value:
                        return last_value
                    time.sleep(0.05)
                diagnostic = execute("""
                    const panel = document.querySelector('#review-panel');
                    return {
                        url: location.href,
                        status: document.querySelector('#global-status')?.textContent || '',
                        reviewPanelHidden: panel?.hidden ?? null,
                    };
                """)
                counts = {
                    path: {"requests": server.count(path), "completed": server.completed_count(path)}
                    for path in ("/baseline.user.js", "/required.user.js", "/fixture-dependency.js")
                }
                raise AssertionError(
                    f"Timed out waiting for {label}; last value={last_value!r}; "
                    f"page={diagnostic!r}; fixture response counts={counts!r}"
                )

            command("timeouts", {"script": 10000, "pageLoad": 20000})
            command("url", {"url": "about:customization"})
            wait_for("return !!document.querySelector('#new-script')", "customization UI")

            def install_from_url(path, name, expected_response_counts):
                command("url", {"url": f"http://127.0.0.1:{server_port}{path}"})
                review = wait_for(f"""
                    return location.href.startsWith('about:customization')
                        && !document.querySelector('#review-panel')?.hidden
                        && document.querySelector('#source-editor')?.value.includes({json.dumps(name)});
                """, f"review for {name}")
                assert review is True
                for response_path, expected_count in expected_response_counts.items():
                    assert server.count(response_path) == expected_count, f"{response_path} should be requested {expected_count} times, got {server.count(response_path)}"
                    assert server.completed_count(response_path) == expected_count, f"{response_path} response should complete {expected_count} times, got {server.completed_count(response_path)}"

                confirmation = execute("""
                    const panel = document.querySelector('#review-panel');
                    const button = document.querySelector('#confirm-save');
                    const summary = document.querySelector('#review-summary')?.textContent || '';
                    if (!panel || panel.hidden || !button || button.disabled)
                        return { ready: false, panelHidden: panel?.hidden ?? null, disabled: button?.disabled ?? null, summary };
                    button.click();
                    return { ready: true, summary };
                """)
                assert confirmation and confirmation.get("ready") is True, f"review was not confirmable: {confirmation!r}"
                wait_for(f"""
                    return [...document.querySelectorAll('#customization-list .list-row')]
                        .some(row => row.textContent.includes({json.dumps(name)}));
                """, f"saved row for {name}")
                for response_path, expected_count in expected_response_counts.items():
                    assert server.count(response_path) == expected_count and server.completed_count(response_path) == expected_count, f"confirmation unexpectedly refetched {response_path}"

            install_from_url("/baseline.user.js", "Dependency-free .user.js fixture", {
                "/baseline.user.js": 2,  # Initial document navigation and the manager's source fetch.
            })
            install_from_url("/required.user.js", "@require .user.js fixture", {
                "/required.user.js": 2,  # Initial document navigation and the manager's source fetch.
                "/fixture-dependency.js": 1,
            })
            print("PASS: isolated dependency-free and @require .user.js reviews fetched both source paths twice (navigation plus manager fetch), fetched the dependency once, and saved without another fetch")
        finally:
            if session is not None:
                try:
                    helpers["request"](webdriver_port, "DELETE", f"/session/{session}")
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


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("webdriver_binary")
    args = parser.parse_args()
    run_test(args.webdriver_binary)


if __name__ == "__main__":
    main()
