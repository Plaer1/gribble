#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

import http.server
import os
import queue
import shutil
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path


class GesturePageHandler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        self.server.requests.append(self.path)
        title = "First history entry" if self.path.startswith("/first") else "Second history entry"
        background_url = self.server.background_link_url
        foreground_url = self.server.foreground_link_url
        body = f"""<!doctype html><meta charset=utf-8><title>{title}</title>
<style>body{{margin:0}}#foreground,#background{{position:fixed;left:100px;width:140px;height:40px;z-index:2}}
#foreground{{top:100px}}#background{{top:190px}}</style>
<p>{title}</p><a id="foreground" href="{foreground_url}">Open foreground target</a>
<a id="background" href="{background_url}">Open background target</a>""".encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, format, *args):
        pass


def main():
    if len(sys.argv) not in (2, 3) or (len(sys.argv) == 3 and sys.argv[2] not in ("--native-x11", "--native-inner")):
        raise SystemExit(f"Usage: {Path(sys.argv[0]).name} TEST_BROWSER_WINDOW_GESTURES [--native-x11]")

    harness = sys.argv[1]
    native_inner = len(sys.argv) == 3 and sys.argv[2] == "--native-inner"
    request_native = len(sys.argv) == 3 and sys.argv[2] == "--native-x11"
    if request_native:
        xvfb_run = shutil.which("xvfb-run")
        if not xvfb_run or not shutil.which("xdotool"):
            print("SKIP: isolated X11 gesture input requires both xvfb-run and xdotool; ambient desktop was not used.")
            return
        command = [xvfb_run, "-a", "-s", "-screen 0 1280x800x24", sys.executable, __file__, harness, "--native-inner"]
        process = subprocess.run(command, text=True, timeout=120)
        if process.returncode != 0:
            raise SystemExit(process.returncode)
        return

    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), GesturePageHandler)
    server.daemon_threads = True
    server.requests = []
    base = f"http://127.0.0.1:{server.server_port}"
    server.background_link_url = f"{base}/background-link"
    server.foreground_link_url = f"{base}/foreground-link"
    threading.Thread(target=server.serve_forever, daemon=True).start()

    try:
        with tempfile.TemporaryDirectory(prefix="ladybird-window-gestures-") as temporary_directory:
            profile = Path(temporary_directory) / "profile"
            config = Path(temporary_directory) / "config"
            profile.mkdir()
            config.mkdir()
            environment = os.environ.copy()
            # Keep the fixture's persisted gesture/settings writes out of the user's XDG config.
            environment["XDG_CONFIG_HOME"] = str(config)
            environment["QT_QPA_PLATFORM"] = os.environ.get("LADYBIRD_GESTURE_QPA_PLATFORM", "offscreen")
            environment["LADYBIRD_GESTURE_FIRST_URL"] = f"{base}/first"
            environment["LADYBIRD_GESTURE_SECOND_URL"] = f"{base}/second"
            environment["LADYBIRD_GESTURE_BACKGROUND_LINK_URL"] = server.background_link_url
            environment["LADYBIRD_GESTURE_FOREGROUND_LINK_URL"] = server.foreground_link_url
            if native_inner:
                environment["QT_QPA_PLATFORM"] = "xcb"
                environment["LADYBIRD_GESTURE_NATIVE_POINTER"] = "1"
                run_native_case(harness, profile, environment, server)
                return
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
            assert server.requests.count("/background-link") == 1, f"background link target did not load exactly once: {server.requests}"
            assert server.requests.count("/foreground-link") == 1, f"foreground link target did not load exactly once: {server.requests}"
            print(f"PASS: temporary-profile gesture fixture used Qt platform {environment['QT_QPA_PLATFORM']}")
    finally:
        server.shutdown()
        server.server_close()


def run_native_case(harness, profile, environment, server):
    if not shutil.which("xdotool"):
        raise RuntimeError("xdotool disappeared after isolated Xvfb setup")
    process = subprocess.Popen(
        [harness, f"--profile-path={profile}"],
        env=environment,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        bufsize=1,
    )
    output_lines = queue.Queue(maxsize=256)

    def read_output():
        try:
            for line in process.stdout:
                output_lines.put(line)
        finally:
            output_lines.put(None)

    reader = threading.Thread(target=read_output, daemon=True)
    reader.start()
    deadline = time.monotonic() + 90

    def run_xdotool(arguments):
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise TimeoutError("isolated X11 gesture fixture exceeded 90 seconds")
        subprocess.run(["xdotool", *arguments], env=environment, check=True, timeout=remaining)

    try:
        reader_finished = False
        while process.poll() is None or not reader_finished:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise TimeoutError("isolated X11 gesture fixture exceeded 90 seconds")
            try:
                line = output_lines.get(timeout=min(0.5, remaining))
            except queue.Empty:
                continue
            if line is None:
                reader_finished = True
                continue
            print(line, end="", flush=True)
            if not line.startswith("GESTURE_POINTER_REQUEST "):
                continue
            fields = line.split()
            action = fields[1]
            coordinates = [int(value) for value in fields[2:]]
            print(f"gesture-fixture xdotool begin action={action} coordinates={coordinates}", flush=True)
            if action == "right-click" and len(coordinates) == 2:
                x, y = coordinates
                run_xdotool(["mousemove", "--sync", str(x), str(y), "click", "3"])
            elif action == "back-stroke" and len(coordinates) == 4:
                x1, y1, x2, y2 = coordinates
                run_xdotool(["mousemove", "--sync", str(x1), str(y1)])
                run_xdotool(["mousedown", "3"])
                time.sleep(0.08)
                run_xdotool(["mousemove", "--sync", str(x2), str(y2)])
                time.sleep(0.08)
                run_xdotool(["mouseup", "3"])
            elif action == "hover" and len(coordinates) == 2:
                x, y = coordinates
                run_xdotool(["mousemove", "--sync", str(x), str(y)])
            elif action == "ctrl-wheel-up" and len(coordinates) == 2:
                x, y = coordinates
                run_xdotool(["mousemove", "--sync", str(x), str(y)])
                run_xdotool(["keydown", "ctrl"])
                run_xdotool(["click", "4"])
                run_xdotool(["keyup", "ctrl"])
            elif action == "cancel-stroke" and len(coordinates) == 4:
                x1, y1, x2, y2 = coordinates
                run_xdotool(["mousemove", "--sync", str(x1), str(y1)])
                run_xdotool(["mousedown", "3"])
                time.sleep(0.08)
                run_xdotool(["mousemove", "--sync", str(x2), str(y2)])
                time.sleep(0.08)
                run_xdotool(["key", "Escape"])
                run_xdotool(["mouseup", "3"])
            elif action == "rocker-lr" and len(coordinates) == 2:
                x, y = coordinates
                run_xdotool(["mousemove", "--sync", str(x), str(y)])
                run_xdotool(["mousedown", "1"])
                run_xdotool(["mousedown", "3"])
                run_xdotool(["mouseup", "1"])
                run_xdotool(["mouseup", "3"])
            elif action == "rocker-rl" and len(coordinates) == 2:
                x, y = coordinates
                run_xdotool(["mousemove", "--sync", str(x), str(y)])
                run_xdotool(["mousedown", "3"])
                run_xdotool(["mousedown", "1"])
                run_xdotool(["mouseup", "3"])
                run_xdotool(["mouseup", "1"])
            elif action == "right-du" and len(coordinates) == 2:
                x, y = coordinates
                run_xdotool(["mousemove", "--sync", str(x), str(y)])
                run_xdotool(["mousedown", "3"])
                time.sleep(0.08)
                run_xdotool(["mousemove", "--sync", str(x), str(y + 32)])
                time.sleep(0.08)
                run_xdotool(["mousemove", "--sync", str(x), str(y)])
                time.sleep(0.08)
                run_xdotool(["mouseup", "3"])
            elif action == "right-stroke" and len(coordinates) == 4:
                x1, y1, x2, y2 = coordinates
                run_xdotool(["mousemove", "--sync", str(x1), str(y1)])
                run_xdotool(["mousedown", "3"])
                time.sleep(0.08)
                run_xdotool(["mousemove", "--sync", str(x2), str(y2)])
                time.sleep(0.08)
                run_xdotool(["mouseup", "3"])
            else:
                raise RuntimeError(f"unexpected pointer request: {line.strip()}")
            print(f"gesture-fixture xdotool complete action={action}", flush=True)

        if process.returncode != 0:
            raise RuntimeError(f"isolated X11 gesture harness exited {process.returncode}")
        assert "/first" in server.requests and "/second" in server.requests, f"expected local history pages were not loaded: {server.requests}"
        assert server.requests.count("/background-link") == 1, f"native X11 background target did not load exactly once: {server.requests}"
        assert server.requests.count("/foreground-link") == 1, f"native X11 foreground target did not load exactly once: {server.requests}"
        print("PASS: isolated Xvfb/X11/XTest delivered context menu, history, both rockers, exact foreground/background links, and non-link New Tab using a temporary profile; ambient desktop was not touched.")
    finally:
        if process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=5)
        process.stdout.close()


if __name__ == "__main__":
    main()
