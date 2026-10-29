#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

import argparse
import http.server
import json
import runpy
import subprocess
import tempfile
import threading
import time
from pathlib import Path

helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-delete-session.py")))


def run_test(webdriver_binary):
    server_hits = []

    class Handler(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            if self.path == "/page":
                body = b"<!doctype html><meta charset=utf-8><title>Request log fixture</title>"
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            server_hits.append(self.path)
            body = b"network response"
            self.send_response(200)
            self.send_header("Content-Type", "text/plain")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, format, *args):
            pass

    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    base_url = f"http://127.0.0.1:{server.server_port}"
    filter_rule = "||127.0.0.1^$xmlhttprequest"

    with tempfile.TemporaryDirectory(prefix="ladybird-content-blocking-log-") as directory:
        config = Path(directory) / "config"
        config.mkdir()
        (config / "Settings.json").write_text(
            json.dumps({"contentBlockers": {"enabled": True, "builtInLists": {"easyList": False}}})
        )
        port = helpers["unused_port"]()
        process = subprocess.Popen([webdriver_binary, "--headless", "-l", "127.0.0.1", "-p", str(port), "--profile-path", directory])
        session = None
        try:
            helpers["wait_for_port"](port)
            session = helpers["create_session"](port)

            def command(path, body):
                status, payload, raw = helpers["request"](port, "POST", f"/session/{session}/{path}", body)
                assert status == 200, f"WebDriver {path} failed with HTTP {status}: {raw}"
                return payload["value"]

            def switch_to(handle):
                command("window", {"handle": handle})

            status, payload, raw = helpers["request"](port, "GET", f"/session/{session}/window")
            assert status == 200, raw
            settings_window = payload["value"]

            next_request_id = 1

            def next_id():
                nonlocal next_request_id
                value = next_request_id
                next_request_id += 1
                return value

            def set_filters():
                return command("execute/async", {
                    "script": """
                    const [filters, done] = arguments;
                    const receive = event => {
                        if (event.detail.name !== 'loadSettings') return;
                        if (event.detail.data.contentBlockers?.customFilters !== filters) return;
                        document.removeEventListener('WebUIMessage', receive);
                        done(true);
                    };
                    document.addEventListener('WebUIMessage', receive);
                    ladybird.sendMessage('setCustomContentBlockerFilters', filters);
                    ladybird.sendMessage('loadCurrentSettings');
                    """,
                    "args": [filter_rule],
                })

            def set_logging(enabled):
                result = command("execute/async", {
                    "script": """
                    const [enabled, done] = arguments;
                    const receive = event => {
                        if (event.detail.name !== 'contentBlockingLogResult') return;
                        if (event.detail.data.enabled !== enabled) return;
                        document.removeEventListener('WebUIMessage', receive);
                        done(event.detail.data);
                    };
                    document.addEventListener('WebUIMessage', receive);
                    const checkbox = document.querySelector('#content-blocking-log-enabled');
                    if (checkbox.checked !== enabled) {
                        checkbox.checked = enabled;
                        checkbox.dispatchEvent(new Event('change', {bubbles: true}));
                    } else {
                        document.removeEventListener('WebUIMessage', receive);
                        done({success: true, enabled});
                    }
                    """,
                    "args": [enabled],
                })
                assert result.get("success") is True, result
                assert result.get("enabled") is enabled, result
                return result

            def clear_log():
                result = command("execute/async", {
                    "script": """
                    const done = arguments[0];
                    const receive = event => {
                        if (event.detail.name !== 'contentBlockingLogResult') return;
                        if (event.detail.data.message !== 'Request log cleared.') return;
                        document.removeEventListener('WebUIMessage', receive);
                        done(event.detail.data);
                    };
                    document.addEventListener('WebUIMessage', receive);
                    document.querySelector('#clear-content-blocking-log').click();
                    """,
                    "args": [],
                })
                assert result.get("success") is True, result
                return result

            def load_log():
                request_id = next_id()
                result = command("execute/async", {
                    "script": """
                    const [requestId, done] = arguments;
                    const receive = event => {
                        if (event.detail.name !== 'contentBlockingLogPage') return;
                        if (event.detail.data.requestId !== requestId) return;
                        document.removeEventListener('WebUIMessage', receive);
                        done(event.detail.data);
                    };
                    document.addEventListener('WebUIMessage', receive);
                    ladybird.sendMessage('loadContentBlockingLog', {requestId, cursor: null, limit: 100});
                    """,
                    "args": [request_id],
                })
                assert result.get("success") is True, result
                return result

            def blocked_fetch(token):
                return command("execute/async", {
                    "script": """
                    const token = arguments[0];
                    const done = arguments[1];
                    fetch(`/blocked?token=${encodeURIComponent(token)}`)
                        .then(() => done({rejected: false}))
                        .catch(() => done({rejected: true}));
                    """,
                    "args": [token],
                })

            def settle_capture_policy():
                command("execute/async", {"script": "setTimeout(arguments[0], 100)", "args": []})

            def wait_for_blocked_entry(token):
                deadline = time.monotonic() + 10
                matched_entry = None
                while time.monotonic() < deadline:
                    page = load_log()
                    matched_entry = next((entry for entry in page.get("entries", [])
                        if entry.get("action") == "Block" and entry.get("destination") == f"{base_url}/blocked"), None)
                    if matched_entry is not None:
                        assert token not in json.dumps(matched_entry), matched_entry
                        break
                    time.sleep(0.1)
                if matched_entry is None:
                    raise AssertionError(f"Timed out waiting for the blocked request log row for {token!r}")

                # Use the page's actual refresh handler so its correlated request ID
                # is active when the WebUI response updates the rendered rows.
                command("execute/sync", {
                    "script": "document.querySelector('#refresh-content-blocking-log').click()",
                    "args": [],
                })
                rendered = ""
                while time.monotonic() < deadline:
                    rendered = command("execute/sync", {
                        "script": "return document.querySelector('#content-blocking-log-entries').textContent",
                        "args": [],
                    })
                    if "Block" in rendered and f"{base_url}/blocked" in rendered:
                        return page
                    time.sleep(0.1)
                raise AssertionError(f"Captured row did not render in Settings UI for {token!r}: {rendered!r}")

            command("timeouts", {"script": 15000})
            command("url", {"url": "about:settings#blocking"})
            set_filters()
            set_logging(True)
            settle_capture_policy()

            page_window = command("window/new", {"type": "tab"})["handle"]
            switch_to(page_window)
            command("url", {"url": f"{base_url}/page"})

            first_fetch = blocked_fetch("secret-query-value")
            assert first_fetch.get("rejected") is True, first_fetch
            assert server_hits == [], f"Blocking filter did not stop network request: {server_hits}"
            switch_to(settings_window)
            log_page = wait_for_blocked_entry("secret-query-value")
            assert log_page.get("enabled") is True, log_page
            assert log_page.get("entryCount", 0) >= 1, log_page
            entry = next(entry for entry in log_page["entries"] if entry["action"] == "Block" and entry["destination"] == f"{base_url}/blocked")
            assert "secret-query-value" not in json.dumps(entry), entry
            assert "token" not in entry["destination"], entry

            clear_log()
            settle_capture_policy()
            empty_page = load_log()
            assert empty_page.get("entries") == [] and empty_page.get("entryCount") == 0, empty_page
            assert empty_page.get("enabled") is True, empty_page

            switch_to(page_window)
            second_fetch = blocked_fetch("second-secret")
            assert second_fetch.get("rejected") is True, second_fetch
            assert server_hits == [], f"Blocked request unexpectedly reached server: {server_hits}"
            switch_to(settings_window)
            wait_for_blocked_entry("second-secret")
            second_page = load_log()
            assert second_page.get("entryCount", 0) >= 1, second_page

            set_logging(False)
            # The policy update is sent to the WebContent page asynchronously; allow it to arrive before navigation.
            switch_to(page_window)
            command("execute/async", {"script": "setTimeout(arguments[0], 100)", "args": []})
            still_blocked_fetch = command("execute/async", {
                "script": """
                const done = arguments[0];
                fetch('/blocked?token=after-disable')
                    .then(() => done({rejected: false}))
                    .catch(() => done({rejected: true}));
                """,
                "args": [],
            })
            assert still_blocked_fetch.get("rejected") is True, still_blocked_fetch
            assert server_hits == [], f"Disabling logging changed filtering behavior: {server_hits}"
            switch_to(settings_window)
            off_page = load_log()
            assert off_page.get("enabled") is False, off_page
            assert off_page.get("entries") == [] and off_page.get("entryCount") == 0, off_page

            status, payload, raw = helpers["request"](port, "DELETE", f"/session/{session}")
            assert status == 200 and payload == {"value": None}, f"Delete Session failed: {raw}"
            session = None
        finally:
            if session is not None:
                helpers["request"](port, "DELETE", f"/session/{session}")
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
            server.shutdown()
            server.server_close()
        if process.returncode not in (0, -15):
            raise RuntimeError(f"WebDriver exited with status {process.returncode}")


def main():
    parser = argparse.ArgumentParser(description="Verify opt-in, redacted content-blocking request logging")
    parser.add_argument("webdriver_binary")
    args = parser.parse_args()
    run_test(args.webdriver_binary)


if __name__ == "__main__":
    main()
