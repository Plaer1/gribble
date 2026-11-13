#!/usr/bin/env python3
# Copyright (c) 2026-present, the Ladybird developers.
# SPDX-License-Identifier: BSD-2-Clause
"""Focused public-UI proof for root script/style site gates and legacy install overrides.

The fresh profile receives customizationSites before the browser starts. All scripts
and styles are then installed through about:customization. The unrelated-host
ALLOW check is a direct top-level WebDriver navigation, never a redirect or iframe,
so browser-owned destination proof remains native and exact.
"""

import argparse
import http.server
import json
import runpy
import sqlite3
import subprocess
import tempfile
import threading
from pathlib import Path

policy_helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-customization-site-policy.py")))
driver_helpers = policy_helpers["helpers"]


class GateHandler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        path = self.path.split("?", 1)[0]
        self.server.note(path, self.headers.get("Host", ""))
        if path == "/favicon.ico":
            self.send_response(204)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        if path != "/final":
            self.send_error(404)
            return
        body = b"""<!doctype html><meta charset=utf-8><title>Root site gate fixture</title>
          <style>.probe { color: rgb(0, 0, 0); outline-style: none; width: 16px; height: 16px; }</style>
          <div class=probe id=probe>gate target</div>
          <script>window.__gateHost = location.hostname;</script>"""
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *_args):
        pass


def start(webdriver_binary, profile):
    process, port = driver_helpers["launch_webdriver"](webdriver_binary, "--headless", "--profile-path", str(profile))
    try:
        session = driver_helpers["create_session"](port)
    except BaseException:
        process.terminate()
        try:
            process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
        raise
    return process, port, session


def command(driver_port, session, method, path, body=None):
    status, payload, raw = driver_helpers["request"](driver_port, method, f"/session/{session}/{path}", body)
    assert status == 200, f"WebDriver {method} {path} failed with HTTP {status}: {raw}"
    return payload["value"]


def install(driver_port, session, kind, source, name):
    policy_helpers["install_one"](driver_port, session, kind, source, name)


def userscript(name, port, global_name):
    return f"""// ==UserScript==
// @name {name}
// @namespace root-site-gate-fixture
// @version 1.0
// @match http://localhost:{port}/*
// @match http://127.0.0.1:{port}/*
// @run-at document-start
// @grant unsafeWindow
// ==/UserScript==
unsafeWindow.{global_name} = true;
"""


ROOT_STYLE = """/* ==UserStyle==
@name Root gate style
@namespace root-site-gate-fixture
@version 1.0
==/UserStyle== */
.probe { color: rgb(210, 25, 50) !important; }
"""

INSTALL_STYLE = """/* ==UserStyle==
@name Per-install excluded style
@namespace root-site-gate-fixture
@version 1.0
==/UserStyle== */
.probe { outline: 5px solid rgb(12, 34, 56) !important; }
"""


def install_override(profile, name, host):
    db_path = next(path for path in profile.rglob("*") if path.is_file() and path.suffix in {".sqlite", ".db"} and policy_helpers["_has_customization_table"](path))
    connection = sqlite3.connect(db_path)
    try:
        row = connection.execute(
            """SELECT i.id FROM CustomizationInstallations AS i
               JOIN CustomizationRevisions AS r ON r.id = i.id AND r.revision = i.active_revision
               WHERE r.name = ? AND r.staged = 0""",
            (name,),
        ).fetchone()
        assert row, f"active install not found: {name}"
        connection.execute(
            "INSERT INTO CustomizationSiteOverrides (installation_id, canonical_host) VALUES (?, ?)",
            (row[0], host),
        )
        connection.commit()
    finally:
        connection.close()


def install_base_items(webdriver_binary, profile, port):
    process, driver_port, session = start(webdriver_binary, profile)
    try:
        command(driver_port, session, "POST", "timeouts", {"script": 20000, "pageLoad": 30000})
        command(driver_port, session, "POST", "url", {"url": "about:customization"})
        install(driver_port, session, "script", userscript("Root gate script", port, "__rootGateRan"), "Root gate script")
        install(driver_port, session, "script", userscript("Allowed sibling script", port, "__allowedSiblingRan"), "Allowed sibling script")
        install(driver_port, session, "script", userscript("Per-install excluded script", port, "__perInstallRan"), "Per-install excluded script")
        install(driver_port, session, "style", ROOT_STYLE, "Root gate style")
        install(driver_port, session, "style", INSTALL_STYLE, "Per-install excluded style")
    finally:
        process.terminate()
        process.wait(timeout=10)


def run_test(webdriver_binary):
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), GateHandler)
    server.request_log = []
    server.log_lock = threading.Lock()
    server.note = lambda path, host: _record(server, path, host)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    port = server.server_port
    try:
        with tempfile.TemporaryDirectory(prefix="ladybird-customization-root-site-gates-") as temp:
            profile = Path(temp)
            config = profile / "config"
            config.mkdir()
            settings_path = config / "Settings.json"
            settings_path.write_text(json.dumps({
                "firstRunComplete": True,
                "customizationSites": {
                    "disabledScriptSites": ["localhost"],
                    "disabledStyleSites": ["127.0.0.1"],
                },
            }))

            # The profile-level host gates are present before the first browser launch.
            install_base_items(webdriver_binary, profile, port)
            install_override(profile, "Per-install excluded script", "127.0.0.1")
            install_override(profile, "Per-install excluded style", "localhost")

            process, driver_port, session = start(webdriver_binary, profile)
            try:
                command(driver_port, session, "POST", "timeouts", {"script": 20000, "pageLoad": 30000})
                command(driver_port, session, "POST", "url", {"url": "about:customization"})
                # This new installation is created after the root gate has been loaded
                # and remains subject to it on the next document navigation.
                install(driver_port, session, "script", userscript("Future root-gated script", port, "__futureGateRan"), "Future root-gated script")

                command(driver_port, session, "POST", "url", {"url": f"http://localhost:{port}/final"})
                localhost = command(driver_port, session, "POST", "execute/sync", {"script": """
                    const probe = getComputedStyle(document.querySelector('#probe'));
                    return {host: location.hostname, root: !!window.__rootGateRan,
                      sibling: !!window.__allowedSiblingRan, perInstall: !!window.__perInstallRan,
                      future: !!window.__futureGateRan, color: probe.color, outline: probe.outlineStyle};
                """, "args": []})
                assert localhost == {
                    "host": "localhost", "root": False, "sibling": False,
                    "perInstall": False, "future": False,
                    "color": "rgb(210, 25, 50)", "outline": "none",
                }, f"localhost root gate/per-install behavior mismatch: {localhost!r}"

                # Direct top-level navigation to the unrelated host exercises normal
                # native browser-owned request admission, not redirect or iframe fallback.
                command(driver_port, session, "POST", "url", {"url": f"http://127.0.0.1:{port}/final"})
                ipv4 = command(driver_port, session, "POST", "execute/sync", {"script": """
                    const probe = getComputedStyle(document.querySelector('#probe'));
                    return {host: location.hostname, root: !!window.__rootGateRan,
                      sibling: !!window.__allowedSiblingRan, perInstall: !!window.__perInstallRan,
                      future: !!window.__futureGateRan, color: probe.color, outline: probe.outlineStyle};
                """, "args": []})
                assert ipv4 == {
                    "host": "127.0.0.1", "root": True, "sibling": True,
                    "perInstall": False, "future": True,
                    "color": "rgb(0, 0, 0)", "outline": "none",
                }, f"unrelated-host allow or independent style gate mismatch: {ipv4!r}"

                with server.log_lock:
                    observed = list(server.request_log)
                assert any(path == "/final" and host.startswith("localhost:") for path, host in observed), observed
                assert any(path == "/final" and host.startswith("127.0.0.1:") for path, host in observed), observed
                print(json.dumps({"localhost": localhost, "unrelated_top_level": ipv4, "requests": observed}, sort_keys=True))
            finally:
                process.terminate()
                process.wait(timeout=10)
    finally:
        server.shutdown()


def _record(server, path, host):
    with server.log_lock:
        server.request_log.append((path, host))


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("webdriver_binary")
    args = parser.parse_args()
    run_test(args.webdriver_binary)


if __name__ == "__main__":
    main()
