#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

import http.server
import os
import subprocess
import sys
import tempfile
import threading
from pathlib import Path


class PageHandler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        self.server.requests.append(self.path)
        if self.path.startswith("/page"):
            body = b"""<!doctype html>
<meta charset=utf-8>
<title>Copy page URL fixture</title>
<style>html, body { margin: 0; width: 100%; height: 100%; } a { position: fixed; left: 0; top: 0; display: block; width: 100vw; height: 100vh; }</style>
<a href='/link-target?different=1'>Distinct link target</a>
"""
        else:
            body = b"<!doctype html><title>Link target</title>"
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, format, *args):
        pass


def main():
    if len(sys.argv) != 2:
        raise SystemExit(f"Usage: {Path(sys.argv[0]).name} TEST_COPY_PAGE_URL_CONTEXT_MENU")

    browser_harness = sys.argv[1]
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), PageHandler)
    server.daemon_threads = True
    server.requests = []
    threading.Thread(target=server.serve_forever, daemon=True).start()

    try:
        with tempfile.TemporaryDirectory(prefix="ladybird-copy-page-url-") as temporary_directory:
            profile = Path(temporary_directory) / "profile"
            profile.mkdir()
            expected_url = f"http://127.0.0.1:{server.server_port}/page?from=fixture#copy-me"
            environment = os.environ.copy()
            environment["QT_QPA_PLATFORM"] = os.environ.get("LADYBIRD_COPY_PAGE_QPA_PLATFORM", "offscreen")
            environment["LADYBIRD_COPY_PAGE_URL"] = expected_url
            process = subprocess.run(
                [browser_harness, f"--profile-path={profile}"],
                env=environment,
                capture_output=True,
                text=True,
                timeout=90,
            )
            if process.stdout:
                print(process.stdout, end="")
            if process.stderr:
                print(process.stderr, file=sys.stderr, end="")
            assert process.returncode == 0, f"context-menu clipboard fixture exited {process.returncode}"
            assert "PASS: actual link context menu copied the HTTP page URL" in process.stdout
            assert any(path.startswith("/page?") for path in server.requests), f"HTTP page was not loaded: {server.requests}"
            assert not any(path.startswith("/link-target") for path in server.requests), "The link target was navigated during the copy test"
            print(f"PASS: temporary-profile HTTP fixture used Qt platform {environment['QT_QPA_PLATFORM']}")
    finally:
        server.shutdown()
        server.server_close()


if __name__ == "__main__":
    main()
