#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

"""A validator crash during local import must leave the last-good list intact.

This test runs an isolated WebDriver tree and opts into a dedicated validator
test hook. The Browser runs in test mode with its own temporary profile, not a
caller-selected persistent profile. The test asserts its current WebContent
renderer is the only WebContent child (and therefore the actual candidate
validator), waits until that renderer holds the validation reply, then kills
only that child. No system or user browser process is enumerated or targeted.
"""

import argparse
import http.server
import json
import os
import runpy
import shlex
import signal
import subprocess
import tempfile
import threading
import time

from pathlib import Path

webdriver_helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-delete-session.py")))

hits = []


class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        hits.append(self.path)
        if self.path == "/page":
            body = b"<!doctype html><img id=probe src='/ads/last-good.png'>"
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        if self.path.startswith("/ads/last-good.png"):
            image = b"\x89PNG\r\n\x1a\n"
            self.send_response(200)
            self.send_header("Content-Type", "image/png")
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(image)))
            self.end_headers()
            self.wfile.write(image)
            return
        self.send_error(404)

    def log_message(self, *_args):
        pass


def descendants_named(root_pid, process_name):
    rows = subprocess.check_output(["ps", "-axo", "pid=,ppid=,command="], text=True).splitlines()
    children = {}
    for row in rows:
        fields = row.strip().split(None, 2)
        if len(fields) < 2:
            continue
        pid, parent = fields[:2]
        command = fields[2] if len(fields) == 3 else ""
        children.setdefault(int(parent), []).append((int(pid), command))

    pending = [root_pid]
    found = []
    while pending:
        for pid, command in children.get(pending.pop(), []):
            pending.append(pid)
            arguments = shlex.split(command)
            if arguments and Path(arguments[0]).name == process_name:
                found.append(pid)
    return found


def run_test(webdriver_binary):
    with tempfile.TemporaryDirectory(prefix="ladybird-blocker-validator-loss-") as temporary:
        profile = Path(temporary)

        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        webdriver_port = webdriver_helpers["unused_port"]()
        webdriver = subprocess.Popen(
            [webdriver_binary, "--headless", "-l", "127.0.0.1", "-p", str(webdriver_port), "--profiles-directory", temporary]
        )
        session = None
        try:
            webdriver_helpers["wait_for_port"](webdriver_port)
            status, payload, body = webdriver_helpers["request"](
                webdriver_port,
                "POST",
                "/session",
                {"capabilities": {"alwaysMatch": {
                    "ladybird:headless": True,
                    "ladybird:enableTestHooks": True,
                    "ladybird:enableContentBlockerValidatorTestHook": True,
                }}},
            )
            assert status == 200, body
            session = payload["value"]["sessionId"]

            def command(method, path, data=None):
                status, result, body = webdriver_helpers["request"](
                    webdriver_port, method, f"/session/{session}{path}", data
                )
                assert status == 200, f"{method} {path} failed: {body}"
                return result.get("value")

            def url(value):
                command("POST", "/url", {"url": value})

            def execute(script, args=None):
                return command("POST", "/execute/sync", {"script": script, "args": args or []})

            def settings():
                return command(
                    "POST",
                    "/execute/async",
                    {
                        "script": """
                            const done = arguments[0];
                            const receive = event => {
                                if (event.detail.name !== 'loadSettings' || !Object.hasOwn(event.detail.data, 'contentBlockerLists')) return;
                                document.removeEventListener('WebUIMessage', receive);
                                done(event.detail.data);
                            };
                            document.addEventListener('WebUIMessage', receive);
                            ladybird.sendMessage('loadCurrentSettings');
                        """,
                        "args": [],
                    },
                )

            def import_and_wait(name, contents):
                return command(
                    "POST",
                    "/execute/async",
                    {
                        "script": """
                            const [name, contents, done] = arguments;
                            const receive = event => {
                                if (event.detail.name !== 'contentBlockerResult' || event.detail.data.operation !== 'import') return;
                                document.removeEventListener('WebUIMessage', receive);
                                done(event.detail.data.message);
                            };
                            document.addEventListener('WebUIMessage', receive);
                            ladybird.sendMessage('importLocalContentBlockerList', { name, contents });
                        """,
                        "args": [name, contents],
                    },
                )

            def wait_for_candidate_validation():
                return command(
                    "POST",
                    "/execute/async",
                    {
                        "script": """
                            const done = arguments[0];
                            let settled = false;
                            const finish = value => {
                                if (settled) return;
                                settled = true;
                                clearTimeout(deadline);
                                clearTimeout(poll);
                                document.removeEventListener('WebUIMessage', receive);
                                done(value);
                            };
                            const receive = event => {
                                if (event.detail.name !== 'loadSettings'
                                    || !Object.hasOwn(event.detail.data, 'contentBlockerListUpdateInProgress')) return;
                                if (event.detail.data.contentBlockerListUpdateInProgress) {
                                    finish(true);
                                    return;
                                }
                                poll = setTimeout(() => ladybird.sendMessage('loadCurrentSettings'), 20);
                            };
                            document.addEventListener('WebUIMessage', receive);
                            let poll = setTimeout(() => ladybird.sendMessage('loadCurrentSettings'), 20);
                            const deadline = setTimeout(() => finish(false), 10000);
                            ladybird.sendMessage('loadCurrentSettings');
                        """,
                        "args": [],
                    },
                )

            url("about:blocking")
            state = settings()
            assert isinstance(state.get("contentBlockerLists"), list), state
            validator_children = descendants_named(webdriver.pid, "WebContent")
            assert len(validator_children) == 1, f"Cannot identify exact validator safely: {validator_children}"
            validator_pid = validator_children[0]

            baseline_contents = "||127.0.0.1/ads/last-good.png$image\n"
            baseline_result = import_and_wait("last-good.txt", baseline_contents)
            assert "last-good.txt imported." in baseline_result, baseline_result
            state = settings()
            baseline = next(item for item in state["contentBlockerLists"] if item["name"] == "last-good.txt")
            assert state["contentBlockerListUpdateInProgress"] is False, state

            # This WebDriver-only command requires the separate test endpoint;
            # ordinary page JavaScript and production browsing sessions cannot
            # hold or inspect validator acknowledgements.
            command("POST", "/ladybird/hold-content-blocker-validation-for-testing", {})
            execute(
                "ladybird.sendMessage('importLocalContentBlockerList', { name: 'validator-loss.txt', contents: '||127.0.0.1/ads/should-not-commit.png$image\\n' }); return true;"
            )
            assert wait_for_candidate_validation() is True, "Local import never entered candidate validation"
            deadline = time.monotonic() + 5
            while not command("POST", "/ladybird/content-blocker-validation-was-held-for-testing", {}):
                if time.monotonic() >= deadline:
                    raise AssertionError("The selected validator did not receive and hold the candidate")
                time.sleep(0.01)
            assert validator_pid in descendants_named(webdriver.pid, "WebContent"), "Validator exited before the test targeted it"
            os.kill(validator_pid, signal.SIGKILL)

            deadline = time.monotonic() + 10
            while validator_pid in descendants_named(webdriver.pid, "WebContent"):
                if time.monotonic() >= deadline:
                    raise AssertionError("The isolated validator child did not exit")
                time.sleep(0.05)

            # The crash screen is not a settings surface. Open a fresh page after
            # the dead client has been removed, then inspect persisted state.
            settings_handle = command("POST", "/window/new", {"type": "tab"})["handle"]
            command("POST", "/window", {"handle": settings_handle})
            url("about:blocking")
            state = settings()
            assert any(item["identifier"] == baseline["identifier"] for item in state["contentBlockerLists"]), state
            assert state["contentBlockerListUpdateInProgress"] is False, state
            assert not any(item["name"] == "validator-loss.txt" for item in state["contentBlockerLists"]), state

            handle = command("POST", "/window/new", {"type": "tab"})["handle"]
            command("POST", "/window", {"handle": handle})
            url(f"http://127.0.0.1:{server.server_port}/page")
            before = hits.count("/ads/last-good.png")
            result = command(
                "POST",
                "/execute/async",
                {
                    "script": """
                        const done = arguments[0];
                        const image = document.getElementById('probe');
                        const started = Date.now();
                        const poll = () => {
                            if (image.complete) return done({ complete: true, width: image.naturalWidth });
                            if (Date.now() - started > 5000) return done({ timeout: true });
                            setTimeout(poll, 25);
                        };
                        poll();
                    """,
                    "args": [],
                },
            )
            assert result == {"complete": True, "width": 0}, result
            assert hits.count("/ads/last-good.png") == before, hits

            webdriver_helpers["request"](webdriver_port, "DELETE", f"/session/{session}")
            session = None
        finally:
            server.shutdown()
            server.server_close()
            webdriver.terminate()
            try:
                webdriver.wait(timeout=5)
            except subprocess.TimeoutExpired:
                webdriver.kill()
                webdriver.wait()


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("webdriver_binary")
    run_test(parser.parse_args().webdriver_binary)
