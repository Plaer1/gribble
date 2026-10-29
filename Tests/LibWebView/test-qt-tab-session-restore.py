#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

import http.server
import json
import os
import runpy
import socket
import sqlite3
import subprocess
import sys
import tempfile
import threading
import time

from pathlib import Path

devtools_helpers = runpy.run_path(str(Path(__file__).with_name("test-devtools-client-follows-the-tab.py")))
DevToolsClient = devtools_helpers["DevToolsClient"]
ConnectionClosed = devtools_helpers["ConnectionClosed"]
TIMEOUT_SECONDS = devtools_helpers["TIMEOUT_SECONDS"]
TAB_COUNT = 3000


class BackgroundRequestServer(http.server.ThreadingHTTPServer):
    daemon_threads = True

    def __init__(self):
        super().__init__(("127.0.0.1", 0), BackgroundRequestHandler)
        self._lock = threading.Lock()
        self.background_requests = []

    def record_background_request(self, path):
        with self._lock:
            self.background_requests.append(path)

    def request_snapshot(self):
        with self._lock:
            return list(self.background_requests)


class BackgroundRequestHandler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        if self.path.startswith("/tabs/"):
            self.server.record_background_request(self.path)
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(b"<!doctype html><title>restore fixture</title>")

    def log_message(self, format, *args):
        pass


def wait_until(description, condition, timeout=TIMEOUT_SECONDS):
    deadline = time.monotonic() + timeout
    while time.monotonic() < deadline:
        result = condition()
        if result:
            return result
        time.sleep(0.05)
    raise AssertionError(f"Timed out waiting for {description}")


def process_tree_rss_kib(pid):
    """Return the Linux RSS sum for the browser and its current descendants, if available."""
    if not Path("/proc").is_dir():
        return None
    pending = [pid]
    seen = set()
    total_kib = 0
    while pending:
        current = pending.pop()
        if current in seen:
            continue
        seen.add(current)
        try:
            status = Path(f"/proc/{current}/status").read_text()
            children = Path(f"/proc/{current}/task/{current}/children").read_text().split()
        except OSError:
            continue
        for line in status.splitlines():
            if line.startswith("VmRSS:"):
                total_kib += int(line.split()[1])
                break
        pending.extend(int(child) for child in children)
    return total_kib


def start_browser(browser_binary, profile, environment):
    deadline = time.monotonic() + TIMEOUT_SECONDS
    stderr_lines = []
    for _ in range(5):
        if time.monotonic() >= deadline:
            break
        devtools_port = devtools_helpers["helpers"]["unused_port"]()
        started = time.monotonic()
        process = subprocess.Popen(
            [
                browser_binary,
                f"--profile-path={profile}",
                f"--devtools={devtools_port}",
                "--expose-internals-object",
            ],
            env=environment,
            stdout=subprocess.DEVNULL,
            stderr=subprocess.PIPE,
            text=True,
        )
        bind_failed = threading.Event()

        def forward_stderr(stderr=process.stderr):
            assert stderr is not None
            for line in stderr:
                stderr_lines.append(line.rstrip())
                sys.stderr.write(line)
                if line.startswith("Unable to launch devtools server"):
                    bind_failed.set()

        threading.Thread(target=forward_stderr, daemon=True).start()
        while not bind_failed.is_set() and process.poll() is None and time.monotonic() < deadline:
            try:
                client = DevToolsClient(devtools_port, deadline=min(deadline, time.monotonic() + 1))
                return process, client, devtools_port, started
            except (OSError, ConnectionClosed):
                if process.poll() is not None:
                    break
        devtools_helpers["stop"](process)
    raise AssertionError(f"Ordinary Qt browser did not start DevTools; stderr: {stderr_lines[-30:]}")


def read_dashboard_stats(client):
    serialized = client.evaluate("window.__qtTabRestoreStats ? JSON.stringify(window.__qtTabRestoreStats.data) : null")
    if serialized in (None, "null"):
        return None
    return json.loads(serialized)


def request_dashboard_stats(client):
    return client.evaluate(
        """
        (() => {
            window.__qtTabRestoreStats ??= { count: 0, data: null };
            if (!window.__qtTabRestoreListenerInstalled) {
                window.__qtTabRestoreListenerInstalled = true;
                document.addEventListener('WebUIMessage', event => {
                    if (event.detail?.name === 'dashboardStats') {
                        window.__qtTabRestoreStats.count++;
                        window.__qtTabRestoreStats.data = event.detail.data;
                    }
                });
            }
            const previous = window.__qtTabRestoreStats.count;
            ladybird.sendMessage('getDashboardStats');
            return previous;
        })()
        """
    )


def collect_stats(client):
    previous = request_dashboard_stats(client)
    if isinstance(previous, str):
        previous = json.loads(previous)
    wait_until(
        "dashboardStats from the ordinary Qt browser",
        lambda: (
            read_dashboard_stats(client)
            if client.evaluate("window.__qtTabRestoreStats.count") != previous
            else None
        ),
    )
    return read_dashboard_stats(client)


def list_devtools_tabs(client):
    client.send({"to": "root", "type": "listTabs"})
    return client.receive_matching(lambda packet: packet.get("from") == "root" and "tabs" in packet)["tabs"]


def watch_frame_target_for_tab(client, tab):
    actor = tab["actor"]
    client.send({"to": actor, "type": "getWatcher"})
    watcher = client.receive_matching(lambda packet: packet.get("from") == actor and "actor" in packet)["actor"]
    client.send({"to": watcher, "type": "watchTargets", "targetType": "frame"})
    client.follow_frame_target()


def read_session_snapshots(profile):
    database_path = profile / "data" / "Sessions.db"
    connection = sqlite3.connect(f"file:{database_path}?mode=ro", uri=True, timeout=5)
    try:
        rows = connection.execute("SELECT tab_model_snapshot FROM Sessions WHERE tab_model_snapshot IS NOT NULL").fetchall()
    finally:
        connection.close()
    return [json.loads(row[0]) for row in rows]


def prepare_profile(profile, seed_binary, tab_count, url_prefix, mode):
    profile.mkdir(parents=True, exist_ok=False)
    seed_data_directory = profile / "data"
    subprocess.run(
        [seed_binary, str(seed_data_directory), str(tab_count), url_prefix, mode],
        check=True,
        text=True,
        timeout=TIMEOUT_SECONDS,
    )
    config = profile / "config"
    config.mkdir()
    (config / "Settings.json").write_text(json.dumps({"restorePreviousSession": True}))


def run_restore_case(browser_binary, seed_binary, server, mode, tab_count):
    with tempfile.TemporaryDirectory(prefix=f"ladybird-qt-restore-{mode}-") as temporary_directory:
        profile = Path(temporary_directory) / "profile"
        url_prefix = f"http://127.0.0.1:{server.server_port}/tabs/"
        prepare_profile(profile, seed_binary, tab_count, url_prefix, mode)

        environment = os.environ.copy()
        environment["QT_QPA_PLATFORM"] = "offscreen"
        process, client, _devtools_port, started = start_browser(browser_binary, profile, environment)
        try:
            wait_until(
                "the restored about:newtab page",
                lambda: client.tab().get("url") == "about:newtab",
            )
            client.watch_frame_targets()
            stats = collect_stats(client)
            restore_seconds = time.monotonic() - started
            rss_kib = process_tree_rss_kib(process.pid)

            expected = {
                "logicalTabCount": tab_count,
                "dormantTabCount": tab_count - 1,
                "liveTabCount": 1,
                "materializedHostCount": 1,
                "liveViewCount": 1,
                "pendingHostCount": 0,
                "stackCount": 1 if mode == "stack" else 0,
            }
            for key, value in expected.items():
                assert stats.get(key) == value, f"{mode}: {key} expected {value}, got {stats.get(key)!r}; stats={stats}"

            # Repeated dashboard sampling must not wake a background URL. Keep checking through an elapsed interval.
            for _ in range(3):
                collect_stats(client)
                time.sleep(0.75)
            hits = server.request_snapshot()
            assert not hits, f"{mode}: dormant pages generated HTTP requests: {hits[:20]} (total {len(hits)})"

            rss_text = "unavailable" if rss_kib is None else f"{rss_kib} KiB"
            print(
                f"PASS: ordinary Qt {mode} restore: {tab_count} logical, {tab_count - 1} dormant, "
                f"1 host/view; startup-to-stats {restore_seconds:.2f}s; browser-tree RSS {rss_text}; "
                "no dormant HTTP requests"
            )
        finally:
            client.close()
            devtools_helpers["stop"](process)


def run_multi_window_case(browser_binary, seed_binary, server):
    mode = "multi"
    tab_count_per_window = 4
    with tempfile.TemporaryDirectory(prefix="ladybird-qt-restore-multi-") as temporary_directory:
        profile = Path(temporary_directory) / "profile"
        url_prefix = f"http://127.0.0.1:{server.server_port}/tabs/"
        prepare_profile(profile, seed_binary, tab_count_per_window, url_prefix, mode)
        seeded_snapshots = read_session_snapshots(profile)
        assert len(seeded_snapshots) == 2, f"seeded snapshots: {seeded_snapshots}"
        seeded_tab_ids = {snapshot["window"]: {tab["id"] for tab in snapshot["tabs"]} for snapshot in seeded_snapshots}

        environment = os.environ.copy()
        environment["QT_QPA_PLATFORM"] = "offscreen"
        process, client, _devtools_port, started = start_browser(browser_binary, profile, environment)
        try:
            tabs = wait_until(
                "both restored about:newtab DevTools targets",
                lambda: (
                    current_tabs
                    if len(current_tabs := list_devtools_tabs(client)) == 2 and all(tab.get("url") == "about:newtab" for tab in current_tabs)
                    else None
                ),
            )
            watch_frame_target_for_tab(client, tabs[0])
            stats = collect_stats(client)
            restore_seconds = time.monotonic() - started
            rss_kib = process_tree_rss_kib(process.pid)

            expected = {
                "logicalTabCount": 2 * tab_count_per_window,
                "dormantTabCount": 2 * (tab_count_per_window - 1),
                "liveTabCount": 2,
                "materializedHostCount": 2,
                "liveViewCount": 2,
                "pendingHostCount": 0,
                "stackCount": 4,
            }
            for key, value in expected.items():
                assert stats.get(key) == value, f"multi-window: {key} expected {value}, got {stats.get(key)!r}; stats={stats}"

            restored_snapshots = read_session_snapshots(profile)
            assert len(restored_snapshots) == 2, f"restored snapshots: {restored_snapshots}"
            restored_by_window = {snapshot["window"]: snapshot for snapshot in restored_snapshots}
            assert set(restored_by_window) == set(seeded_tab_ids), f"window IDs changed: {set(restored_by_window)}"
            for window_id, snapshot in restored_by_window.items():
                assert {tab["id"] for tab in snapshot["tabs"]} == seeded_tab_ids[window_id], f"tab IDs changed in window {window_id}"
                assert len(snapshot["tabs"]) == tab_count_per_window
                assert len(snapshot["stacks"]) == 2

            all_stack_ids = [stack["id"] for snapshot in restored_snapshots for stack in snapshot["stacks"]]
            assert len(set(all_stack_ids)) == 4, f"stack IDs were not made profile-unique: {all_stack_ids}"
            layouts_by_name = {}
            for snapshot in restored_snapshots:
                stacks = {stack["id"]: stack for stack in snapshot["stacks"]}
                root_item = snapshot["children"][0]
                assert root_item["type"] == "stack"
                root_stack = stacks[root_item["id"]]
                layouts_by_name[root_stack["name"]] = tuple(child["type"] for child in root_stack["children"])
            assert layouts_by_name == {
                "First window root": ("stack",),
                "Second window root": ("tab", "stack"),
            }, f"window stack topologies changed: {layouts_by_name}"

            for _ in range(3):
                collect_stats(client)
                time.sleep(0.75)
            hits = server.request_snapshot()
            assert not hits, f"multi-window: dormant pages generated HTTP requests: {hits[:20]} (total {len(hits)})"

            rss_text = "unavailable" if rss_kib is None else f"{rss_kib} KiB"
            print(
                f"PASS: ordinary Qt multi-window restore: 2 windows, 8 logical, 6 dormant, 2 hosts/views; "
                f"distinct nested topology; startup-to-stats {restore_seconds:.2f}s; browser-tree RSS {rss_text}; "
                "no dormant HTTP requests"
            )
        finally:
            client.close()
            devtools_helpers["stop"](process)


def main():
    if len(sys.argv) != 3:
        raise SystemExit(f"Usage: {Path(sys.argv[0]).name} LADYBIRD_BINARY SEED_QT_TAB_SESSION_BINARY")
    browser_binary, seed_binary = sys.argv[1:]
    server = BackgroundRequestServer()
    threading.Thread(target=server.serve_forever, daemon=True).start()
    try:
        run_restore_case(browser_binary, seed_binary, server, "flat", TAB_COUNT)
        run_restore_case(browser_binary, seed_binary, server, "stack", TAB_COUNT)
        run_multi_window_case(browser_binary, seed_binary, server)
    finally:
        server.shutdown()
        server.server_close()


if __name__ == "__main__":
    main()
