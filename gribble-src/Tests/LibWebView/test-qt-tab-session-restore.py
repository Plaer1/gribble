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
from urllib.parse import urlsplit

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
        self.delay_background_requests = False
        self.delayed_response_gates = []
        self.delayed_background_requests = []
        self.delayed_background_in_flight = 0
        self.maximum_delayed_background_in_flight = 0
        self.completed_delayed_background_requests = 0

    def begin_restore_probe(self, delay_background_requests):
        with self._lock:
            self.background_requests.clear()
            self.delayed_background_requests.clear()
            self.delayed_background_in_flight = 0
            self.maximum_delayed_background_in_flight = 0
            self.completed_delayed_background_requests = 0
            self.delay_background_requests = delay_background_requests
            self.delayed_response_gates.clear()

    def record_background_request(self, path):
        with self._lock:
            self.background_requests.append(path)
            is_slow_background = self.delay_background_requests and path.startswith("/tabs/") and path.rsplit("/", 1)[-1].isdigit()
            if is_slow_background:
                self.delayed_background_requests.append(path)
                self.delayed_background_in_flight += 1
                self.maximum_delayed_background_in_flight = max(
                    self.maximum_delayed_background_in_flight, self.delayed_background_in_flight
                )
                response_gate = threading.Event()
                self.delayed_response_gates.append(response_gate)
                return response_gate
            return None

    def finish_delayed_background_request(self):
        with self._lock:
            self.delayed_background_in_flight -= 1
            self.completed_delayed_background_requests += 1

    def release_next_delayed_background_response(self):
        with self._lock:
            gate = next((gate for gate in self.delayed_response_gates if not gate.is_set()), None)
            if gate is None:
                return False
            gate.set()
            return True

    def release_delayed_background_responses(self):
        with self._lock:
            for gate in self.delayed_response_gates:
                gate.set()

    def request_snapshot(self):
        with self._lock:
            return list(self.background_requests)

    def delayed_background_snapshot(self):
        with self._lock:
            return (
                list(self.delayed_background_requests),
                self.delayed_background_in_flight,
                self.maximum_delayed_background_in_flight,
                self.completed_delayed_background_requests,
            )


class BackgroundRequestHandler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        response_gate = None
        if self.path.startswith("/tabs/"):
            response_gate = self.server.record_background_request(self.path)
        try:
            if response_gate:
                response_gate.wait()
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(b"<!doctype html><title>restore fixture</title>")
        finally:
            if response_gate:
                self.server.finish_delayed_background_request()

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


def start_browser(browser_binary, profile, environment, extra_arguments=()):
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
                *extra_arguments,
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


def request_dashboard_stats(client, include_stack_summaries=False):
    script = """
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
            ladybird.sendMessage('getDashboardStats', { includeStackSummaries: __INCLUDE_STACK_SUMMARIES__ });
            return previous;
        })()
        """
    script = script.replace("__INCLUDE_STACK_SUMMARIES__", "true" if include_stack_summaries else "false")
    return client.evaluate(script)


def collect_stats(client, include_stack_summaries=False):
    previous = request_dashboard_stats(client, include_stack_summaries)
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


def request_stack_activation(client, payload):
    script = """
        (() => {
            window.__qtStackActivationResults ??= {};
            if (!window.__qtStackActivationListenerInstalled) {
                window.__qtStackActivationListenerInstalled = true;
                document.addEventListener('WebUIMessage', event => {
                    if (event.detail?.name === 'dashboardStackActivationResult') {
                        window.__qtStackActivationResults[event.detail.data.requestId] = event.detail.data;
                    }
                });
            }
            ladybird.sendMessage('activateDashboardStack', __PAYLOAD__);
            return true;
        })()
        """.replace("__PAYLOAD__", json.dumps(payload))
    client.evaluate(script)
    request_id = payload["requestId"]
    return wait_until(
        f"dashboard stack activation result {request_id}",
        lambda: (
            json.loads(serialized)
            if (serialized := client.evaluate(f"JSON.stringify(window.__qtStackActivationResults?.[{request_id}] ?? null)")) not in (None, "null")
            else None
        ),
    )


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
    (config / "Settings.json").write_text(json.dumps({"firstRunComplete": True, "restorePreviousSession": True}))


def run_restore_case(browser_binary, seed_binary, server, mode, tab_count, qpa_platform="offscreen", extra_browser_arguments=()):
    with tempfile.TemporaryDirectory(prefix=f"ladybird-qt-restore-{mode}-") as temporary_directory:
        profile = Path(temporary_directory) / "profile"
        url_prefix = f"http://127.0.0.1:{server.server_port}/tabs/"
        prepare_profile(profile, seed_binary, tab_count, url_prefix, mode)

        environment = os.environ.copy()
        environment["QT_QPA_PLATFORM"] = qpa_platform
        process, client, devtools_port, started = start_browser(browser_binary, profile, environment, extra_browser_arguments)
        try:
            restored_tab = wait_until(
                "the restored about:newtab page",
                lambda: next((tab for tab in list_devtools_tabs(client) if tab.get("url") == "about:newtab"), None),
            )
            watch_frame_target_for_tab(client, restored_tab)
            stats = collect_stats(client)
            restore_seconds = time.monotonic() - started
            rss_kib = process_tree_rss_kib(process.pid)

            expected = {
                "logicalTabCount": tab_count,
                "dormantTabCount": tab_count - 1,
                "liveTabCount": 1,
                "stackCount": 1 if mode == "stack" else 0,
            }
            for key, value in expected.items():
                assert stats.get(key) == value, f"{mode}: {key} expected {value}, got {stats.get(key)!r}; stats={stats}"
            for key in ("liveViewCount", "materializedHostCount", "pendingHostCount"):
                assert key in stats and stats[key] is None, f"{mode}: expected unavailable host metric {key}=null, got {stats.get(key)!r}; stats={stats}"

            # Repeated dashboard sampling must not wake a background URL. Keep checking through an elapsed interval.
            for _ in range(3):
                collect_stats(client)
                time.sleep(0.75)
            hits = server.request_snapshot()
            assert not hits, f"{mode}: dormant pages generated HTTP requests: {hits[:20]} (total {len(hits)})"

            rss_text = "unavailable" if rss_kib is None else f"{rss_kib} KiB"
            print(
                f"PASS: ordinary Qt {mode} restore: {tab_count} logical, {tab_count - 1} dormant, "
                f"1 live model tab; startup-to-stats {restore_seconds:.2f}s; browser-tree RSS {rss_text}; "
                "host/view counts unavailable (dashboard JSON null); no dormant HTTP requests"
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
        process, client, devtools_port, started = start_browser(browser_binary, profile, environment)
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
                "stackCount": 4,
            }
            for key, value in expected.items():
                assert stats.get(key) == value, f"multi-window: {key} expected {value}, got {stats.get(key)!r}; stats={stats}"
            for key in ("liveViewCount", "materializedHostCount", "pendingHostCount"):
                assert key in stats and stats[key] is None, f"multi-window: expected unavailable host metric {key}=null, got {stats.get(key)!r}; stats={stats}"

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
                "First window root": ("tab", "stack"),
                "Second window root": ("tab", "stack"),
            }, f"window stack topologies changed: {layouts_by_name}"

            # Ask each real about:newtab document for its own window-scoped stack summaries.
            # DevTools permits one client connection at a time, so close/reconnect before
            # switching the watched top-level tab target. Actor names are connection-scoped;
            # use the browser-owned browsingContextID (the stable view ID) across reconnects.
            first_view_id = tabs[0]["browsingContextID"]
            first_stack_stats = collect_stats(client, include_stack_summaries=True)
            client.close()
            client = DevToolsClient(devtools_port)
            refreshed_tabs = wait_until(
                "both dashboard targets after reconnect",
                lambda: (
                    current_tabs
                    if len(current_tabs := list_devtools_tabs(client)) == 2 and all(tab.get("url") == "about:newtab" for tab in current_tabs)
                    else None
                ),
            )
            second_tab = next(tab for tab in refreshed_tabs if tab["browsingContextID"] != first_view_id)
            watch_frame_target_for_tab(client, second_tab)
            second_stack_stats = collect_stats(client, include_stack_summaries=True)

            per_window_summaries = [first_stack_stats.get("stackSummaries"), second_stack_stats.get("stackSummaries")]
            titles_by_window = {tuple(summary["title"] for summary in summaries): summaries for summaries in per_window_summaries}
            expected_titles = {
                ("First window root", "First window nested"),
                ("Second window root", "Second window nested"),
            }
            assert set(titles_by_window) == expected_titles, f"dashboard stack summaries crossed or missed windows: {titles_by_window}"
            window_ids = set()
            for summaries in per_window_summaries:
                assert len(summaries) == 2, summaries
                assert [summary["depth"] for summary in summaries] == [0, 1], summaries
                assert all(summary["windowId"] == summaries[0]["windowId"] for summary in summaries), summaries
                assert all(isinstance(summary["id"], str) and summary["id"].isascii() and summary["id"].isdecimal() for summary in summaries), summaries
                window_ids.add(summaries[0]["windowId"])
            assert len(window_ids) == 2, f"dashboard summaries reused one window identity: {window_ids}"
            seeded_window_ids = {int(window_id) for window_id in seeded_tab_ids}
            assert {int(window_id) for window_id in window_ids} == seeded_window_ids, f"dashboard summary windows differ from seeded model windows: {window_ids} vs {seeded_window_ids}"
            stack_ids = [summary["id"] for summaries in per_window_summaries for summary in summaries]
            assert len(set(stack_ids)) == 4, f"dashboard summaries reused stack IDs across windows: {stack_ids}"
            first_root = titles_by_window[("First window root", "First window nested")]
            second_root = titles_by_window[("Second window root", "Second window nested")]
            assert [item["directChildCount"] for item in first_root] == [2, 3], first_root
            assert [item["directChildCount"] for item in second_root] == [2, 3], second_root
            assert first_root[0]["id"] == "9007199254740992" and first_root[1]["id"] == "9007199254740993", first_root
            assert all(stats["stackSummariesAvailable"] for stats in (first_stack_stats, second_stack_stats))
            assert all(not stats["stackSummariesTruncated"] for stats in (first_stack_stats, second_stack_stats))

            first_window_id = first_root[0]["windowId"]
            second_window_id = second_root[0]["windowId"]
            nested_stack = first_root[1]
            first_window_snapshot = next(snapshot for snapshot in restored_snapshots if int(snapshot["window"]) == int(first_window_id))
            persisted_nested = next(stack for stack in first_window_snapshot["stacks"] if int(stack["id"]) == int(nested_stack["id"]))
            first_nested_child = persisted_nested["children"][0]
            assert first_nested_child["type"] == "tab", first_nested_child
            expected_target_id = persisted_nested.get("lastActiveTab", first_nested_child["id"])
            expected_target = next(tab for tab in first_window_snapshot["tabs"] if tab["id"] == expected_target_id)
            expected_request_path = urlsplit(expected_target["url"]).path
            assert not server.request_snapshot(), f"restored dormant tabs loaded before stack activation: {server.request_snapshot()}"
            first_tab = next(tab for tab in refreshed_tabs if tab["browsingContextID"] == first_view_id)
            watch_frame_target_for_tab(client, first_tab)

            unsafe_number_result = request_stack_activation(
                client,
                {
                    "requestId": 9000,
                    # This adjacent value cannot be represented exactly by a JS Number.
                    # The native bridge must reject numeric IDs instead of guessing.
                    "stackId": 9007199254740993,
                    "windowId": first_window_id,
                    "modelRevision": first_stack_stats["modelRevision"],
                },
            )
            assert not unsafe_number_result["success"], f"unsafe numeric stack ID was accepted: {unsafe_number_result}"
            numeric_revision_result = request_stack_activation(
                client,
                {
                    "requestId": 9004,
                    "stackId": nested_stack["id"],
                    "windowId": first_window_id,
                    "modelRevision": int(first_stack_stats["modelRevision"]),
                },
            )
            assert not numeric_revision_result["success"], f"numeric model revision was accepted: {numeric_revision_result}"

            foreign_result = request_stack_activation(
                client,
                {
                    "requestId": 9001,
                    "stackId": second_root[0]["id"],
                    "windowId": first_window_id,
                    "modelRevision": first_stack_stats["modelRevision"],
                },
            )
            assert not foreign_result["success"], f"cross-window stack activation was accepted: {foreign_result}"
            stale_result = request_stack_activation(
                client,
                {
                    "requestId": 9002,
                    "stackId": nested_stack["id"],
                    "windowId": first_window_id,
                    "modelRevision": str(max(0, int(first_stack_stats["modelRevision"]) - 1)),
                },
            )
            assert not stale_result["success"], f"stale dashboard stack activation was accepted: {stale_result}"
            removed_result = request_stack_activation(
                client,
                {
                    "requestId": 9003,
                    "stackId": 99999999,
                    "windowId": first_window_id,
                    "modelRevision": first_stack_stats["modelRevision"],
                },
            )
            assert not removed_result["success"], f"removed stack activation was accepted: {removed_result}"
            assert not server.request_snapshot(), f"rejected stack activation materialized a tab: {server.request_snapshot()}"

            clicked = client.evaluate(
                """
                (() => {
                    const row = [...document.querySelectorAll('.stack-summary-list li')]
                        .find(item => item.querySelector('strong')?.textContent === 'First window nested');
                    const button = row?.querySelector('.stack-open-button');
                    if (!button || button.disabled) return false;
                    button.click();
                    return true;
                })()
                """
            )
            assert clicked in (True, "true"), f"Nested stack activation button was not available: {clicked}"
            wait_until(
                "only the last-active descendant of the selected stack to load",
                lambda: expected_request_path in server.request_snapshot(),
            )
            time.sleep(0.5)
            activated_requests = server.request_snapshot()
            assert activated_requests == [expected_request_path], f"Stack activation loaded siblings: {activated_requests}, expected only {expected_request_path}"

            for _ in range(3):
                collect_stats(client)
                time.sleep(0.75)
            hits = server.request_snapshot()
            assert hits == [expected_request_path], f"multi-window: stack activation loaded a sibling or unrelated tab: {hits}"

            rss_text = "unavailable" if rss_kib is None else f"{rss_kib} KiB"
            print(
                f"PASS: ordinary Qt multi-window restore: 2 windows, 8 logical, 6 dormant, 2 live model tabs; "
                f"distinct nested topology; startup-to-stats {restore_seconds:.2f}s; browser-tree RSS {rss_text}; "
                "host/view counts unavailable (dashboard JSON null); only the selected nested-stack descendant loaded; siblings remained dormant"
            )
        finally:
            client.close()
            devtools_helpers["stop"](process)



def prepare_bounded_restore_profile(profile, seed_binary, server, lazy_restore, startup_mode="last-session"):
    url_prefix = f"http://127.0.0.1:{server.server_port}/tabs/"
    prepare_profile(profile, seed_binary, 10, url_prefix, "flat")

    # Reuse the normal SessionStore seed, then make its selected dashboard row an HTTP page and
    # mark one actual background row pinned. This keeps selection, pinning and order in the real DB.
    database_path = profile / "data" / "Sessions.db"
    connection = sqlite3.connect(database_path)
    try:
        rows = connection.execute("SELECT id, tab_ordinal FROM SessionTabs ORDER BY tab_ordinal").fetchall()
        assert len(rows) == 10, rows
        connection.execute("UPDATE SessionTabs SET active_url = ? WHERE id = ?", (url_prefix + "selected", rows[0][0]))
        connection.execute("UPDATE SessionTabs SET pinned = 1 WHERE id = ?", (rows[1][0],))
        connection.commit()
        pinned = connection.execute("SELECT active_url FROM SessionTabs WHERE pinned != 0").fetchall()
        assert pinned == [(url_prefix + "1",)], pinned
    finally:
        connection.close()

    startup = {"mode": startup_mode, "lazyRestoreTabs": lazy_restore}
    if startup_mode == "specific-pages":
        startup["startupURLs"] = [url_prefix + "configured"]
    settings = {"firstRunComplete": True, "restorePreviousSession": startup_mode == "last-session", "startup": startup}
    (profile / "config" / "Settings.json").write_text(json.dumps(settings))


def run_bounded_lazy_restore_probe(browser_binary, seed_binary, server):
    background_paths = {f"/tabs/{index}" for index in range(1, 10)}
    selected_path = "/tabs/selected"

    for lazy_restore in (True, False):
        label = "lazy-on" if lazy_restore else "lazy-off"
        server.begin_restore_probe(delay_background_requests=not lazy_restore)
        with tempfile.TemporaryDirectory(prefix=f"ladybird-qt-restore-{label}-") as temporary_directory:
            profile = Path(temporary_directory) / "profile"
            prepare_bounded_restore_profile(profile, seed_binary, server, lazy_restore)
            # This acceptance mode runs the ordinary Qt browser on the caller-owned display,
            # not the offscreen or WebDriver session path.
            environment = os.environ.copy()
            environment.pop("QT_QPA_PLATFORM", None)
            process, client, _, _ = start_browser(browser_binary, profile, environment)
            try:
                wait_until(f"{label} selected session request", lambda: selected_path in server.request_snapshot())
                if lazy_restore:
                    # The pinned page and all eight other background pages remain deferred.
                    time.sleep(1.0)
                    requests = server.request_snapshot()
                    assert requests == [selected_path], f"lazy restore fetched a pinned/background page: {requests}"
                    assert server.delayed_background_snapshot()[0] == [], server.delayed_background_snapshot()
                    print("PASS: lazy restore loaded only the selected session page; pinned and eight background tabs stayed deferred")
                else:
                    wait_until(
                        "four slow background restores to occupy the queue",
                        lambda: len(server.delayed_background_snapshot()[0]) >= 4,
                    )
                    started, in_flight, maximum, _ = server.delayed_background_snapshot()
                    assert in_flight == maximum == 4, server.delayed_background_snapshot()
                    assert set(started) <= background_paths, started
                    # Keep all four network responses open. A slot released by the initial about:blank
                    # host would start a fifth URL before any restored response can finish.
                    time.sleep(1.0)
                    started, in_flight, maximum, _ = server.delayed_background_snapshot()
                    assert len(started) == in_flight == maximum == 4, server.delayed_background_snapshot()
                    assert len(server.request_snapshot()) == 5, server.request_snapshot()
                    for completed_count in range(1, 10):
                        assert server.release_next_delayed_background_response(), server.delayed_background_snapshot()
                        expected_started = min(4 + completed_count, 9)
                        wait_until(
                            f"background response {completed_count} to complete and queue to refill",
                            lambda completed_count=completed_count, expected_started=expected_started: (
                                (snapshot := server.delayed_background_snapshot())[3] >= completed_count
                                and len(snapshot[0]) == expected_started
                            ),
                        )
                        started, in_flight, maximum, completed = server.delayed_background_snapshot()
                        assert in_flight <= 4 and maximum <= 4, server.delayed_background_snapshot()
                    requests = server.request_snapshot()
                    assert len(requests) == 10 and requests.count(selected_path) == 1, requests
                    assert set(requests) == background_paths | {selected_path}, requests
                    assert server.delayed_background_snapshot()[1:] == (0, 4, 9), server.delayed_background_snapshot()
                    print("PASS: lazy-off restored the pinned page and eight background pages through at most four concurrent loads")
            finally:
                server.release_delayed_background_responses()
                client.close()
                devtools_helpers["stop"](process)

    # Verify explicit positional startup URLs suppress configured Specific Pages URLs. This separate
    # profile uses the same normal session seed but selects Specific Pages, so session restore is not requested.
    server.begin_restore_probe(delay_background_requests=False)
    with tempfile.TemporaryDirectory(prefix="ladybird-qt-restore-cli-precedence-") as temporary_directory:
        profile = Path(temporary_directory) / "profile"
        prepare_bounded_restore_profile(profile, seed_binary, server, True, startup_mode="specific-pages")
        environment = os.environ.copy()
        environment.pop("QT_QPA_PLATFORM", None)
        cli_url = f"http://127.0.0.1:{server.server_port}/tabs/cli"
        process, client, _, _ = start_browser(browser_binary, profile, environment, [cli_url])
        try:
            wait_until("explicit CLI startup URL", lambda: "/tabs/cli" in server.request_snapshot())
            time.sleep(0.5)
            requests = server.request_snapshot()
            assert "/tabs/configured" not in requests, f"configured startup URL was opened alongside explicit CLI URL: {requests}"
            assert requests.count("/tabs/cli") == 1, requests
            print("PASS: explicit CLI startup URL took precedence over configured Specific Pages URL")
        finally:
            client.close()
            devtools_helpers["stop"](process)


def run_tab_load_probe(browser_binary, server):
    # Run under xvfb-run with xdotool. Positional URLs exercise ordinary new
    # window and background admission, without WebDriver changing startup.
    paths = [f"/tabs/{index}" for index in range(4)]
    urls = [f"http://127.0.0.1:{server.server_port}{path}" for path in paths]
    for policy, threshold, eager in (
        (None, 0, 4),
        ("on-focus", 10, 1),
        ("after-threshold", 1, 1),
        ("after-threshold", 2, 2),
        ("after-threshold", 3, 3),
        ("after-threshold", 4, 4),
    ):
        server.begin_restore_probe(delay_background_requests=False)
        with tempfile.TemporaryDirectory(prefix="gribble-tab-load-") as temporary_directory:
            profile = Path(temporary_directory)
            (profile / "config").mkdir()
            settings = {"firstRunComplete": True, "restorePreviousSession": False}
            if policy:
                settings["tabs"] = {"tabLoadPolicy": policy, "tabLoadThreshold": threshold}
            (profile / "config" / "Settings.json").write_text(json.dumps(settings))
            process, client, _, _ = start_browser(browser_binary, profile, dict(os.environ, QT_QPA_PLATFORM="xcb"), urls)
            try:
                wait_until("eager requests", lambda: len(server.request_snapshot()) >= eager)
                time.sleep(0.75)
                requests = server.request_snapshot()
                assert sorted(requests) == paths[:eager], (policy, threshold, requests)
                if eager < len(paths):
                    window = subprocess.check_output(
                        ["xdotool", "search", "--onlyvisible", "--pid", str(process.pid)], text=True
                    ).splitlines()[-1]
                    subprocess.run(["xdotool", "windowfocus", "--sync", window, "key", "ctrl+4"], timeout=5, check=True)
                    wait_until("selected deferred request", lambda: paths[3] in server.request_snapshot())
                    time.sleep(0.5)
                    requests = server.request_snapshot()
                    assert sorted(requests) == paths[:eager] + [paths[3]], (policy, threshold, requests)
                print(f"PASS: {policy or 'default'} threshold {threshold}, {eager} of 4 pages loaded on open")
            finally:
                client.close()
                devtools_helpers["stop"](process)


def main():
    if len(sys.argv) not in (3, 4) or (len(sys.argv) == 4 and sys.argv[3] != "--bounded-lazy-restore-probe"):
        raise SystemExit(f"Usage: {Path(sys.argv[0]).name} LADYBIRD_BINARY (--tab-load-probe | SEED_QT_TAB_SESSION_BINARY [--bounded-lazy-restore-probe])")
    browser_binary, seed_binary = sys.argv[1:3]
    bounded_probe = len(sys.argv) == 4
    server = BackgroundRequestServer()
    threading.Thread(target=server.serve_forever, daemon=True).start()
    try:
        if seed_binary == "--tab-load-probe":
            run_tab_load_probe(browser_binary, server)
        elif bounded_probe:
            run_bounded_lazy_restore_probe(browser_binary, seed_binary, server)
        else:
            run_restore_case(browser_binary, seed_binary, server, "flat", TAB_COUNT)
            run_restore_case(browser_binary, seed_binary, server, "stack", TAB_COUNT)
            run_multi_window_case(browser_binary, seed_binary, server)
    finally:
        server.shutdown()
        server.server_close()


if __name__ == "__main__":
    main()
