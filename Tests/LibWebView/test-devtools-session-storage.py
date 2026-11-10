#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

import argparse
import http.server
import json
import runpy
import threading
import tempfile
import time

from pathlib import Path

devtools = runpy.run_path(str(Path(__file__).with_name("test-devtools-client-follows-the-tab.py")))
TIMEOUT_SECONDS = devtools["TIMEOUT_SECONDS"]


def consume_storage_resources(packets, cursor, watcher, result):
    end = len(packets)
    for packet in packets[cursor:end]:
        if packet.get("from") != watcher or packet.get("type") != "resources-available-array":
            continue
        for kind, resources in packet["array"]:
            assert kind in {"local-storage", "session-storage"} and kind not in result, (kind, result)
            assert len(resources) == 1 and "actor" in resources[0], resources
            result[kind] = resources[0]["actor"]
    return end


def run_test(ladybird_binary):
    loads = {"/first": 0, "/second": 0}
    loads_lock = threading.Lock()

    class Handler(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            path = self.path.split("?", 1)[0]
            if path not in loads:
                self.send_error(404)
                return
            with loads_lock:
                loads[path] += 1
                load = loads[path]
            body = f"""<!doctype html><meta charset=utf-8><title>{path}</title>
                <script>window.initialLoad = {load}; window.storageSentinel = '{path}';</script>""".encode()
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, format, *args):
            pass

    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    base = f"http://127.0.0.1:{server.server_port}"
    first_url = f"{base}/first"
    second_url = f"{base}/second"

    def wait_for_tabs(client, expected_pages):
        deadline = time.monotonic() + TIMEOUT_SECONDS
        while time.monotonic() < deadline:
            client.send({"to": "root", "type": "listTabs"})
            packet = client.receive_matching(lambda item: item.get("from") == "root" and "tabs" in item)
            tabs = packet["tabs"]
            if all(any(tab.get("url") == url and tab.get("title") == title for tab in tabs)
                   for url, title in expected_pages.items()):
                return tabs
            time.sleep(0.05)
        raise AssertionError(f"Timed out waiting for loaded DevTools pages {expected_pages}")

    def evaluate_json(client, console_actor, body):
        # Console evaluation returns protocol grips for arrays/objects. Serialize explicitly, and
        # target the saved console actor rather than whichever target form arrived most recently.
        script = f"JSON.stringify((() => {{\n{body}\n}})())"
        client.send({"to": console_actor, "type": "evaluateJSAsync", "text": script})
        response = client.receive_matching(
            lambda packet: packet.get("from") == console_actor and "resultID" in packet
        )
        result_id = response["resultID"]
        result = client.receive_matching(
            lambda packet: packet.get("type") == "evaluationResult" and packet.get("resultID") == result_id
        )
        assert not result.get("hasException"), result.get("exceptionMessage")
        value = result.get("result")
        assert isinstance(value, str), result
        return json.loads(value)

    def receive_before(client, predicate, deadline, description):
        remaining = deadline - time.monotonic()
        assert remaining > 0, f"Timed out waiting for {description}"
        previous_timeout = client.socket.gettimeout()
        client.socket.settimeout(remaining)
        try:
            return client.receive_matching(predicate)
        except TimeoutError as error:
            raise AssertionError(f"Timed out waiting for {description}") from error
        finally:
            client.socket.settimeout(previous_timeout)

    def resource_actors(client, watcher, packets):
        cursor = len(packets)
        deadline = time.monotonic() + TIMEOUT_SECONDS
        client.send({"to": watcher, "type": "watchResources", "resourceTypes": ["local-storage", "session-storage"]})
        ack = receive_before(
            client,
            lambda packet: packet.get("from") == watcher and packet.get("type") != "resources-available-array",
            deadline,
            f"watchResources acknowledgement from {watcher}",
        )
        assert "error" not in ack, ack
        result = {}
        wanted = {"local-storage", "session-storage"}
        while set(result) != wanted:
            cursor = consume_storage_resources(packets, cursor, watcher, result)
            if set(result) == wanted:
                break
            receive_before(
                client,
                lambda item: item.get("from") == watcher and item.get("type") == "resources-available-array",
                deadline,
                f"storage resources from {watcher}: {result}",
            )
        assert set(result) == {"local-storage", "session-storage"}, result
        return result

    def actor_command(client, actor, message_type, **data):
        client.send({"to": actor, "type": message_type, **data})
        response = client.receive_matching(
            lambda item: item.get("from") == actor and item.get("type") not in ("storesUpdate", "storesCleared")
        )
        assert "error" not in response, response
        assert response.get("errorString") is None, response
        return response

    with tempfile.TemporaryDirectory(prefix="ladybird-devtools-storage-") as profile:
        process, port, client = devtools["launch"](
            ladybird_binary, Path(profile), first_url, extra_arguments=("--allow-popups",)
        )
        try:
            packets = []
            receive_packet = client.receive

            def receive_and_record():
                packet = receive_packet()
                packets.append(packet)
                return packet

            client.receive = receive_and_record
            devtools["wait_for_page"](client, first_url, "/first")
            client.watch_frame_targets()
            primary_console = client.console

            opened = evaluate_json(client, primary_console,
                f"window.otherTab = window.open({json.dumps(second_url)}, '_blank'); return !!window.otherTab;")
            assert opened is True, "The same-origin second tab did not open"
            tabs = wait_for_tabs(client, {first_url: "/first", second_url: "/second"})
            first_tab = next(tab for tab in tabs if tab["url"] == first_url)
            second_tab = next(tab for tab in tabs if tab["url"] == second_url)

            ready_deadline = time.monotonic() + TIMEOUT_SECONDS
            while True:
                second_document_ready = evaluate_json(client, primary_console,
                    "return window.otherTab && window.otherTab.document.readyState === 'complete';")
                if second_document_ready:
                    break
                assert time.monotonic() < ready_deadline, "Opened same-origin page did not reach readyState complete"
                time.sleep(0.05)

            # Ask each tab's own watcher for storage resources. The sessionStorage actor is tab-bound;
            # localStorage remains origin-shared.
            actors_by_url = {}
            for tab in (first_tab, second_tab):
                tab_actor = tab["actor"]
                client.send({"to": tab_actor, "type": "getWatcher"})
                watcher = client.receive_matching(lambda item, tab_actor=tab_actor: item.get("from") == tab_actor and "actor" in item)["actor"]
                actors = resource_actors(client, watcher, packets)
                actors_by_url[tab["url"]] = actors

            # Seed one empty key and distinct sentinels in both live tab namespaces. The opener keeps
            # references so the primary page can inspect both tabs without causing navigation/reload.
            seeded = evaluate_json(client, primary_console, """
                const other = window.otherTab;
                if (!other || other.document.readyState !== 'complete') return false;
                sessionStorage.setItem('', 'first-empty');
                sessionStorage.setItem('remove-me', 'first-value');
                sessionStorage.setItem('keep', 'first-keep');
                localStorage.setItem('devtools-clear-sibling', 'origin-local');
                other.sessionStorage.setItem('', 'second-empty');
                other.sessionStorage.setItem('keep', 'second-keep');
                return true;
            """)
            assert seeded is True, "Both same-origin tabs were not ready for storage setup"

            host = base
            session_actor = actors_by_url[first_url]["session-storage"]
            local_actor = actors_by_url[first_url]["local-storage"]

            # A missing item is an idempotent no-op and does not reload either document.
            actor_command(client, session_actor, "removeItem", host=host, name="missing-item")
            missing_state = evaluate_json(client, primary_console, "return [sessionStorage.getItem('keep'), window.initialLoad, window.storageSentinel];")
            assert missing_state == ["first-keep", 1, "/first"], missing_state

            # Empty UTF-16 keys are valid Storage keys. Delete only the first tab's entry.
            actor_command(client, session_actor, "removeItem", host=host, name="")
            empty_state = evaluate_json(client, primary_console, "return [sessionStorage.getItem(''), window.otherTab.sessionStorage.getItem(''), sessionStorage.getItem('remove-me')];")
            assert empty_state == [None, "second-empty", "first-value"], empty_state

            # DevTools removeAll affects this tab's sessionStorage namespace, not localStorage or the
            # second same-origin tab's sessionStorage.
            actor_command(client, session_actor, "removeAll", host=host)
            cleared = evaluate_json(client, primary_console, """
                return { firstKeys: [sessionStorage.getItem('keep'), sessionStorage.getItem('remove-me')],
                   secondKeep: window.otherTab.sessionStorage.getItem('keep'),
                   local: localStorage.getItem('devtools-clear-sibling'),
                   firstLoad: window.initialLoad, secondLoad: window.otherTab.initialLoad,
                   firstSentinel: window.storageSentinel, secondSentinel: window.otherTab.storageSentinel };
            """)
            assert cleared == {
                "firstKeys": [None, None],
                "secondKeep": "second-keep",
                "local": "origin-local",
                "firstLoad": 1,
                "secondLoad": 1,
                "firstSentinel": "/first",
                "secondSentinel": "/second",
            }, cleared

            # The live protocol exposes a separate localStorage actor. Exercise an exact item delete and
            # verify it is origin-shared while sessionStorage on the other tab remains intact.
            actor_command(client, local_actor, "removeItem", host=host, name="devtools-clear-sibling")
            local_removed = evaluate_json(client, primary_console, "return [localStorage.getItem('devtools-clear-sibling'), window.otherTab.sessionStorage.getItem('keep'), window.initialLoad, window.otherTab.initialLoad];")
            assert local_removed == [None, "second-keep", 1, 1], local_removed

            storage_events = [packet for packet in packets if packet.get("from") in (session_actor, local_actor)]
            assert any(packet.get("type") == "storesUpdate" for packet in storage_events), storage_events
            assert any(packet.get("type") == "storesCleared" for packet in storage_events), storage_events

            with loads_lock:
                assert loads == {"/first": 1, "/second": 1}, loads
            print("PASS: DevTools StorageActor live delete/clear preserves same-origin tab isolation, localStorage scope, and documents")
        finally:
            client.close()
            devtools["stop"](process)
            server.shutdown()
            server.server_close()


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("ladybird_binary")
    run_test(parser.parse_args().ladybird_binary)
