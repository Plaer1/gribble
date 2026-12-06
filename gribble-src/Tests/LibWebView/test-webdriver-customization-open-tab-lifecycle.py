#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

"""Exercise GM_openInTab with profiles pre-seeded at the native Store boundary.

This intentionally avoids about:customization so the fixture can isolate tab-handle and navigation
lifecycle from customization UI/style-engine behavior.
"""

import argparse
import json
import os
import runpy
import sqlite3
import subprocess
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from typing import cast

helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-delete-session.py")))

INSTALLATION_ID = "open-tab-lifecycle-fixture"


class FixtureServer(ThreadingHTTPServer):
    def __init__(self):
        super().__init__(("", 0), FixtureHandler)
        self.counts = {}
        self.lock = threading.Lock()

    def note(self, path):
        with self.lock:
            self.counts[path] = self.counts.get(path, 0) + 1

    def count(self, path):
        with self.lock:
            return self.counts.get(path, 0)


class FixtureHandler(BaseHTTPRequestHandler):
    def do_GET(self):
        server = cast(FixtureServer, self.server)
        path = self.path.split("?", 1)[0]
        server.note(path)
        body = f"<!doctype html><html><head><title>open-tab fixture {path}</title></head><body>{path}</body></html>".encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *_args):
        pass


def userscript(origin, opener_path, target_prefix):
    return f"""// ==UserScript==
// @name {target_prefix} open tab fixture
// @namespace ladybird-open-tab-fixture
// @version 1.0.0
// @match {origin}{opener_path}
// @run-at document-end
// @grant GM_openInTab
// @grant GM_getTab
// @grant GM_saveTab
// ==/UserScript==
(() => {{
    const root = document.documentElement;
    root.dataset.openTabRunCount = String(Number(root.dataset.openTabRunCount || "0") + 1);
    root.dataset.modernTabAPIsWithoutModernGrant = `${{typeof GM.getTab}}:${{typeof GM.saveTab}}`;

    GM_getTab(tab => {{
        const count = Number(tab.storage?.fixtureCount || 0) + 1;
        tab.storage = {{ ...(tab.storage || {{}}), fixtureCount: count }};
        GM_saveTab(tab);
        GM_getTab(saved => {{
            root.dataset.tabStorageCount = String(saved.storage?.fixtureCount || 0);
            root.dataset.tabStorageSaved = String(saved.storage?.fixtureCount === count);
            dispatchEvent(new Event("primary-tab-storage-saved"));
        }});
        if (location.search === "?oversize") {{
            GM_saveTab({{ storage: {{ fixtureCount: count, tooLarge: "x".repeat(300 * 1024) }} }});
            GM_getTab(saved => {{
                root.dataset.tabStorageOversizePreserved = String(saved.storage?.fixtureCount === count && saved.storage?.tooLarge === undefined);
            }});
            return;
        }}
        if (location.search === "?aggregate") {{
            dispatchEvent(new Event("tab-storage-bulk-start-0"));
            return;
        }}
        if (count !== 1 || location.search === "?storage-only")
            return;

        const closeHandle = GM_openInTab("{origin}/{target_prefix}-auto-close", true);
        closeHandle.onclose = () => {{ root.dataset.autoClosed = String(closeHandle.closed); }};
        setTimeout(() => closeHandle.close(), 250);

        const retainedHandle = GM_openInTab("{origin}/{target_prefix}-retained", true);
        retainedHandle.onclose = () => {{ root.dataset.retainedClosed = String(retainedHandle.closed); }};
    }});

    addEventListener("hashchange", () => {{
        const hashHandle = GM_openInTab("{origin}/{target_prefix}-same-document", true);
        hashHandle.onclose = () => {{ root.dataset.sameDocumentClosed = String(hashHandle.closed); }};
        setTimeout(() => hashHandle.close(), 100);
    }});
}})();
"""


def seed_profile(profile, source, name, seed_extra_tab_storage_fixtures=False):
    """Create a v1 native Customization schema; Ladybird applies the remaining migrations."""
    data_directory = profile / "data"
    data_directory.mkdir(parents=True, exist_ok=True)
    database_path = data_directory / "Customization.db"
    with sqlite3.connect(database_path) as database:
        database.executescript("""
            PRAGMA foreign_keys = ON;
            CREATE TABLE SchemaVersions (store TEXT PRIMARY KEY, version INTEGER NOT NULL);
            INSERT INTO SchemaVersions (store, version) VALUES ('Customization', 1);
            CREATE TABLE CustomizationInstallations (
                id TEXT PRIMARY KEY,
                active_revision INTEGER NOT NULL DEFAULT 0
            );
            CREATE TABLE CustomizationRevisions (
                id TEXT NOT NULL,
                revision INTEGER NOT NULL,
                kind INTEGER NOT NULL,
                name TEXT NOT NULL,
                version TEXT NOT NULL,
                source TEXT NOT NULL,
                grants_json TEXT NOT NULL,
                dependencies_json TEXT NOT NULL,
                item_order INTEGER NOT NULL,
                enabled INTEGER NOT NULL,
                local_edits INTEGER NOT NULL,
                staged INTEGER NOT NULL,
                PRIMARY KEY (id, revision),
                FOREIGN KEY (id) REFERENCES CustomizationInstallations(id) ON DELETE CASCADE
            );
            CREATE TABLE CustomizationValues (
                id TEXT NOT NULL,
                key TEXT NOT NULL,
                data TEXT NOT NULL,
                revision INTEGER NOT NULL,
                PRIMARY KEY (id, key),
                FOREIGN KEY (id) REFERENCES CustomizationInstallations(id) ON DELETE CASCADE
            );
            CREATE INDEX CustomizationRevisionStage ON CustomizationRevisions(id, staged, revision);
        """)
        database.execute(
            "INSERT INTO CustomizationInstallations (id, active_revision) VALUES (?, 1)",
            (INSTALLATION_ID,),
        )
        database.execute("""
            INSERT INTO CustomizationRevisions (
                id, revision, kind, name, version, source, grants_json,
                dependencies_json, item_order, enabled, local_edits, staged
            ) VALUES (?, 1, 0, ?, '1.0.0', ?, ?, '[]', 0, 1, 0, 0)
        """, (INSTALLATION_ID, name, source, json.dumps(["GM_openInTab", "GM_getTab", "GM_saveTab"])))

        if not seed_extra_tab_storage_fixtures:
            return

        script_match = next(line.split(maxsplit=2)[2] for line in source.splitlines() if line.startswith("// @match "))
        ungranted_source = f"""// ==UserScript==
// @name No tab storage grant fixture
// @namespace ladybird-open-tab-fixture
// @version 1.0.0
// @match {script_match}
// @grant none
// ==/UserScript==
document.documentElement.dataset.tabStorageWithoutGrant = `${{typeof GM_getTab}}:${{typeof GM_saveTab}}:${{typeof GM.getTab}}:${{typeof GM.saveTab}}`;
"""
        database.execute("INSERT INTO CustomizationInstallations (id, active_revision) VALUES ('open-tab-ungranted-fixture', 1)")
        database.execute("""
            INSERT INTO CustomizationRevisions (
                id, revision, kind, name, version, source, grants_json,
                dependencies_json, item_order, enabled, local_edits, staged
            ) VALUES ('open-tab-ungranted-fixture', 1, 0, 'No tab storage grant fixture', '1.0.0', ?, '["none"]', '[]', 1, 1, 0, 0)
        """, (ungranted_source,))

        isolated_source = f"""// ==UserScript==
// @name Separate installation tab data fixture
// @namespace ladybird-open-tab-fixture
// @version 1.0.0
// @match {script_match}
// @run-at document-start
// @grant GM.getTab
// @grant GM.saveTab
// ==/UserScript==
addEventListener("primary-tab-storage-saved", async () => {{
    document.documentElement.dataset.legacyTabAPIsWithoutLegacyGrant = `${{typeof GM_getTab}}:${{typeof GM_saveTab}}`;
    try {{
        const tab = await GM.getTab();
        const count = Number(tab.storage?.fixtureCount || 0) + 1;
        tab.storage = {{ ...(tab.storage || {{}}), fixtureCount: count }};
        await GM.saveTab(tab);
        const saved = await GM.getTab();
        document.documentElement.dataset.independentInstallCount = String(saved.storage?.fixtureCount || 0);
    }} catch {{
        document.documentElement.dataset.independentInstallError = "true";
    }}
}});
"""
        database.execute("INSERT INTO CustomizationInstallations (id, active_revision) VALUES ('open-tab-independent-fixture', 1)")
        database.execute("""
            INSERT INTO CustomizationRevisions (
                id, revision, kind, name, version, source, grants_json,
                dependencies_json, item_order, enabled, local_edits, staged
            ) VALUES ('open-tab-independent-fixture', 1, 0, 'Separate installation tab data fixture', '1.0.0', ?, '["GM.getTab","GM.saveTab"]', '[]', 2, 1, 0, 0)
        """, (isolated_source,))

        for index in range(17):
            installation_id = f"open-tab-bulk-fixture-{index}"
            bulk_source = f"""// ==UserScript==
// @name Tab storage aggregate quota fixture {index}
// @namespace ladybird-open-tab-fixture
// @version 1.0.0
// @match {script_match}
// @run-at document-start
// @grant GM_getTab
// @grant GM_saveTab
// ==/UserScript==
addEventListener("tab-storage-bulk-start-{index}", () => GM_getTab(tab => {{
    const payload = "x".repeat(250 * 1024);
    GM_saveTab({{ storage: {{ payload }} }});
    GM_getTab(saved => {{
        const accepted = saved.storage?.payload?.length === payload.length;
        document.documentElement.dataset["tabStorageBulk{index}"] = String(accepted);
        if ({index} < 16 && accepted)
            dispatchEvent(new Event("tab-storage-bulk-start-{index + 1}"));
        if ({index} === 16)
            document.documentElement.dataset.tabStorageAggregateRejected = String(!accepted);
    }});
}}));
"""
            database.execute("INSERT INTO CustomizationInstallations (id, active_revision) VALUES (?, 1)", (installation_id,))
            database.execute("""
                INSERT INTO CustomizationRevisions (
                    id, revision, kind, name, version, source, grants_json,
                    dependencies_json, item_order, enabled, local_edits, staged
                ) VALUES (?, 1, 0, ?, '1.0.0', ?, '["GM_getTab","GM_saveTab"]', '[]', ?, 1, 0, 0)
            """, (installation_id, f"Tab storage aggregate quota fixture {index}", bulk_source, index + 3))


def start_webdriver(webdriver_binary, profile):
    port = helpers["unused_port"]()
    process = subprocess.Popen([
        webdriver_binary,
        "--headless",
        "-l", "127.0.0.1",
        "-p", str(port),
        "--profile-path", str(profile),
    ], env={**os.environ, "XDG_DOWNLOAD_DIR": str(profile / "downloads")})
    helpers["wait_for_port"](port)
    session = helpers["create_session"](port)
    return process, port, session


def run_test(webdriver_binary):
    server = FixtureServer()
    server_thread = threading.Thread(target=server.serve_forever, daemon=True)
    server_thread.start()
    port = server.server_address[1]
    ipv4_origin = f"http://127.0.0.1:{port}"
    alternate_host_origin = f"http://localhost:{port}"

    with tempfile.TemporaryDirectory(prefix="ladybird-gm-open-tab-lifecycle-") as directory:
        profile_a = Path(directory) / "profile-a"
        profile_b = Path(directory) / "profile-b"
        profile_a.mkdir()
        profile_b.mkdir()
        seed_profile(profile_a, userscript(ipv4_origin, "/opener-a*", "profile-a"), "Profile A handle script", seed_extra_tab_storage_fixtures=True)
        seed_profile(profile_b, userscript(ipv4_origin, "/opener-b*", "profile-b"), "Profile B handle script")

        processes = []
        sessions = []
        try:
            for profile in (profile_a, profile_b):
                process, webdriver_port, session = start_webdriver(webdriver_binary, profile)
                processes.append(process)
                sessions.append({"port": webdriver_port, "id": session})

            def request(index, method, path, body=None):
                browser = sessions[index]
                status, payload, raw_text = helpers["request"](
                    browser["port"], method, f"/session/{browser['id']}/{path}", body,
                )
                assert status == 200, f"session {index} WebDriver {method} {path} failed HTTP {status}: {raw_text}"
                value = payload["value"]
                if isinstance(value, dict) and value.get("error"):
                    raise AssertionError(f"session {index} WebDriver {path} returned {value}")
                return value

            def command(index, path, body=None):
                return request(index, "POST", path, body or {})

            def execute(index, script):
                return command(index, "execute/sync", {"script": script, "args": []})

            def wait_for(index, script, label, timeout=20):
                deadline = time.monotonic() + timeout
                while time.monotonic() < deadline:
                    value = execute(index, script)
                    if value:
                        return value
                    time.sleep(0.05)
                raise AssertionError(f"Timed out waiting for {label}")

            baselines = [request(index, "GET", "window/handles") for index in range(2)]

            # Profile A: actual GM handle close/onclose, then same-document capability continuity.
            command(0, "url", {"url": f"{ipv4_origin}/opener-a"})
            wait_for(0, "return document.documentElement.dataset.autoClosed === 'true'", "GM target close/onclose")
            assert execute(0, "return document.documentElement.dataset.openTabRunCount") == "1", "userscript did not run exactly once"
            wait_for(0, "return document.documentElement.dataset.tabStorageCount === '1'", "initial tab-scoped storage")
            wait_for(0, "return document.documentElement.dataset.tabStorageSaved === 'true'", "initial tab storage save acknowledgement")
            wait_for(0, "return document.documentElement.dataset.tabStorageWithoutGrant", "ungranted API omission")
            assert execute(0, "return document.documentElement.dataset.tabStorageWithoutGrant") == "undefined:undefined:undefined:undefined", "tab storage APIs were exposed without their explicit grants"
            assert execute(0, "return document.documentElement.dataset.modernTabAPIsWithoutModernGrant") == "undefined:undefined", "modern tab storage APIs ignored their exact grants"
            wait_for(0, "return document.documentElement.dataset.independentInstallCount === '1' || document.documentElement.dataset.independentInstallError === 'true'", "modern Promise tab storage result")
            assert execute(0, "return document.documentElement.dataset.independentInstallCount") == "1", "modern GM.getTab/GM.saveTab did not round-trip installation tab data"
            assert execute(0, "return document.documentElement.dataset.legacyTabAPIsWithoutLegacyGrant") == "undefined:undefined", "legacy tab storage APIs ignored their exact grants"
            assert server.count("/profile-a-auto-close") == 1, "GM target did not load"
            handles_a = request(0, "GET", "window/handles")
            assert len(handles_a) == len(baselines[0]) + 1, f"close() did not close only its owned target: {handles_a!r}"
            retained_a = next(iter(set(handles_a) - set(baselines[0])))

            # Replacing the document in the same native tab preserves only this script's tab data.
            command(0, "url", {"url": f"{ipv4_origin}/opener-a?reload=1"})
            wait_for(0, "return document.documentElement.dataset.tabStorageCount === '2'", "same-tab full-navigation storage continuity")
            wait_for(0, "return document.documentElement.dataset.tabStorageSaved === 'true'", "same-tab save acknowledgement")
            wait_for(0, "return document.documentElement.dataset.independentInstallCount === '2'", "second installation's independent navigation state")
            assert execute(0, "return document.documentElement.dataset.openTabRunCount") == "1", "full navigation should create a fresh userscript world"
            assert retained_a in request(0, "GET", "window/handles"), "full navigation closed the retained target"

            command(0, "url", {"url": f"{ipv4_origin}/opener-a?reload=1#same-document"})
            wait_for(0, "return document.documentElement.dataset.sameDocumentClosed === 'true'", "same-document GM handle close")
            assert execute(0, "return document.documentElement.dataset.openTabRunCount") == "1", "hash navigation reran the userscript"
            assert execute(0, "return document.documentElement.dataset.tabStorageCount") == "2", "same-document navigation changed tab storage"
            assert retained_a in request(0, "GET", "window/handles"), "same-document navigation closed the retained target"
            assert server.count("/profile-a-same-document") == 1, "same-document GM call did not open its target"

            command(0, "url", {"url": f"{ipv4_origin}/opener-a?oversize"})
            wait_for(0, "return document.documentElement.dataset.tabStorageOversizePreserved === 'true'", "oversized save leaves previous tab data intact")

            command(0, "url", {"url": f"{ipv4_origin}/opener-a?aggregate"})
            wait_for(0, "return document.documentElement.dataset.tabStorageAggregateRejected === 'true'", "aggregate tab storage quota", timeout=60)
            for index in range(16):
                assert execute(0, f"return document.documentElement.dataset.tabStorageBulk{index}") == "true", f"bulk entry {index} should fit the aggregate quota"
            assert execute(0, "return document.documentElement.dataset.tabStorageBulk16") == "false", "aggregate quota accepted an over-limit 17th entry"

            # A second native tab has a distinct browser-issued identity, even for the same script.
            primary_a = baselines[0][0]
            second_a = command(0, "window/new", {"type": "tab"})["handle"]
            command(0, "window", {"handle": second_a})
            command(0, "url", {"url": f"{ipv4_origin}/opener-a?storage-only"})
            wait_for(0, "return document.documentElement.dataset.tabStorageCount === '1'", "per-tab storage separation")
            wait_for(0, "return document.documentElement.dataset.tabStorageSaved === 'true'", "secondary-tab save acknowledgement")
            wait_for(0, "return document.documentElement.dataset.independentInstallCount === '1'", "secondary tab and installation state separation")
            request(0, "DELETE", "window")
            command(0, "window", {"handle": primary_a})
            assert second_a not in request(0, "GET", "window/handles"), "secondary storage test tab did not close"
            assert retained_a in request(0, "GET", "window/handles"), "closing a separate tab closed the retained GM target"

            # Profile B uses the same installation ID but independent source and a separate DB/session.
            command(1, "url", {"url": f"{ipv4_origin}/opener-b"})
            wait_for(1, "return document.documentElement.dataset.autoClosed === 'true'", "Profile B GM target close/onclose")
            assert execute(1, "return document.documentElement.dataset.openTabRunCount") == "1", "Profile B userscript did not run exactly once"
            handles_b = request(1, "GET", "window/handles")
            assert len(handles_b) == len(baselines[1]) + 1, f"Profile B retained target was not isolated: {handles_b!r}"
            retained_b = next(iter(set(handles_b) - set(baselines[1])))

            # Cross-host commit revokes A's opener capabilities without closing its retained target.
            command(0, "url", {"url": f"{alternate_host_origin}/after-opener-a"})
            wait_for(0, "return location.hostname === 'localhost' && document.body", "cross-host opener commit")
            assert execute(0, "return document.documentElement.dataset.openTabRunCount") is None, "nonmatching destination unexpectedly ran a userscript"
            assert retained_a in request(0, "GET", "window/handles"), "opener revocation closed its retained GM target"
            assert retained_b in request(1, "GET", "window/handles"), "Profile A navigation affected Profile B's target"

            # The script installed in B remains usable after A's commit/revocation.
            command(1, "url", {"url": f"{ipv4_origin}/opener-b#profile-b-still-live"})
            wait_for(1, "return document.documentElement.dataset.sameDocumentClosed === 'true'", "Profile B capability after Profile A revocation")
            assert retained_b in request(1, "GET", "window/handles"), "Profile B same-document capability closed its retained target"

            for index, retained in ((0, retained_a), (1, retained_b)):
                command(index, "window", {"handle": retained})
                request(index, "DELETE", "window")
                deadline = time.monotonic() + 10
                while time.monotonic() < deadline and retained in request(index, "GET", "window/handles"):
                    time.sleep(0.05)
                assert retained not in request(index, "GET", "window/handles"), f"Profile {index} target did not close independently"

        finally:
            for browser in sessions:
                try:
                    helpers["request"](browser["port"], "DELETE", f"/session/{browser['id']}", {})
                except Exception:
                    pass
            for process in processes:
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
