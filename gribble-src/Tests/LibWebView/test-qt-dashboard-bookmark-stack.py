#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

import argparse
import json
import os
import runpy
import tempfile
import threading
from pathlib import Path

restore = runpy.run_path(str(Path(__file__).with_name("test-qt-tab-session-restore.py")), run_name="qt_dashboard_bookmark_stack_helpers")
BackgroundRequestServer = restore["BackgroundRequestServer"]
DevToolsClient = restore["DevToolsClient"]
prepare_profile = restore["prepare_profile"]
start_browser = restore["start_browser"]
stop = restore["devtools_helpers"]["stop"]
wait_until = restore["wait_until"]
list_devtools_tabs = restore["list_devtools_tabs"]
watch_frame_target_for_tab = restore["watch_frame_target_for_tab"]
collect_stats = restore["collect_stats"]
read_session_snapshots = restore["read_session_snapshots"]

FOLDER_ID = "dashboard-stack-fixture-folder"
NESTED_FOLDER_ID = "dashboard-stack-fixture-nested"
BOOKMARK_ID = "dashboard-stack-fixture-not-a-folder"
LEAF_COUNT = 420


class BookmarkStackRequestHandler(restore["BackgroundRequestHandler"]):
    def do_GET(self):
        self.server.record_background_request(self.path)
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(b"<!doctype html><link rel=icon href=\"data:image/svg+xml,%3Csvg xmlns='http://www.w3.org/2000/svg'/%3E\"><title>Bookmark stack leaf</title>")


class BookmarkStackRequestServer(BackgroundRequestServer):
    def __init__(self):
        super().__init__()
        self.RequestHandlerClass = BookmarkStackRequestHandler


def install_bookmarks(profile, server_port):
    children = [
        {
            "id": f"dashboard-stack-bookmark-{index}",
            "type": "bookmark",
            "title": f"Lazy leaf {index}",
            "url": f"http://127.0.0.1:{server_port}/folder-leaf/{index}",
        }
        for index in range(LEAF_COUNT)
    ]
    bookmark_data = {
        "version": 1,
        "items": [
            {"id": BOOKMARK_ID, "type": "bookmark", "title": "Not a folder", "url": "https://example.invalid/"},
            {
                "id": FOLDER_ID,
                "type": "folder",
                "title": "Dashboard stack fixture",
                "children": [
                    {
                        "id": NESTED_FOLDER_ID,
                        "type": "folder",
                        "title": "Nested lazy leaves",
                        "children": children,
                    }
                ],
            },
        ],
    }
    (profile / "config" / "Bookmarks.json").write_text(json.dumps(bookmark_data))


def install_result_listener(client):
    client.evaluate("""
        (() => {
            window.__bookmarkFolderResults ??= [];
            if (!window.__bookmarkFolderResultListener) {
                window.__bookmarkFolderResultListener = true;
                document.addEventListener('WebUIMessage', event => {
                    if (event.detail?.name === 'dashboardBookmarkStackResult')
                        window.__bookmarkFolderResults.push(event.detail.data);
                });
            }
            return true;
        })()
    """)


def wait_for_folder_result(client, request_id, previous_count):
    return wait_until(
        f"bookmark folder result {request_id}",
        lambda: client.evaluate(f"""
            (() => {{
                const messages = window.__bookmarkFolderResults || [];
                if (messages.length <= {previous_count}) return null;
                return JSON.stringify(messages.slice({previous_count}).find(message => message.requestId === {request_id}) || null);
            }})()
        """),
    )


def select_folder(client, wait_until_enabled=True):
    client.evaluate(f"""
        (() => {{
            const select = document.querySelector('#favorites-folder');
            select.value = {json.dumps(FOLDER_ID)};
            select.dispatchEvent(new Event('change', {{ bubbles: true }}));
        }})()
    """)
    if wait_until_enabled:
        wait_until(
            "the selected named folder actions to be enabled",
            lambda: client.evaluate("!document.querySelector('#open-favorites-folder-stack').disabled && !document.querySelector('#open-favorites-folder-background').disabled"),
        )


def reload_dashboard(client, devtools_port, target):
    client.evaluate("location.reload()")
    client.close()
    client = DevToolsClient(devtools_port)
    matching = wait_until(
        "the reloaded dashboard target",
        lambda: next((tab for tab in list_devtools_tabs(client) if tab.get("browsingContextID") == target and tab.get("url") == "about:newtab"), None),
    )
    watch_frame_target_for_tab(client, matching)
    wait_until(
        "reloaded settings and folder actions",
        lambda: client.evaluate(
            f"document.readyState === 'complete' && document.querySelector('#favorites-folder')?.value === {json.dumps(FOLDER_ID)} && !document.querySelector('#open-favorites-folder-stack').disabled && !document.querySelector('#open-favorites-folder-background').disabled"
        ),
    )
    return client


def current_result_count(client):
    result = client.evaluate("(window.__bookmarkFolderResults || []).length")
    if isinstance(result, str):
        return int(result)
    return result


def click_folder_action(client, button_id, mode, expected_request_id, wait_for_result=True):
    install_result_listener(client)
    before = current_result_count(client)
    state = json.loads(client.evaluate(f"""
        JSON.stringify((() => {{
            const button = document.querySelector('#{button_id}');
            if (!button || button.disabled) return {{ clicked: false }};
            button.click();
            return {{
                clicked: true,
                foregroundDisabled: document.querySelector('#open-favorites-folder-stack').disabled,
                backgroundDisabled: document.querySelector('#open-favorites-folder-background').disabled,
                status: document.querySelector('#favorite-folder-action-status').textContent,
            }};
        }})())
    """))
    assert state["clicked"], f"{mode}: folder action was unavailable: {state}"
    assert state["foregroundDisabled"] and state["backgroundDisabled"], f"{mode}: both actions were not disabled while pending: {state}"
    assert "…" in state["status"], f"{mode}: pending state was not announced: {state}"
    if not wait_for_result:
        return before
    result_json = wait_for_folder_result(client, expected_request_id, before)
    assert isinstance(result_json, str), f"{mode}: no correlated result arrived: {result_json!r}"
    result = json.loads(result_json)
    assert result["requestId"] == expected_request_id and result["success"], f"{mode}: folder action failed: {result}"
    wait_until(
        f"{mode} completion status",
        lambda: client.evaluate("document.querySelector('#favorite-folder-action-status')?.textContent === 'Bookmark folder opened as a stack.'"),
    )
    return before


def request_result(client, payload, expected_request_id, before_count):
    client.evaluate(f"ladybird.sendMessage('openDashboardBookmarkFolderAsStack', {json.dumps(payload)});")
    raw = wait_until(
        f"rejected request result {expected_request_id}",
        lambda: client.evaluate(f"""
            (() => {{
                const messages = window.__bookmarkFolderResults || [];
                if (messages.length <= {before_count}) return null;
                return JSON.stringify(messages.slice({before_count}).find(message => message.requestId === {expected_request_id}) || null);
            }})()
        """),
    )
    assert isinstance(raw, str), f"No result for rejected request {expected_request_id}: {raw!r}"
    return json.loads(raw)


def stats_for_window(client, target):
    tabs = list_devtools_tabs(client)
    matching = next((tab for tab in tabs if tab["browsingContextID"] == target), None)
    assert matching is not None, f"dashboard target disappeared: {target}; tabs={tabs}"
    watch_frame_target_for_tab(client, matching)
    return collect_stats(client, include_stack_summaries=True)


def snapshot_for_window(profile, window_id):
    snapshots = read_session_snapshots(profile)
    return next((snapshot for snapshot in snapshots if int(snapshot["window"]) == int(window_id)), None)


def wait_for_imported_snapshot(profile, window_id):
    snapshot = wait_until(
        f"bookmark stack snapshot in window {window_id}",
        lambda: (
            current
            if (current := snapshot_for_window(profile, window_id))
            and any(stack.get("name") == "Dashboard stack fixture" for stack in current.get("stacks", []))
            else None
        ),
    )
    return snapshot


def wait_for_foreground_snapshot(profile, window_id, leaf_url):
    def committed_foreground_state():
        snapshot = snapshot_for_window(profile, window_id)
        if not snapshot:
            return None
        leaf = next((tab for tab in snapshot.get("tabs", []) if tab.get("url") == leaf_url), None)
        if not leaf or leaf.get("lifecycle") != "live":
            return None
        if snapshot.get("active") != leaf.get("id") or snapshot.get("selected") != leaf.get("id"):
            return None
        return snapshot

    return wait_until(
        f"persisted foreground selection and live leaf in window {window_id}",
        committed_foreground_state,
    )


def verify_imported_folder_topology(snapshot, server_port):
    stacks = snapshot["stacks"]
    roots = [stack for stack in stacks if stack.get("name") == "Dashboard stack fixture"]
    nested = [stack for stack in stacks if stack.get("name") == "Nested lazy leaves"]
    assert len(roots) == 1 and len(nested) == 1, (roots, nested)
    root = roots[0]
    nested_stack = nested[0]
    assert nested_stack.get("parent") == root["id"], nested_stack
    assert root["children"] == [{"type": "stack", "id": nested_stack["id"]}], root
    children = nested_stack["children"]
    assert len(children) == LEAF_COUNT and all(child.get("type") == "tab" for child in children), nested_stack
    tabs_by_id = {tab["id"]: tab for tab in snapshot["tabs"]}
    ordered_tabs = [tabs_by_id[child["id"]] for child in children]
    expected_urls = [f"http://127.0.0.1:{server_port}/folder-leaf/{index}" for index in range(LEAF_COUNT)]
    assert [tab["url"] for tab in ordered_tabs] == expected_urls, (ordered_tabs[:3], ordered_tabs[-3:])
    assert all(tab.get("parent") == nested_stack["id"] for tab in ordered_tabs), ordered_tabs[:5]
    return root, nested_stack, ordered_tabs, expected_urls


def run_test(browser_binary, seed_binary):
    server = BookmarkStackRequestServer()
    threading.Thread(target=server.serve_forever, daemon=True).start()
    try:
        with tempfile.TemporaryDirectory(prefix="ladybird-dashboard-bookmark-stack-") as temporary_directory:
            profile = Path(temporary_directory) / "profile"
            url_prefix = f"http://127.0.0.1:{server.server_port}/dormant/"
            prepare_profile(profile, seed_binary, 2, url_prefix, "multi")
            install_bookmarks(profile, server.server_port)

            environment = os.environ.copy()
            environment["QT_QPA_PLATFORM"] = "offscreen"
            process, client, devtools_port, _ = start_browser(browser_binary, profile, environment)
            try:
                tabs = wait_until(
                    "two restored dashboard windows",
                    lambda: (
                        current
                        if len(current := list_devtools_tabs(client)) == 2 and all(tab.get("url") == "about:newtab" for tab in current)
                        else None
                    ),
                )
                candidates = {}
                seeded_window_titles = {
                    frozenset({"First window root", "First window nested"}): "first",
                    frozenset({"Second window root", "Second window nested"}): "second",
                }
                # DevTools tab order is unspecified. Re-list on this connection, inspect each
                # current dashboard's native stack summaries, and associate its stable target
                # with the seeded window identity rather than treating tabs[0]/tabs[1] as roots.
                for candidate in list_devtools_tabs(client):
                    target = candidate["browsingContextID"]
                    stats = stats_for_window(client, target)
                    titles = frozenset(summary["title"] for summary in stats["stackSummaries"])
                    seeded_identity = seeded_window_titles.get(titles)
                    assert seeded_identity is not None, f"unexpected seeded dashboard summary: target={target}, stats={stats}"
                    window_ids = {summary["windowId"] for summary in stats["stackSummaries"]}
                    assert len(window_ids) == 1, f"one dashboard's seeded stacks disagree on window identity: {stats}"
                    assert seeded_identity not in candidates, f"duplicate dashboard for seeded window {seeded_identity}: {target}"
                    candidates[seeded_identity] = (target, stats)
                assert set(candidates) == {"first", "second"}, f"could not associate both seeded windows: {candidates}"
                first_target, first_before = candidates["first"]
                second_target, second_before = candidates["second"]
                assert first_before["stackSummariesAvailable"] and second_before["stackSummariesAvailable"], (first_before, second_before)
                first_window_id = first_before["stackSummaries"][0]["windowId"]
                second_window_id = second_before["stackSummaries"][0]["windowId"]
                assert first_window_id != second_window_id, (first_window_id, second_window_id)
                assert not server.request_snapshot(), f"restored dormant pages loaded before folder action: {server.request_snapshot()}"
                initial_snapshots = read_session_snapshots(profile)
                initial_by_window = {str(snapshot["window"]): snapshot for snapshot in initial_snapshots}
                initial_first_snapshot = initial_by_window[first_window_id]
                initial_second_snapshot = initial_by_window[second_window_id]
                assert len(initial_snapshots) == 2, initial_snapshots

                client.close()
                client = DevToolsClient(devtools_port)
                first_before = stats_for_window(client, first_target)

                # Root favorites has no selected folder; named-folder actions stay disabled until an actual named folder is selected.
                root_state = json.loads(client.evaluate("""
                    JSON.stringify({
                        hidden: document.querySelector('#favorite-folder-actions').hidden,
                        foreground: document.querySelector('#open-favorites-folder-stack').disabled,
                        background: document.querySelector('#open-favorites-folder-background').disabled,
                        folderOption: Boolean(document.querySelector('#favorites-folder option[value=\"dashboard-stack-fixture-folder\"]')),
                    })
                """))
                assert not root_state["hidden"] and root_state["foreground"] and root_state["background"] and root_state["folderOption"], root_state

                select_folder(client)
                # The visible dashboard remains the caller; the common importer adds a dormant nested stack, with no page request.
                click_folder_action(client, "open-favorites-folder-background", "background", 1)
                wait_until(
                    "the first dashboard's folder selection save acknowledgement",
                    lambda: client.evaluate("document.querySelector('#dashboard-status')?.textContent === 'Saved'"),
                )
                first_after_background = collect_stats(client, include_stack_summaries=True)
                assert first_after_background["logicalTabCount"] == first_before["logicalTabCount"] + LEAF_COUNT, first_after_background
                assert first_after_background["dormantTabCount"] == first_before["dormantTabCount"] + LEAF_COUNT, first_after_background
                assert first_after_background["liveTabCount"] == first_before["liveTabCount"], first_after_background
                assert first_after_background["materializedHostCount"] == first_before["materializedHostCount"], first_after_background
                assert first_after_background["pendingHostCount"] == first_before["pendingHostCount"], first_after_background
                imported_first = [summary for summary in first_after_background["stackSummaries"] if summary["title"] == "Dashboard stack fixture"]
                assert len(imported_first) == 1 and imported_first[0]["windowId"] == first_window_id, imported_first
                assert not any(summary["title"] == "Dashboard stack fixture" for summary in second_before["stackSummaries"]), second_before
                assert server.request_snapshot() == [], f"background folder import woke pages: {server.request_snapshot()}"
                first_background_snapshot = wait_for_imported_snapshot(profile, first_window_id)
                background_root, background_nested, background_leaves, _ = verify_imported_folder_topology(first_background_snapshot, server.server_port)
                assert len(first_background_snapshot["tabs"]) == len(initial_first_snapshot["tabs"]) + LEAF_COUNT, first_background_snapshot
                assert len(first_background_snapshot["stacks"]) == len(initial_first_snapshot["stacks"]) + 2, first_background_snapshot
                assert first_background_snapshot.get("active") == initial_first_snapshot.get("active"), first_background_snapshot
                assert first_background_snapshot.get("selected") == initial_first_snapshot.get("selected"), first_background_snapshot
                assert all(tab.get("lifecycle") == "dormant" for tab in background_leaves), background_leaves[:5]

                # A replay of a committed ID is rejected and leaves the imported topology and network untouched.
                before_replay_count = current_result_count(client)
                replay = request_result(client, {"requestId": 1, "folderId": FOLDER_ID, "mode": "background"}, 1, before_replay_count)
                assert not replay["success"], f"a repeated folder-action ID was accepted: {replay}"
                after_replay = collect_stats(client, include_stack_summaries=True)
                assert after_replay["logicalTabCount"] == first_after_background["logicalTabCount"], (after_replay, first_after_background)
                assert after_replay["materializedHostCount"] == first_after_background["materializedHostCount"], after_replay
                assert server.request_snapshot() == [], f"replayed folder action woke pages: {server.request_snapshot()}"

                # Invalid requests cannot change either window's model or load any leaf.
                invalid_requests = [
                    {"requestId": 100, "folderId": "missing-folder", "mode": "background"},
                    {"requestId": 101, "folderId": BOOKMARK_ID, "mode": "background"},
                    {"requestId": 102, "folderId": FOLDER_ID, "mode": "foreground", "windowId": second_window_id},
                    {"requestId": 103, "folderId": FOLDER_ID, "mode": "sideways"},
                    {"requestId": 104, "folderId": 42, "mode": "background"},
                    {"requestId": 9007199254740992, "folderId": FOLDER_ID, "mode": "background"},
                    {"requestId": "105", "folderId": FOLDER_ID, "mode": "background"},
                ]
                for payload in invalid_requests:
                    before_count = current_result_count(client)
                    rejected_request_id = 0 if isinstance(payload["requestId"], str) else payload["requestId"]
                    rejected = request_result(client, payload, rejected_request_id, before_count)
                    assert not rejected["success"], f"invalid folder action was accepted: {payload}: {rejected}"
                after_invalid = collect_stats(client, include_stack_summaries=True)
                assert after_invalid["logicalTabCount"] == first_after_background["logicalTabCount"], (after_invalid, first_after_background)
                assert after_invalid["materializedHostCount"] == first_after_background["materializedHostCount"], after_invalid
                assert server.request_snapshot() == [], f"invalid folder actions loaded pages: {server.request_snapshot()}"

                # Reconnect to the second actual dashboard and invoke the foreground action there. The callback must
                # import into that tab's own window, not whichever BrowserWindow is globally active.
                client.close()
                client = DevToolsClient(devtools_port)
                second_stats_before = stats_for_window(client, second_target)
                # This page still has its original store revision. Its attempt to save the
                # selected folder must surface the CAS conflict and disable both actions.
                select_folder(client, wait_until_enabled=False)
                wait_until(
                    "stale dashboard conflict to disable folder actions",
                    lambda: client.evaluate(
                        "document.querySelector('#dashboard-status')?.textContent.includes('changed in another tab') === true && document.querySelector('#open-favorites-folder-stack').disabled && document.querySelector('#open-favorites-folder-background').disabled"
                    ),
                )
                before_conflict_reload = collect_stats(client, include_stack_summaries=True)
                assert before_conflict_reload["logicalTabCount"] == first_after_background["logicalTabCount"], (before_conflict_reload, first_after_background)
                assert server.request_snapshot() == [], f"stale dashboard conflict loaded pages: {server.request_snapshot()}"

                # An explicit page reload discards the stale page draft and reads the committed
                # folder selection/revision; no draft is silently replaced in-place.
                client = reload_dashboard(client, devtools_port, second_target)
                second_stats_before = stats_for_window(client, second_target)
                click_folder_action(client, "open-favorites-folder-stack", "foreground", 1, wait_for_result=False)
                wait_until(
                    "the first foreground bookmark leaf request",
                    lambda: "/folder-leaf/0" in server.request_snapshot(),
                )
                foreground_hits = server.request_snapshot()
                assert foreground_hits == ["/folder-leaf/0"], f"foreground import loaded siblings or dormant tabs: {foreground_hits}"
                second_window_id = second_stats_before["stackSummaries"][0]["windowId"]
                foreground_leaf_url = f"http://127.0.0.1:{server.server_port}/folder-leaf/0"
                second_foreground_snapshot = wait_for_foreground_snapshot(profile, second_window_id, foreground_leaf_url)
                foreground_root, foreground_nested, foreground_leaves, _ = verify_imported_folder_topology(second_foreground_snapshot, server.server_port)
                assert len(second_foreground_snapshot["tabs"]) == len(initial_second_snapshot["tabs"]) + LEAF_COUNT, second_foreground_snapshot
                assert len(second_foreground_snapshot["stacks"]) == len(initial_second_snapshot["stacks"]) + 2, second_foreground_snapshot
                assert first_background_snapshot["window"] != second_foreground_snapshot["window"], (first_background_snapshot, second_foreground_snapshot)
                expected_selected_tab = foreground_leaves[0]
                assert second_foreground_snapshot.get("active") == expected_selected_tab["id"], second_foreground_snapshot
                assert second_foreground_snapshot.get("selected") == expected_selected_tab["id"], second_foreground_snapshot

                # Restart verifies persisted window ownership and that only the selected foreground leaf is restored.
                client.close()
                stop(process)
                process, client, devtools_port, _ = start_browser(browser_binary, profile, environment)
                restored_tabs = wait_until(
                    "the two restored windows after bookmark-stack import",
                    lambda: (
                        current
                        if len(current := list_devtools_tabs(client)) == 2
                        and {tab.get("url") for tab in current} == {"about:newtab", "http://127.0.0.1:%d/folder-leaf/0" % server.server_port}
                        else None
                    ),
                )
                restored_snapshots = read_session_snapshots(profile)
                restored_by_window = {str(snapshot["window"]): snapshot for snapshot in restored_snapshots}
                assert set(restored_by_window) == {first_window_id, second_window_id}, restored_by_window
                assert len(restored_by_window[first_window_id]["tabs"]) == len(initial_first_snapshot["tabs"]) + LEAF_COUNT, restored_by_window[first_window_id]
                assert len(restored_by_window[second_window_id]["tabs"]) == len(initial_second_snapshot["tabs"]) + LEAF_COUNT, restored_by_window[second_window_id]
                assert restored_by_window[first_window_id].get("active") == initial_first_snapshot.get("active"), restored_by_window[first_window_id]
                assert restored_by_window[second_window_id].get("active") == expected_selected_tab["id"], restored_by_window[second_window_id]
                verify_imported_folder_topology(restored_by_window[first_window_id], server.server_port)
                verify_imported_folder_topology(restored_by_window[second_window_id], server.server_port)
                restored_urls = {tab["url"] for tab in restored_tabs}
                assert restored_urls == {"about:newtab", f"http://127.0.0.1:{server.server_port}/folder-leaf/0"}, restored_tabs
                assert server.request_snapshot() == ["/folder-leaf/0", "/folder-leaf/0"], f"restart loaded siblings or extra pages: {server.request_snapshot()}"

                print("PASS: named favorites folders import as exact-window lazy stacks; background added 420 dormant leaves with zero requests, foreground loaded only its first leaf, restart restored only the selected foreground leaf, replay/invalid requests were rejected")
            finally:
                client.close()
                stop(process)
    finally:
        server.shutdown()
        server.server_close()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("ladybird_binary")
    parser.add_argument("seed_qt_tab_session_binary")
    args = parser.parse_args()
    run_test(args.ladybird_binary, args.seed_qt_tab_session_binary)


if __name__ == "__main__":
    main()
