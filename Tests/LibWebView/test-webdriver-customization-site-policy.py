#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

"""Verify script admission and per-document host filtering across a redirect.

The test installs two userscripts and two styles through the trusted manager UI,
then seeds exact-host deny rows in the isolated profile's Customization DB.
Navigation starts at 127.0.0.1 and redirects to localhost. Restricted scripts
are omitted when the final destination lacks native request proof. Styles use
the native current document host: the denied style is absent on localhost and
remains active in the 127.0.0.1 frame. This deliberately avoids a site-setting
UI/API that is not yet exposed to users.
"""

import argparse
import http.server
import runpy
import sqlite3
import subprocess
import tempfile
import threading
import time
from pathlib import Path

helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-delete-session.py")))


class SitePolicyHandler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        path = self.path.split("?", 1)[0]
        self.server.note(path, self.headers.get("Host", ""))
        if path == "/redirect":
            self.send_response(302)
            self.send_header("Location", f"http://localhost:{self.server.server_port}/final")
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        if path not in {"/final", "/frame"}:
            self.send_error(404)
            return
        body = b"""<!doctype html><meta charset=utf-8><title>Site override fixture</title>
            <style>.site-style-probe { width: 12px; height: 12px; }</style>
            <div class=site-style-probe></div>
            <script>
              if (location.pathname === "/final") {
                window.__siteAuthorCapture = {
                  denied: !!window.__siteDeniedScriptRan,
                  allowed: !!window.__siteAllowedScriptRan,
                  host: location.hostname
                };
                window.__siteFrameCapture = null;
                window.addEventListener("message", event => {
                  const frame = document.querySelector("#site-policy-frame");
                  if (frame && event.source === frame.contentWindow)
                    window.__siteFrameCapture = event.data;
                });
                const frame = document.createElement("iframe");
                frame.id = "site-policy-frame";
                frame.src = "http://127.0.0.1:" + location.port + "/frame";
                document.body.append(frame);
              } else {
                setTimeout(() => window.parent.postMessage({
                  denied: !!window.__siteDeniedScriptRan,
                  allowed: !!window.__siteAllowedScriptRan,
                  host: location.hostname,
                  outline: getComputedStyle(document.querySelector(".site-style-probe")).outlineStyle,
                  color: getComputedStyle(document.querySelector(".site-style-probe")).color
                }, "*"), 0);
              }
            </script>"""
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *_args):
        pass


def start(webdriver_binary, profile):
    process, port = helpers["launch_webdriver"](webdriver_binary, "--headless", "--profile-path", str(profile))
    try:
        session = helpers["create_session"](port)
    except BaseException:
        process.terminate()
        try:
            process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()
        raise
    return process, port, session


def script_source(name, namespace, port, global_name):
    return f"""// ==UserScript==
// @name {name}
// @namespace {namespace}
// @version 1.0
// @match http://localhost:{port}/*
// @match http://127.0.0.1:{port}/*
// @run-at document-start
// @grant unsafeWindow
// ==/UserScript==
unsafeWindow.{global_name} = true;
"""


def throwing_script_source(port):
    return f"""// ==UserScript==
// @name <img src=x> Execution diagnostic throw
// @namespace site-policy-fixture
// @version 1.0
// @match http://localhost:{port}/*
// @match http://127.0.0.1:{port}/*
// @run-at document-start
// @grant none
// ==/UserScript==
throw new Error(\"diagnostic-fixture-secret\");
"""


STYLE_DENIED = """/* ==UserStyle==
@name Site denied style
@namespace site-policy-fixture
@version 1.0
==/UserStyle== */
.site-style-probe { outline: 5px solid rgb(220, 20, 60) !important; }
"""

STYLE_ALLOWED = """/* ==UserStyle==
@name Site allowed style
@namespace site-policy-fixture
@version 1.0
==/UserStyle== */
.site-style-probe { color: rgb(12, 34, 56) !important; }
"""


def install_one(port, session, kind, source, name):
    def request(method, path, body=None):
        status, payload, raw = helpers["request"](port, method, f"/session/{session}/{path}", body)
        assert status == 200, f"WebDriver {path} failed with HTTP {status}: {raw}"
        return payload["value"]

    def command(path, body=None):
        return request("POST", path, body or {})

    def execute_async(script, *args):
        return command("execute/async", {"script": script, "args": list(args)})

    result = execute_async(
        """
        const [kind, source, name] = arguments;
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
            const tab = document.querySelector(kind === "style" ? "#tab-style" : "#tab-script");
            tab.click();
            await waitFor(() => tab.getAttribute("aria-selected") === "true", `${kind} tab`);
            document.querySelector(kind === "style" ? "#new-style" : "#new-script").click();
            await waitFor(() => !!document.querySelector("#source-editor"), "editor");
            const editor = document.querySelector("#source-editor");
            editor.value = source;
            editor.dispatchEvent(new Event("input", {bubbles: true}));
            document.querySelector("#stage-source").click();
            await waitFor(() => !document.querySelector("#review-panel").hidden, "review");
            for (const grant of document.querySelectorAll("#grant-options input")) grant.checked = true;
            document.querySelector("#confirm-save").click();
            await waitFor(() => [...document.querySelectorAll("#customization-list .list-row")]
              .some(row => row.querySelector(".item-select")?.textContent.includes(name)), "saved row");
            done({saved: true});
          } catch (error) { done({error: String(error)}); }
        })();
        """,
        kind,
        source,
        name,
    )
    assert result.get("saved") is True, result


def seed_host_deny(profile, installation_name):
    database_path = next(
        path for path in profile.rglob("*")
        if path.is_file() and path.suffix in {".sqlite", ".db"}
        and _has_customization_table(path)
    )
    connection = sqlite3.connect(database_path)
    try:
        row = connection.execute(
            """SELECT i.id FROM CustomizationInstallations AS i
               JOIN CustomizationRevisions AS r ON r.id = i.id AND r.revision = i.active_revision
               WHERE r.name = ? AND r.staged = 0""",
            (installation_name,),
        ).fetchone()
        assert row, f"installed script not found: {installation_name}"
        connection.execute(
            "INSERT INTO CustomizationSiteOverrides (installation_id, canonical_host) VALUES (?, ?)",
            (row[0], "localhost"),
        )
        connection.commit()
        return row[0]
    finally:
        connection.close()


def _has_customization_table(path):
    try:
        connection = sqlite3.connect(path)
        exists = connection.execute(
            "SELECT 1 FROM sqlite_master WHERE type='table' AND name='CustomizationSiteOverrides'"
        ).fetchone() is not None
        connection.close()
        return exists
    except sqlite3.Error:
        return False


def run_test(webdriver_binary):
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), SitePolicyHandler)
    server.request_log = []
    server.log_lock = threading.Lock()

    def note(path, host):
        with server.log_lock:
            server.request_log.append((path, host))

    server.note = note
    threading.Thread(target=server.serve_forever, daemon=True).start()
    fixture_port = server.server_port

    try:
        with tempfile.TemporaryDirectory(prefix="ladybird-customization-site-policy-") as directory:
            profile = Path(directory)
            process, driver_port, session = start(webdriver_binary, profile)
            try:
                def command(path, body=None):
                    status, payload, raw = helpers["request"](driver_port, "POST", f"/session/{session}/{path}", body or {})
                    assert status == 200, f"WebDriver {path} failed with HTTP {status}: {raw}"
                    return payload["value"]

                command("timeouts", {"script": 20000, "pageLoad": 30000})
                command("url", {"url": "about:customization"})
                install_one(driver_port, session, "script", script_source("Denied host script", "site-policy-fixture", fixture_port, "__siteDeniedScriptRan"), "Denied host script")
                install_one(driver_port, session, "script", script_source("Sibling installation script", "site-policy-fixture", fixture_port, "__siteAllowedScriptRan"), "Sibling installation script")
                install_one(driver_port, session, "script", throwing_script_source(fixture_port), "<img src=x> Execution diagnostic throw")
                install_one(driver_port, session, "style", STYLE_DENIED, "Site denied style")
                install_one(driver_port, session, "style", STYLE_ALLOWED, "Site allowed style")
            finally:
                process.terminate()
                process.wait(timeout=10)

            denied_script_id = seed_host_deny(profile, "Denied host script")
            # Seed the style deny independently by looking up its active installation.
            db = next(path for path in profile.rglob("*") if path.is_file() and path.suffix in {".sqlite", ".db"} and _has_customization_table(path))
            connection = sqlite3.connect(db)
            try:
                execution_script_id = connection.execute(
                    """SELECT i.id FROM CustomizationInstallations AS i
                       JOIN CustomizationRevisions AS r ON r.id=i.id AND r.revision=i.active_revision
                       WHERE r.name=? AND r.staged=0""",
                    ("<img src=x> Execution diagnostic throw",),
                ).fetchone()[0]
                sibling_script_id = connection.execute(
                    """SELECT i.id FROM CustomizationInstallations AS i
                       JOIN CustomizationRevisions AS r ON r.id=i.id AND r.revision=i.active_revision
                       WHERE r.name=? AND r.staged=0""",
                    ("Sibling installation script",),
                ).fetchone()[0]
                style_id = connection.execute(
                    """SELECT i.id FROM CustomizationInstallations AS i
                       JOIN CustomizationRevisions AS r ON r.id=i.id AND r.revision=i.active_revision
                       WHERE r.name=? AND r.staged=0""",
                    ("Site denied style",),
                ).fetchone()[0]
                connection.execute("INSERT INTO CustomizationSiteOverrides (installation_id, canonical_host) VALUES (?, ?)", (style_id, "localhost"))
                connection.commit()
            finally:
                connection.close()

            process, driver_port, session = start(webdriver_binary, profile)
            try:
                def request(method, path, body=None):
                    status, payload, raw = helpers["request"](driver_port, method, f"/session/{session}/{path}", body)
                    assert status == 200, f"WebDriver {path} failed with HTTP {status}: {raw}"
                    return payload["value"]

                def command(path, body=None):
                    return request("POST", path, body or {})

                def execute(script):
                    return command("execute/sync", {"script": script, "args": []})

                command("timeouts", {"script": 20000, "pageLoad": 30000})
                source_handle = request("GET", "window")
                status_handle = command("window/new", {"type": "tab"})["handle"]
                command("window", {"handle": status_handle})
                command("url", {"url": "about:customization"})
                manager_ready = command("execute/async", {"script": """
                    const done = arguments[arguments.length - 1];
                    const deadline = Date.now() + 10000;
                    const poll = () => {
                      const button = document.querySelector("#refresh-runtime-status");
                      const items = [...document.querySelectorAll("#customization-list .item-select")];
                      if (button && items.some(item => item.textContent.includes("Denied host script"))) return done(true);
                      if (Date.now() >= deadline) return done(false);
                      setTimeout(poll, 25);
                    };
                    poll();
                  """, "args": []})
                assert manager_ready is True, "customization manager did not become ready before the throwing navigation"
                command("window", {"handle": source_handle})
                command("url", {"url": f"http://127.0.0.1:{fixture_port}/redirect"})
                state = execute("""return [location.hostname, window.__siteAuthorCapture,
                    getComputedStyle(document.querySelector('.site-style-probe')).outlineStyle,
                    getComputedStyle(document.querySelector('.site-style-probe')).color]""")
                assert state == ["localhost", {"denied": False, "allowed": True, "host": "localhost"}, "none", "rgb(12, 34, 56)"], f"restricted customization fail-closed mismatch: {state!r}"
                frame_state = command("execute/async", {"script": """
                    const done = arguments[arguments.length - 1];
                    const deadline = Date.now() + 10000;
                    const poll = () => {
                      if (window.__siteFrameCapture) return done(window.__siteFrameCapture);
                      if (Date.now() >= deadline) return done({error: "frame message timeout"});
                      setTimeout(poll, 25);
                    };
                    poll();
                  """, "args": []})
                # Scripts require native destination proof; CSS preferences are filtered by this frame's actual host.
                assert frame_state == {"denied": False, "allowed": True, "host": "127.0.0.1", "outline": "solid", "color": "rgb(12, 34, 56)"}, f"site-specific customization frame mismatch: {frame_state!r}"

                # The manager was already open before this navigation; manual refresh must
                # retrieve diagnostics reported later by the other tab.
                command("window", {"handle": status_handle})
                script_policy_status = command("execute/async", {"script": """
                    const [restrictedId, siblingId, done] = arguments;
                    const deadline = Date.now() + 10000;
                    const textFor = id => document.querySelector(`#customization-list li[data-installation-id="${id}"] .execution-status`)?.textContent;
                    const poll = () => {
                      const restricted = textFor(restrictedId);
                      const sibling = textFor(siblingId);
                      if (restricted && sibling) return done({restricted, sibling});
                      if (Date.now() >= deadline) return done({error: "script rows did not load", restricted, sibling});
                      setTimeout(poll, 25);
                    };
                    poll();
                  """, "args": [denied_script_id, sibling_script_id]})
                assert script_policy_status == {
                    "restricted": "Omitted from all new documents: site restrictions cannot be matched until navigation destinations are browser-authenticated",
                    "sibling": "Runs on matching pages",
                }, f"script status does not reflect browser-owned navigation restrictions: {script_policy_status!r}"
                style_policy_status = command("execute/async", {"script": """
                    const [installationId, done] = arguments;
                    document.querySelector("#tab-style").click();
                    const deadline = Date.now() + 10000;
                    const poll = () => {
                      const row = document.querySelector(`#customization-list li[data-installation-id="${installationId}"] .execution-status`);
                      if (row) return done(row.textContent);
                      if (Date.now() >= deadline) return done({error: "style row did not load"});
                      setTimeout(poll, 25);
                    };
                    poll();
                  """, "args": [style_id]})
                assert style_policy_status == "Omitted from all new documents: site restrictions cannot be matched until navigation destinations are browser-authenticated", f"style status does not explain the all-destinations fail-closed policy: {style_policy_status!r}"
                script_status = command("execute/async", {"script": """
                    const [installationId, done] = arguments;
                    const deadline = Date.now() + 15000;
                    const poll = () => {
                      const text = document.querySelector("#runtime-issues-list")?.textContent || "";
                      if (text.includes(installationId) && text.includes("destination-unverified")) return done(text);
                      if (Date.now() >= deadline) return done({error: "script issue not visible", text});
                      setTimeout(poll, 25);
                    };
                    poll();
                  """, "args": [denied_script_id]})
                assert isinstance(script_status, str) and "destination-unverified" in script_status, f"site-restricted script issue not visible: {script_status!r}"
                refresh_result = command("execute/async", {"script": """
                    const done = arguments[arguments.length - 1];
                    const button = document.querySelector("#refresh-runtime-status");
                    if (!button || button.disabled) return done({error: "refresh control unavailable"});
                    button.click();
                    const deadline = Date.now() + 10000;
                    const poll = () => {
                      const status = document.querySelector("#runtime-refresh-status");
                      if (status?.textContent === "Runtime status refreshed.") return done(true);
                      if (Date.now() >= deadline) return done({error: "refresh did not complete", status: status?.textContent || ""});
                      setTimeout(poll, 25);
                    };
                    poll();
                  """, "args": []})
                assert refresh_result is True, f"explicit runtime status refresh failed: {refresh_result!r}"
                execution_status = command("execute/async", {"script": """
                    const [installationId, done] = arguments;
                    const deadline = Date.now() + 15000;
                    const poll = () => {
                      const list = document.querySelector("#runtime-issues-list");
                      const text = list?.textContent || "";
                      const name = "<img src=x> Execution diagnostic throw";
                      if (text.includes(installationId) && text.includes(name) && text.includes("reported script-threw")) return done({text, imageCount: list.querySelectorAll("img").length});
                      if (Date.now() >= deadline) return done({error: "execution diagnostic not visible", text});
                      setTimeout(poll, 25);
                    };
                    poll();
                  """, "args": [execution_script_id]})
                assert isinstance(execution_status, dict) and "reported script-threw" in execution_status["text"], f"execution diagnostic IPC report not visible: {execution_status!r}"
                assert "<img src=x> Execution diagnostic throw" in execution_status["text"] and execution_status["imageCount"] == 0, "diagnostic name was not displayed as inert text"
                assert "diagnostic-fixture-secret" not in execution_status["text"], "exception text leaked through execution diagnostics"
                style_status = command("execute/async", {"script": """
                    const [installationId, done] = arguments;
                    const requestId = `site-policy-${Date.now()}`;
                    const onMessage = event => {
                      if (event.detail?.name !== "customizationStyleVariables" || event.detail.data?.requestId !== requestId) return;
                      document.removeEventListener("WebUIMessage", onMessage);
                      done(event.detail.data.styleIssues || []);
                    };
                    document.addEventListener("WebUIMessage", onMessage);
                    ladybird.sendMessage("getCustomizationStyleVariables", {requestId, id: installationId});
                    setTimeout(() => { document.removeEventListener("WebUIMessage", onMessage); done({error: "style issue timeout"}); }, 15000);
                  """, "args": [style_id]})
                # The style set is valid; host exclusions are applied per document, not reported as parser issues.
                assert style_status == [], f"valid site-filtered style reported a style-set issue: {style_status!r}"
                command("window", {"handle": status_handle})
                request("DELETE", "window")
                command("window", {"handle": source_handle})

                with server.log_lock:
                    observed = list(server.request_log)
                assert any(path == "/redirect" and host.startswith("127.0.0.1:") for path, host in observed), observed
                assert any(path == "/final" and host.startswith("localhost:") for path, host in observed), observed
            finally:
                process.terminate()
                process.wait(timeout=10)
    finally:
        server.shutdown()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("webdriver_binary")
    args = parser.parse_args()
    run_test(args.webdriver_binary)


if __name__ == "__main__":
    main()
