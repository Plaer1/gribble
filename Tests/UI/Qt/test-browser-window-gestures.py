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


class GesturePageHandler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        self.server.requests.append(self.path)
        title = "First history entry" if self.path.startswith("/first") else "Second history entry"
        body = f"<!doctype html><meta charset=utf-8><title>{title}</title><p>{title}</p>".encode()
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
        raise SystemExit(f"Usage: {Path(sys.argv[0]).name} TEST_BROWSER_WINDOW_GESTURES")

    harness = sys.argv[1]
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), GesturePageHandler)
    server.daemon_threads = True
    server.requests = []
    threading.Thread(target=server.serve_forever, daemon=True).start()

    try:
        with tempfile.TemporaryDirectory(prefix="ladybird-window-gestures-") as temporary_directory:
            profile = Path(temporary_directory) / "profile"
            profile.mkdir()
            base = f"http://127.0.0.1:{server.server_port}"
            environment = os.environ.copy()
            environment["QT_QPA_PLATFORM"] = os.environ.get("LADYBIRD_GESTURE_QPA_PLATFORM", "offscreen")
            environment["LADYBIRD_GESTURE_FIRST_URL"] = f"{base}/first"
            environment["LADYBIRD_GESTURE_SECOND_URL"] = f"{base}/second"
            process = subprocess.run(
                [harness, f"--profile-path={profile}"],
                env=environment,
                capture_output=True,
                text=True,
                timeout=90,
            )
            if process.stdout:
                print(process.stdout, end="")
            if process.stderr:
                print(process.stderr, file=sys.stderr, end="")
            assert process.returncode == 0, f"BrowserWindow gesture fixture exited {process.returncode}"
            assert "PASS: real WebContentView mouse events" in process.stdout
            assert "/first" in server.requests and "/second" in server.requests, f"expected local history pages were not loaded: {server.requests}"
            print(f"PASS: temporary-profile gesture fixture used Qt platform {environment['QT_QPA_PLATFORM']}")
    finally:
        server.shutdown()
        server.server_close()


if __name__ == "__main__":
    main()
