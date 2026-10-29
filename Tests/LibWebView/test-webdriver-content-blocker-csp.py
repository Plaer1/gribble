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
    requests = []

    class Handler(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            requests.append(self.path)
            if self.path == "/filter-page":
                body = b"""<!doctype html><meta charset=utf-8><title>CSP fixture</title>
                    <script>window.filterCspInlineRan = true;</script>
                    <img id=server-policy-image src=/pixel.png>
                    <iframe id=policy-frame src=/frame></iframe>
                    """
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Security-Policy", "img-src 'none'")
                self.send_header("Cache-Control", "max-age=3600")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            if self.path == "/frame":
                body = b"""<!doctype html><meta charset=utf-8><title>CSP subdocument fixture</title>
                    <script>window.filterCspSubdocumentRan = true;</script>
                    <img id=frame-server-policy-image src=/pixel.png>
                    """
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Security-Policy", "img-src 'none'")
                self.send_header("Cache-Control", "max-age=3600")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            if self.path == "/pixel.png":
                body = b"not-an-image"
                self.send_response(200)
                self.send_header("Content-Type", "image/png")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            self.send_error(404)

        def log_message(self, format, *args):
            pass

    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    base_url = f"http://127.0.0.1:{server.server_port}"
    filter_rule = "||127.0.0.1^$csp=script-src 'none'"
    exception_rule = "@@||127.0.0.1^$csp"

    with tempfile.TemporaryDirectory(prefix="ladybird-blocker-csp-") as directory:
        config = Path(directory) / "config"
        config.mkdir()
        (config / "Settings.json").write_text(
            json.dumps({"contentBlockers": {"enabled": True, "builtInLists": {"easyList": False}}})
        )
        port = helpers["unused_port"]()
        process = subprocess.Popen(
            [webdriver_binary, "--headless", "-l", "127.0.0.1", "-p", str(port), "--profile-path", directory]
        )
        session = None
        try:
            helpers["wait_for_port"](port)
            session = helpers["create_session"](port)

            def command(path, body):
                status, payload, raw = helpers["request"](port, "POST", f"/session/{session}/{path}", body)
                assert status == 200, f"WebDriver {path} failed with HTTP {status}: {raw}"
                return payload["value"]

            def script(source, *args):
                return command("execute/sync", {"script": source, "args": list(args)})

            def set_filters(filters):
                return command(
                    "execute/async",
                    {
                        "script": """
                        const [filters, done] = arguments;
                        const receive = event => {
                            if (event.detail.name !== 'loadSettings' || !Object.hasOwn(event.detail.data, 'firstRunComplete')) return;
                            // The page's initial snapshot may already be queued. Wait
                            // for the snapshot acknowledging this exact edit.
                            if (event.detail.data.contentBlockers?.customFilters !== filters) return;
                            document.removeEventListener('WebUIMessage', receive);
                            done(event.detail.data);
                        };
                        document.addEventListener('WebUIMessage', receive);
                        ladybird.sendMessage('setCustomContentBlockerFilters', filters);
                        ladybird.sendMessage('loadCurrentSettings');
                        """,
                        "args": [filters],
                    },
                )

            def wait_for_page_state(expected_inline):
                return command(
                    "execute/async",
                    {
                        "script": """
                        const expected = arguments[0];
                        const done = arguments[1];
                        const started = Date.now();
                        const poll = () => {
                            const image = document.querySelector('#server-policy-image');
                            const frame = document.querySelector('#policy-frame');
                            const frameImage = frame?.contentDocument?.querySelector('#frame-server-policy-image');
                            const inlineRan = window.filterCspInlineRan === true;
                            const subdocumentRan = frame?.contentWindow?.filterCspSubdocumentRan === true;
                            if (image?.complete && frameImage?.complete && inlineRan === expected && subdocumentRan === expected)
                                return done({inlineRan, subdocumentRan, imageComplete: image.complete, imageWidth: image.naturalWidth, frameImageWidth: frameImage.naturalWidth});
                            if (Date.now() - started > 10000)
                                return done({timeout: true, href: location.href, inlineRan, subdocumentRan, imageComplete: image?.complete, frameImageComplete: frameImage?.complete});
                            setTimeout(poll, 50);
                        };
                        poll();
                        """,
                        "args": [expected_inline],
                    },
                )

            command("timeouts", {"script": 15000})
            command("url", {"url": "about:settings#blocking"})
            filters_loaded = set_filters(filter_rule)
            assert "firstRunComplete" in filters_loaded, filters_loaded
            assert filters_loaded.get("contentBlockers", {}).get("customFilters") == filter_rule

            command("url", {"url": f"{base_url}/filter-page"})
            filtered = wait_for_page_state(False)
            assert filtered.get("inlineRan") is False, f"Filter CSP did not block inline script: {filtered}"
            assert filtered.get("subdocumentRan") is False, f"Filter CSP did not block subdocument inline script: {filtered}"
            assert filtered.get("imageComplete") is True and filtered.get("imageWidth") == 0, filtered
            assert filtered.get("frameImageWidth") == 0, filtered
            time.sleep(0.25)
            assert "/pixel.png" not in requests, "The server's img-src 'none' policy was not enforced"
            assert requests.count("/filter-page") == 1 and requests.count("/frame") == 1, requests

            command("url", {"url": "about:settings#blocking"})
            exception_loaded = set_filters(f"{filter_rule}\n{exception_rule}")
            assert "firstRunComplete" in exception_loaded, exception_loaded
            assert exception_loaded.get("contentBlockers", {}).get("customFilters") == f"{filter_rule}\n{exception_rule}"
            command("url", {"url": f"{base_url}/filter-page"})
            excepted = wait_for_page_state(True)
            assert excepted.get("inlineRan") is True, f"CSP exception did not allow inline script: {excepted}"
            assert excepted.get("subdocumentRan") is True, f"CSP exception did not allow subdocument inline script: {excepted}"
            assert excepted.get("imageComplete") is True and excepted.get("imageWidth") == 0, excepted
            assert excepted.get("frameImageWidth") == 0, excepted
            time.sleep(0.25)
            # The navigation refetches the top-level document in this harness;
            # the frame reuses its fresh HTTP-cache entry. Require that cache
            # reuse explicitly: the old injected CSP must not survive it.
            assert requests.count("/filter-page") == 2, requests
            assert requests.count("/frame") == 1, f"Expected a fresh cached Subdocument response: {requests}"
            assert "/pixel.png" not in requests, "The server CSP was replaced by the filter exception"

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
    parser = argparse.ArgumentParser(description="Verify filter-generated CSP response headers in headless Ladybird")
    parser.add_argument("webdriver_binary")
    args = parser.parse_args()
    run_test(args.webdriver_binary)


if __name__ == "__main__":
    main()
