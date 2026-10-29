#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

import os
import runpy
import subprocess
import sys
import tempfile
import threading
from pathlib import Path

restore_helpers = runpy.run_path(str(Path(__file__).parents[2] / "LibWebView" / "test-qt-tab-session-restore.py"), run_name="qt_tab_restore_helpers")
BackgroundRequestServer = restore_helpers["BackgroundRequestServer"]
prepare_profile = restore_helpers["prepare_profile"]
request_handler = restore_helpers["BackgroundRequestHandler"]
original_get = request_handler.do_GET


def record_import_requests(self):
    if self.path.startswith("/imports/") or self.path == "/favicon.ico":
        self.server.record_background_request(self.path)
    original_get(self)


request_handler.do_GET = record_import_requests

TAB_COUNT = 3000
TIMEOUT_SECONDS = 240


def run_case(harness_binary, seed_binary, server, mode, screenshot_root):
    with tempfile.TemporaryDirectory(prefix=f"ladybird-window-tabs-{mode}-") as temporary_directory:
        profile = Path(temporary_directory) / "profile"
        url_prefix = f"http://127.0.0.1:{server.server_port}/tabs/"
        prepare_profile(profile, seed_binary, TAB_COUNT, url_prefix, mode)

        environment = os.environ.copy()
        qt_platform = os.environ.get("LADYBIRD_TAB_HARNESS_QPA_PLATFORM", "offscreen")
        environment["QT_QPA_PLATFORM"] = qt_platform
        environment["LADYBIRD_TAB_IMPORT_URL_PREFIX"] = f"http://127.0.0.1:{server.server_port}/imports/"
        if screenshot_root is not None:
            screenshot_directory = screenshot_root / mode
            screenshot_directory.mkdir(parents=True, exist_ok=True)
            environment["LADYBIRD_TAB_HARNESS_SCREENSHOT_DIR"] = str(screenshot_directory)
        requests_before = len(server.request_snapshot())
        try:
            process = subprocess.run(
                [harness_binary, f"--profile-path={profile}"],
                env=environment,
                capture_output=True,
                text=True,
                timeout=TIMEOUT_SECONDS,
            )
        except subprocess.TimeoutExpired as error:
            stdout = error.stdout.decode(errors="replace") if isinstance(error.stdout, bytes) else error.stdout or ""
            stderr = error.stderr.decode(errors="replace") if isinstance(error.stderr, bytes) else error.stderr or ""
            if stdout:
                print(stdout, end="")
            if stderr:
                print(stderr, file=sys.stderr, end="")
            raise AssertionError(f"{mode}: BrowserWindow tab harness exceeded the unchanged {TIMEOUT_SECONDS}s limit; partial child output is shown above") from error
        if process.stdout:
            print(process.stdout, end="")
        if process.stderr:
            print(process.stderr, file=sys.stderr, end="")
        assert process.returncode == 0, f"{mode}: BrowserWindow tab harness exited {process.returncode}"
        assert "PASS: production BrowserWindow restored 3,000 logical leaves" in process.stdout
        hits = server.request_snapshot()[requests_before:]
        dormant_hits = [path for path in hits if path.startswith("/tabs/") or "/imports/background/" in path or "/imports/nested/" in path or path == "/favicon.ico"]
        foreground_hits = [path for path in hits if "/imports/foreground/" in path]
        assert not dormant_hits, f"{mode}: dormant pages generated loopback requests: {dormant_hits[:20]} (total {len(dormant_hits)})"
        assert len(hits) == len(foreground_hits), f"{mode}: unexpected loopback requests during bookmark imports: {hits[:20]}"
        assert len(foreground_hits) <= 1, f"{mode}: foreground folder import generated more than one request: {foreground_hits[:20]}"
        print(f"PASS: {mode} profile on Qt platform {qt_platform}, no dormant loopback requests, foreground import requests={len(foreground_hits)}; repaint timings are not vsync FPS")


def main():
    if len(sys.argv) not in (3, 4):
        raise SystemExit(f"Usage: {Path(sys.argv[0]).name} BROWSER_WINDOW_TABS_HARNESS SEED_QT_TAB_SESSION [SCREENSHOT_DIRECTORY]")
    harness_binary, seed_binary = sys.argv[1:3]
    screenshot_root = Path(sys.argv[3]) if len(sys.argv) == 4 else None
    if screenshot_root is not None:
        screenshot_root.mkdir(parents=True, exist_ok=True)
    server = BackgroundRequestServer()
    threading.Thread(target=server.serve_forever, daemon=True).start()
    try:
        run_case(harness_binary, seed_binary, server, "flat", screenshot_root)
        run_case(harness_binary, seed_binary, server, "stack", screenshot_root)
    finally:
        server.shutdown()
        server.server_close()


if __name__ == "__main__":
    main()
