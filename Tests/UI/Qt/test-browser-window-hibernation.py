#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

import http.server
import os
import sqlite3
import subprocess
import sys
import tempfile
import threading
from collections import Counter
from pathlib import Path

# A 1x1 PNG so the hibernated tab has a favicon to keep.
FAVICON = "data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR42mP8z8DwHwAFBQIAX8jx0gAAAABJRU5ErkJggg=="

PAGES = {
    "/a": ("Page A", "<p>Active page</p>"),
    "/b1": ("Page B1", "<p>First history entry</p>"),
    "/b2": ("Page B2", "<p style='height:4000px'>Second history entry</p>"),
    "/form": ("Form", "<style>body{margin:0}input{width:300px;height:30px}</style><input id=field autofocus>"),
    "/form-child": ("Form child", "<p>Same-page child used to verify root-only capture rejection.</p>"),
    "/beforeunload": ("Unload", "<p>Remote beforeunload participant fixture</p>"),
    "/frame-beforeunload": ("Frame unload", "<script>addEventListener('beforeunload', event => { event.preventDefault(); event.returnValue = 'Leave?'; }); addEventListener('click', event => parent.postMessage(event.isTrusted ? 'trusted-click' : 'untrusted-click', '*')); parent.postMessage('handler-ready', '*');</script><body style='margin:0'><p style='margin:0'>Remote beforeunload participant</p></body>"),
    "/private-a": ("Private A", "<p>Private session page A</p>"),
    "/private-b": ("Private B", "<p>Private session page B</p>"),
    "/client-b": ("Page B", "<p>Second-origin storage marker client</p>"),
    "/frame-same": ("Same Origin Frame", "<p>Same-origin child frame used by the handoff observation fixture</p>"),
    "/hibernation-live": ("Hibernation live consumer", "<script>window.__hibernationFirstScriptUserAgent = navigator.userAgent; const stored = sessionStorage.getItem('hibernation-live-state'); document.title = 'hibernation-seen:' + (stored ?? 'MISSING');</script><form><input id=hibernation-pristine-control value=unchanged></form><p>Safe root-only GET document for real discard, wake and restart.</p>"),
    "/hibernation-failure": ("Hibernation commit failure", "<script>const stored = sessionStorage.getItem('hibernation-failure-state'); document.title = 'hibernation-failure-seen:' + (stored ?? 'MISSING');</script><p>Safe root-only GET document for failed candidate commit recovery.</p>"),
}


class HibernationPageHandler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        self.server.requests.append(self.path)
        self.server.user_agents_by_path.setdefault(self.path, []).append(self.headers.get("User-Agent", ""))
        page = PAGES.get(self.path)
        if page is None:
            self.send_response(404)
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        title, content = page
        body = f"<!doctype html><meta charset=utf-8><link rel=icon href='{FAVICON}'><title>{title}</title>{content}".encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, format, *args):
        pass


def main():
    if len(sys.argv) not in (2, 3) or (len(sys.argv) == 3 and sys.argv[2] != "--live-only"):
        raise SystemExit(f"Usage: {Path(sys.argv[0]).name} TEST_BROWSER_WINDOW_HIBERNATION [--live-only]")

    harness = sys.argv[1]
    live_only = len(sys.argv) == 3
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), HibernationPageHandler)
    server.daemon_threads = True
    server.requests = []
    server.user_agents_by_path = {}
    threading.Thread(target=server.serve_forever, daemon=True).start()

    try:
        with tempfile.TemporaryDirectory(prefix="ladybird-window-hibernation-") as temporary_directory:
            if live_only:
                def run_live_consumer(profile_path, mode, expected_message):
                    profile_path.mkdir(parents=True, exist_ok=True)
                    live_environment = os.environ.copy()
                    live_environment["QT_QPA_PLATFORM"] = os.environ.get("LADYBIRD_HIBERNATION_QPA_PLATFORM", "offscreen")
                    live_environment["LADYBIRD_HIBERNATION_BASE_URL"] = f"http://127.0.0.1:{server.server_port}"
                    live_environment["LADYBIRD_HIBERNATION_SECONDARY_BASE_URL"] = f"http://localhost:{server.server_port}"
                    live_environment["LADYBIRD_HIBERNATION_LIVE_CONSUMER_MODE"] = mode
                    process = subprocess.run(
                        [harness, f"--profile-path={profile_path}"],
                        env=live_environment,
                        capture_output=True,
                        text=True,
                        timeout=120,
                    )
                    if process.stdout:
                        print(process.stdout, end="", flush=True)
                    if process.stderr:
                        print(process.stderr, file=sys.stderr, end="", flush=True)
                    if process.returncode != 0 and mode in ("cycle", "restart"):
                        print(
                            f"HIBERNATION_USER_AGENT_REQUESTS: {server.user_agents_by_path.get('/hibernation-live', [])}",
                            flush=True,
                        )
                    assert process.returncode == 0, f"live-consumer {mode} exited {process.returncode}"
                    assert expected_message in process.stdout, f"live-consumer {mode} omitted expected acceptance message"
                    return process.stdout

                live_profile = Path(temporary_directory) / "live-consumer-profile"
                cycle_output = run_live_consumer(live_profile, "cycle", "PASS: real hibernate/wake preserved v1")
                assert Counter(server.requests)["/hibernation-live"] == 2, f"first live-consumer process should fetch only initial load and real wake: {Counter(server.requests)}"
                custom_user_agent = "Mozilla/5.0 (Gribble Hibernation Persona)"
                assert "PASS: the initial document's first script reported the temporary tab persona" in cycle_output
                assert "PASS: the first wake script reported the temporary tab persona" in cycle_output
                assert server.user_agents_by_path["/hibernation-live"] == [custom_user_agent, custom_user_agent], (
                    f"initial and wake requests should both use the temporary tab persona: {server.user_agents_by_path['/hibernation-live']}"
                )

                restart_output = run_live_consumer(live_profile, "restart", "PASS: same-profile restart restored the checkpoint lazily")
                assert Counter(server.requests)["/hibernation-live"] == 3, f"restart must not load the dormant page before actual activation and then fetch exactly once: {Counter(server.requests)}"
                native_user_agent_prefix = "HIBERNATION_NATIVE_USER_AGENT: "
                native_user_agent_line = next((line for line in restart_output.splitlines() if line.startswith(native_user_agent_prefix)), None)
                assert native_user_agent_line is not None, "restart fixture must report the app's expected native User-Agent"
                native_user_agent = native_user_agent_line.removeprefix(native_user_agent_prefix)
                assert native_user_agent != custom_user_agent, "the fresh app's native User-Agent must differ from the temporary test persona"
                assert "first script reported the native User-Agent" in restart_output, "restarted first script should report native navigator.userAgent"
                assert server.user_agents_by_path["/hibernation-live"] == [custom_user_agent, custom_user_agent, native_user_agent], (
                    f"restart should remove only the temporary tab override and issue one native request: {server.user_agents_by_path['/hibernation-live']}"
                )

                failure_profile = Path(temporary_directory) / "live-consumer-commit-failure-profile"
                run_live_consumer(failure_profile, "commit-failure", "PASS: an exact failed-commit abort rearmed the same renderer for a later hibernation")
                assert Counter(server.requests)["/hibernation-failure"] == 2, f"the retry should make only the original load and one actual wake request: {Counter(server.requests)}"

                wake_failure_profile = Path(temporary_directory) / "live-consumer-wake-failure-profile"
                live_request_count_before_wake_failure = Counter(server.requests)["/hibernation-live"]
                run_live_consumer(wake_failure_profile, "wake-finalize-failure", "PASS: a real wake-finalization SQLite rejection kept the tab Hibernated")
                assert Counter(server.requests)["/hibernation-live"] == live_request_count_before_wake_failure + 2, (
                    f"wake-finalization rejection must not issue the target GET; only initial load and post-trigger retry are expected: {Counter(server.requests)}"
                )
                print("PASS: isolated live-only hibernation consumer cases completed.")
                return

            profile = Path(temporary_directory) / "profile"
            profile.mkdir()
            environment = os.environ.copy()
            environment["QT_QPA_PLATFORM"] = os.environ.get("LADYBIRD_HIBERNATION_QPA_PLATFORM", "offscreen")
            environment["LADYBIRD_HIBERNATION_BASE_URL"] = f"http://127.0.0.1:{server.server_port}"
            environment["LADYBIRD_HIBERNATION_SECONDARY_BASE_URL"] = f"http://localhost:{server.server_port}"
            process = subprocess.run(
                [harness, f"--profile-path={profile}"],
                env=environment,
                capture_output=True,
                text=True,
                timeout=120,
            )
            if process.stdout:
                print(process.stdout, end="")
            if process.stderr:
                print(process.stderr, file=sys.stderr, end="")
            counts = Counter(server.requests)
            print(f"loopback requests before exit check: {dict(counts)}", flush=True)
            assert process.returncode == 0, f"BrowserWindow hibernation fixture exited {process.returncode}"
            assert "PASS: viewport scroll was captured without changing lifecycle, persisting, or releasing a host." in process.stdout
            assert "PASS: form capture tickets derive live session/window/tab, generation, source pages and ordered canonical frame identities without capturing values or changing hosts." in process.stdout
            assert "PASS: one-page structural form roster preserved UTF-16 witness metadata without values or lifecycle changes." in process.stdout
            assert "PASS: root-only form snapshot adapter produced an in-memory candidate without changing host, model, or lifecycle." in process.stdout
            assert "PASS: root-only form adapter rejected a child participant without changing host, model, or lifecycle." in process.stdout
            assert "PASS: a one-page multi-frame reply confirms the root-only adapter rejected a child participant rather than a second source page." in process.stdout
            assert "PASS: stale host generations are rejected and reused caller epochs receive distinct browser operation nonces." in process.stdout
            assert "PASS: manual hibernation was disabled with an explicit reason and released no host." in process.stdout
            assert "PASS: automatic hibernation left every live host attached while renderer capture evidence is absent." in process.stdout
            assert "PASS: private windows read the global site keep-awake preference while private menu mutation is blocked and no private URL is persisted." in process.stdout
            assert "PASS: actual localStorage set/remove/clear messages reached the browser storage jar before their same-connection markers; this is not a durability or stopped-document proof." in process.stdout
            assert "PASS: two distinct WebContent connection incarnations acknowledged independently and their writes reached separate origin jars." in process.stdout or "SKIP: two-client storage marker isolation was not exercised because the pages share one WebContent connection." in process.stdout
            assert "PASS: tagged beforeunload cancellation and acceptance completed across a real cross-origin child participant without closing or handing off the live tab." in process.stdout
            print(f"loopback requests: {dict(counts)}")
            # Manual and automatic requests are expected to fail closed without releasing a host, so none of the
            # already-loaded pages should be fetched again during those checks.
            assert counts["/a"] == 1, f"active page unexpectedly reloaded: {dict(counts)}"
            assert counts["/b1"] == 1 and counts["/b2"] == 1, f"background history unexpectedly replayed without a hibernation transition: {dict(counts)}"
            assert counts["/form"] == 1 and counts["/beforeunload"] == 1, f"protected pages unexpectedly reloaded: {dict(counts)}"
            assert counts["/form-child"] == 1, f"root-only rejection child did not load exactly once: {dict(counts)}"
            assert counts["/private-a"] == 1 and counts["/private-b"] == 1, f"private fixture pages unexpectedly reloaded: {dict(counts)}"
            assert counts["/client-b"] == 2, f"expected one secondary storage-marker page plus one cross-origin observation iframe request: {dict(counts)}"
            assert counts["/frame-same"] == 1, f"same-origin iframe observation page was not loaded exactly once: {dict(counts)}"
            assert counts["/frame-beforeunload"] == 1, f"cross-origin beforeunload participant was not loaded exactly once: {dict(counts)}"
            print(f"PASS: temporary-profile hibernation fixture used Qt platform {environment['QT_QPA_PLATFORM']}")

            # A disposable profile with a future Sessions schema exercises the
            # unexpected persistent-store fallback without touching user data.
            fallback_profile = Path(temporary_directory) / "fallback-profile"
            data_directory = fallback_profile / "data"
            data_directory.mkdir(parents=True)
            sessions_database = data_directory / "Sessions.db"
            with sqlite3.connect(sessions_database) as database:
                database.execute("CREATE TABLE SchemaVersions (store TEXT PRIMARY KEY, version INTEGER NOT NULL)")
                database.execute("INSERT INTO SchemaVersions (store, version) VALUES ('Sessions', 2147483647)")

            fallback_environment = environment.copy()
            fallback_environment["LADYBIRD_HIBERNATION_EXPECT_TRANSIENT_FALLBACK"] = "1"
            fallback = subprocess.run(
                [harness, f"--profile-path={fallback_profile}"],
                env=fallback_environment,
                capture_output=True,
                text=True,
                timeout=30,
            )
            if fallback.stdout:
                print(fallback.stdout, end="")
            if fallback.stderr:
                print(fallback.stderr, file=sys.stderr, end="")
            assert fallback.returncode == 0, f"transient-fallback warning fixture exited {fallback.returncode}"
            assert "PASS: a temporary profile with an unsupported Sessions schema shows one persistent, path-free warning on the first regular window; private and later windows do not repeat it." in fallback.stdout
            with sqlite3.connect(sessions_database) as database:
                version = database.execute("SELECT version FROM SchemaVersions WHERE store = 'Sessions'").fetchone()
            assert version == (2147483647,), f"fallback modified the unsupported Sessions schema marker: {version}"

            pending_profile = Path(temporary_directory) / "pending-profile"
            pending_data_directory = pending_profile / "data"
            pending_data_directory.mkdir(parents=True)
            pending_database_path = pending_data_directory / "Sessions.db"
            pending_nonce = 2049
            pending_window = 801
            pending_tab = 901
            pending_generation = 17
            pending_snapshot = '{"fixture":"unresolved pending release snapshot"}'
            with sqlite3.connect(pending_database_path) as database:
                database.executescript("""
                    CREATE TABLE SchemaVersions (store TEXT PRIMARY KEY, version INTEGER NOT NULL);
                    INSERT INTO SchemaVersions (store, version) VALUES ('Sessions', 13);
                    CREATE TABLE Sessions (
                        id INTEGER PRIMARY KEY,
                        kind INTEGER NOT NULL,
                        tab_model_snapshot TEXT
                    );
                    CREATE TABLE SessionTabs (
                        id INTEGER PRIMARY KEY,
                        session_id INTEGER NOT NULL,
                        tab_ordinal INTEGER NOT NULL,
                        active_url TEXT NOT NULL,
                        current_used_step_index INTEGER NOT NULL,
                        pinned INTEGER NOT NULL DEFAULT 0
                    );
                    CREATE TABLE PendingTabReleases (
                        operation_nonce INTEGER PRIMARY KEY CHECK (operation_nonce > 0),
                        window_id INTEGER NOT NULL,
                        tab_id INTEGER NOT NULL UNIQUE,
                        host_generation INTEGER NOT NULL CHECK (host_generation > 0)
                    );
                    CREATE TRIGGER GuardPendingReleaseTabDelete
                    BEFORE DELETE ON SessionTabs
                    WHEN EXISTS (SELECT 1 FROM PendingTabReleases WHERE tab_id = OLD.id)
                    BEGIN SELECT RAISE(ABORT, 'tab has an unresolved pending release'); END;
                    CREATE TRIGGER GuardPendingReleaseTabUpdate
                    BEFORE UPDATE OF id, session_id, tab_ordinal, active_url, current_used_step_index, pinned ON SessionTabs
                    WHEN EXISTS (SELECT 1 FROM PendingTabReleases WHERE tab_id = OLD.id)
                        AND (NEW.id != OLD.id OR NEW.session_id != OLD.session_id OR NEW.tab_ordinal != OLD.tab_ordinal
                            OR NEW.active_url != OLD.active_url OR NEW.current_used_step_index != OLD.current_used_step_index OR NEW.pinned != OLD.pinned)
                    BEGIN SELECT RAISE(ABORT, 'tab has an unresolved pending release'); END;
                    CREATE TRIGGER GuardPendingReleaseWindowDelete
                    BEFORE DELETE ON Sessions
                    WHEN EXISTS (SELECT 1 FROM PendingTabReleases WHERE window_id = OLD.id)
                    BEGIN SELECT RAISE(ABORT, 'window has an unresolved pending release'); END;
                    CREATE TRIGGER GuardPendingReleaseWindowKind
                    BEFORE UPDATE OF kind ON Sessions
                    WHEN EXISTS (SELECT 1 FROM PendingTabReleases WHERE window_id = OLD.id) AND NEW.kind != OLD.kind
                    BEGIN SELECT RAISE(ABORT, 'window has an unresolved pending release'); END;
                    CREATE TRIGGER GuardPendingReleaseSnapshot
                    BEFORE UPDATE OF tab_model_snapshot ON Sessions
                    WHEN EXISTS (SELECT 1 FROM PendingTabReleases WHERE window_id = OLD.id)
                        AND NEW.tab_model_snapshot IS NOT OLD.tab_model_snapshot
                    BEGIN SELECT RAISE(ABORT, 'window has an unresolved pending release'); END;
                    CREATE TRIGGER GuardPendingReleaseTabInsert
                    BEFORE INSERT ON SessionTabs
                    WHEN EXISTS (SELECT 1 FROM PendingTabReleases WHERE window_id = NEW.session_id)
                    BEGIN SELECT RAISE(ABORT, 'window has an unresolved pending release'); END;
                """)
                database.execute("INSERT INTO Sessions (id, kind, tab_model_snapshot) VALUES (?, 0, ?)", (pending_window, pending_snapshot))
                database.execute("INSERT INTO SessionTabs (id, session_id, tab_ordinal, active_url, current_used_step_index, pinned) VALUES (?, ?, 0, ?, 0, 0)", (pending_tab, pending_window, "https://pending.example/state"))
                database.execute("INSERT INTO PendingTabReleases (operation_nonce, window_id, tab_id, host_generation) VALUES (?, ?, ?, ?)", (pending_nonce, pending_window, pending_tab, pending_generation))
                database.commit()

            def pending_database_state():
                with sqlite3.connect(pending_database_path) as database:
                    schema_version = database.execute("SELECT version FROM SchemaVersions WHERE store = 'Sessions'").fetchall()
                    journal = database.execute("SELECT operation_nonce, window_id, tab_id, host_generation FROM PendingTabReleases").fetchall()
                    sessions = database.execute("SELECT id, kind, tab_model_snapshot FROM Sessions").fetchall()
                    tabs = database.execute("SELECT id, session_id, tab_ordinal, active_url, current_used_step_index, pinned FROM SessionTabs").fetchall()
                    schema_objects = database.execute("SELECT type, name, sql FROM sqlite_master ORDER BY type, name").fetchall()
                    return schema_version, journal, sessions, tabs, schema_objects

            pending_state_before = pending_database_state()
            pending_environment = environment.copy()
            pending_environment["LADYBIRD_HIBERNATION_EXPECT_TRANSIENT_FALLBACK"] = "1"
            pending_environment["LADYBIRD_HIBERNATION_EXPECT_PENDING_FALLBACK"] = "1"
            pending_fallback = subprocess.run(
                [harness, f"--profile-path={pending_profile}"],
                env=pending_environment,
                capture_output=True,
                text=True,
                timeout=30,
            )
            if pending_fallback.stdout:
                print(pending_fallback.stdout, end="")
            if pending_fallback.stderr:
                print(pending_fallback.stderr, file=sys.stderr, end="")
            assert pending_fallback.returncode == 0, f"pending-journal fallback fixture exited {pending_fallback.returncode}"
            assert "PASS: a pending Sessions journal rejected persistent restore, showed the warning, preserved private/later-window warning behavior, and accepted a transient-only tab/snapshot write." in pending_fallback.stdout
            pending_state_after = pending_database_state()
            assert pending_state_after == pending_state_before, "pending-journal fallback or transient session writes modified persistent Sessions state"
    finally:
        server.shutdown()
        server.server_close()


if __name__ == "__main__":
    main()
