#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

"""Verify native session-window identity scope using a seeded ordinary Qt profile."""

import json
import os
import runpy
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import urlsplit

restore = runpy.run_path(str(Path(__file__).with_name("test-qt-tab-session-restore.py")), run_name="u03_identity_restore_helpers")
devtools_helpers = runpy.run_path(str(Path(__file__).with_name("test-devtools-client-follows-the-tab.py")), run_name="u03_identity_devtools_helpers")
TIMEOUT = restore["TIMEOUT_SECONDS"]


class IdentityWindowServer(ThreadingHTTPServer):
    daemon_threads = True

    def __init__(self):
        super().__init__(("127.0.0.1", 0), IdentityWindowHandler)
        self._lock = threading.Lock()
        self.requests = []

    def record(self, path, user_agent):
        with self._lock:
            self.requests.append({"path": path, "userAgent": user_agent})

    def request_snapshot(self):
        with self._lock:
            return list(self.requests)


class IdentityWindowHandler(BaseHTTPRequestHandler):
    def do_GET(self):
        self.server.record(self.path, self.headers.get("User-Agent"))
        path = urlsplit(self.path).path
        if path not in ("/window-a", "/window-b"):
            self.send_error(404)
            return
        title = "U03 Window A" if path == "/window-a" else "U03 Window B"
        body = f"""<!doctype html><meta charset=utf-8><title>{title}</title>
            <script>window.u03FirstAuthor = {{ userAgent: navigator.userAgent, platform: navigator.platform }};</script>""".encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *_):
        pass


def wait_until(description, condition):
    deadline = __import__("time").monotonic() + TIMEOUT
    while __import__("time").monotonic() < deadline:
        value = condition()
        if value:
            return value
        __import__("time").sleep(0.05)
    raise AssertionError(f"Timed out waiting for {description}")


def read_identity_window_id(browser, tab):
    restore["watch_frame_target_for_tab"](browser, tab_for_context(browser, tab))
    stats = restore["collect_stats"](browser, include_stack_summaries=True)
    summaries = stats.get("stackSummaries")
    assert summaries, f"Dashboard did not report its native logical window: {stats}"
    window_ids = {int(summary["windowId"]) for summary in summaries}
    assert len(window_ids) == 1, f"One dashboard document reported multiple logical windows: {window_ids}"
    return window_ids.pop()


def serialized_identity_profile(profile_id, label, wire_user_agent, platform):
    return {
        "id": profile_id,
        "label": label,
        "group": "U03 fixture",
        "mode": "replace",
        "userAgent": wire_user_agent,
        "navigator": {"platform": platform},
    }


def write_identity_configuration(profile_path, first_window, second_window):
    first_profile_id = "u03-window-a"
    second_profile_id = "u03-window-b"
    configuration = {
        "version": 1,
        "revision": 1,
        "profiles": [
            serialized_identity_profile(first_profile_id, "U03 Window A", "U03-Wire-A", "U03 platform A"),
            serialized_identity_profile(second_profile_id, "U03 Window B", "U03-Wire-B", "U03 platform B"),
        ],
        "defaultProfileId": first_profile_id,
        "googleSiteRulesOverrideContext": False,
        "windowOverrides": [
            {"contextId": first_window, "action": "profile", "profileId": first_profile_id},
            {"contextId": second_window, "action": "profile", "profileId": second_profile_id},
        ],
        "tabOverrides": [],
        "siteRules": [],
    }
    (profile_path / "config" / "Identity.json").write_text(json.dumps(configuration))


def list_tabs(client):
    return restore["list_devtools_tabs"](client)


def tab_for_context(client, tab):
    browsing_context_id = tab["browsingContextID"]
    current = next((candidate for candidate in list_tabs(client) if candidate.get("browsingContextID") == browsing_context_id), None)
    assert current is not None, f"Browsing context disappeared from this DevTools connection: {browsing_context_id}"
    return current


def read_page_first_author_snapshot(devtools_port, tab):
    client = devtools_helpers["DevToolsClient"](devtools_port)
    try:
        restore["watch_frame_target_for_tab"](client, tab_for_context(client, tab))
        value = client.evaluate("JSON.stringify(window.u03FirstAuthor ?? null)")
        if isinstance(value, str):
            return json.loads(value)
        return value
    finally:
        client.close()

def run_test(browser_binary, seed_binary):
    server = IdentityWindowServer()
    threading.Thread(target=server.serve_forever, daemon=True).start()
    try:
        with tempfile.TemporaryDirectory(prefix="ladybird-u03-window-identity-") as temporary_directory:
            profile_path = Path(temporary_directory) / "profile"
            restore["prepare_profile"](profile_path, seed_binary, 4, f"http://127.0.0.1:{server.server_port}/tabs/", "multi")
            snapshots = restore["read_session_snapshots"](profile_path)
            assert len(snapshots) == 2, snapshots
            root_names_by_window = {}
            for snapshot in snapshots:
                roots = {stack["id"]: stack["name"] for stack in snapshot["stacks"] if stack.get("parent") is None}
                first_root_name = next(iter(roots.values()))
                root_names_by_window[int(snapshot["window"])] = first_root_name
            first_window = next(window for window, name in root_names_by_window.items() if name == "First window root")
            second_window = next(window for window, name in root_names_by_window.items() if name == "Second window root")
            write_identity_configuration(profile_path, first_window, second_window)

            environment = os.environ.copy()
            environment["QT_QPA_PLATFORM"] = "offscreen"
            process, client, devtools_port, _ = restore["start_browser"](browser_binary, profile_path, environment)
            try:
                tabs = wait_until(
                    "two restored about:newtab documents",
                    lambda: (
                        current
                        if len(current := list_tabs(client)) == 2 and all(tab.get("url") == "about:newtab" for tab in current)
                        else None
                    ),
                )
                view_to_window = {}
                for index, tab in enumerate(tabs):
                    if index:
                        client.close()
                        client = devtools_helpers["DevToolsClient"](devtools_port)
                        tabs = list_tabs(client)
                        tab = tabs[index]
                    window_id = read_identity_window_id(client, tab)
                    view_to_window[tab["browsingContextID"]] = window_id
                client.close()
                client = None
                assert set(view_to_window.values()) == {first_window, second_window}, view_to_window

                for tab in tabs:
                    window_id = view_to_window[tab["browsingContextID"]]
                    route, expected_wire, expected_platform = (
                        ("/window-a", "U03-Wire-A", "U03 platform A")
                        if window_id == first_window
                        else ("/window-b", "U03-Wire-B", "U03 platform B")
                    )
                    command_client = devtools_helpers["DevToolsClient"](devtools_port)
                    try:
                        restore["watch_frame_target_for_tab"](command_client, tab_for_context(command_client, tab))
                        command_client.evaluate(f"location.href = {json.dumps(f'http://127.0.0.1:{server.server_port}{route}')}")
                    finally:
                        command_client.close()
                    wait_until(f"{route} request", lambda route=route: any(item["path"].split("?", 1)[0] == route for item in server.request_snapshot()))
                    loaded_tab = wait_until(
                        f"committed {route} DevTools target",
                        lambda route=route, tab=tab: (
                            current
                            if (current := next((candidate for candidate in list_tabs_with_new_client(devtools_port) if candidate.get("browsingContextID") == tab["browsingContextID"] and route in candidate.get("url", "")), None))
                            else None
                        ),
                    )
                    snapshot = read_page_first_author_snapshot(devtools_port, loaded_tab)
                    assert snapshot == {"userAgent": expected_wire, "platform": expected_platform}, (route, snapshot)
                    matching_requests = [item for item in server.request_snapshot() if item["path"].split("?", 1)[0] == route]
                    assert matching_requests and matching_requests[-1]["userAgent"] == expected_wire, matching_requests

                hits = server.request_snapshot()
                assert not any(urlsplit(hit["path"]).path.startswith("/tabs/") for hit in hits), f"Dormant session tabs loaded unexpectedly: {hits}"
            finally:
                if client is not None:
                    client.close()
                devtools_helpers["stop"](process)

            # The session store must retain the same logical window IDs and active URLs after clean shutdown.
            stopped_snapshots = restore["read_session_snapshots"](profile_path)
            assert {int(snapshot["window"]) for snapshot in stopped_snapshots} == {first_window, second_window}, stopped_snapshots
            route_by_window = {}
            for snapshot in stopped_snapshots:
                active_tab_id = snapshot.get("active")
                active_tab = next((tab for tab in snapshot["tabs"] if tab["id"] == active_tab_id), None)
                assert active_tab is not None, f"Persisted snapshot has no active tab: {snapshot}"
                route = urlsplit(active_tab["url"]).path
                assert route in ("/window-a", "/window-b"), (snapshot["window"], active_tab["url"])
                route_by_window[int(snapshot["window"])] = route
            assert set(route_by_window.values()) == {"/window-a", "/window-b"}, route_by_window

            restart_request_start = len(server.request_snapshot())
            process, client, devtools_port, _ = restore["start_browser"](browser_binary, profile_path, environment)
            try:
                tabs = wait_until(
                    "restored window-scoped loopback documents after restart",
                    lambda: (
                        current
                        if len(current := list_tabs(client)) == 2
                        and sum("/window-a" in tab.get("url", "") for tab in current) == 1
                        and sum("/window-b" in tab.get("url", "") for tab in current) == 1
                        else None
                    ),
                )
                client.close()
                client = None
                for tab in tabs:
                    route = "/window-a" if "/window-a" in tab["url"] else "/window-b"
                    window_id = next(window for window, saved_route in route_by_window.items() if saved_route == route)
                    route, expected_wire, expected_platform = (
                        ("/window-a", "U03-Wire-A", "U03 platform A")
                        if window_id == first_window
                        else ("/window-b", "U03-Wire-B", "U03 platform B")
                    )
                    assert route in tab["url"], (window_id, route, tab["url"])
                    snapshot = read_page_first_author_snapshot(devtools_port, tab)
                    assert snapshot == {"userAgent": expected_wire, "platform": expected_platform}, (route, snapshot)
                restarted_requests = server.request_snapshot()[restart_request_start:]
                for route, expected_wire, _ in (
                    ("/window-a", "U03-Wire-A", "U03 platform A"),
                    ("/window-b", "U03-Wire-B", "U03 platform B"),
                ):
                    matching = [item for item in restarted_requests if urlsplit(item["path"]).path == route]
                    assert matching and matching[-1]["userAgent"] == expected_wire, (route, restarted_requests)
                assert not any(urlsplit(hit["path"]).path.startswith("/tabs/") for hit in server.request_snapshot()), f"Dormant session tabs loaded during final run: {server.request_snapshot()}"
                print("PASS: normal Qt windowOverrides follow each restored native window ID across initial navigation and restart; no dormant tabs loaded")
            finally:
                if client is not None:
                    client.close()
                devtools_helpers["stop"](process)
    finally:
        server.shutdown()
        server.server_close()


def list_tabs_with_new_client(devtools_port):
    client = devtools_helpers["DevToolsClient"](devtools_port)
    try:
        return list_tabs(client)
    finally:
        client.close()


if __name__ == "__main__":
    import sys

    if len(sys.argv) != 3:
        raise SystemExit(f"Usage: {Path(sys.argv[0]).name} LADYBIRD_BINARY SEED_QT_TAB_SESSION_BINARY")
    run_test(sys.argv[1], sys.argv[2])
