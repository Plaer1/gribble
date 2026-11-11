#!/usr/bin/env python3

"""Run the native tab consumer fixture with an owned loopback server/profile."""

import collections
import http.server
import os
import signal
import subprocess
import sys
import tempfile
import threading
import time
from pathlib import Path


class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        with self.server.request_lock:
            self.server.requests.append(self.path)

        if self.path == "/start":
            title = "Native owner tab"
        elif self.path == "/ordinary-background":
            title = "Ordinary background tab"
        elif self.path.startswith("/bulk/"):
            title = "Unexpected dormant request"
        else:
            self.send_error(404)
            return

        body = f'<!doctype html><meta charset=utf-8><link rel="icon" href="data:,"><title>{title}</title><p>{title}</p>'.encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, _format, *_args):
        pass


def main():
    if len(sys.argv) != 2:
        raise SystemExit(f"Usage: {Path(sys.argv[0]).name} TestNativeTabConsumer")

    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    server.daemon_threads = True
    server.request_lock = threading.Lock()
    server.requests = []
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()

    try:
        with tempfile.TemporaryDirectory(prefix="ladybird-native-tab-consumer-") as directory:
            profile = Path(directory) / "profile"
            profile.mkdir()
            config = Path(directory) / "config"
            config.mkdir()
            environment = os.environ.copy()
            # Keep platform_init from discovering user-installed ~/.lagom
            # resources; preserve HOME and isolate only XDG config lookup.
            environment["XDG_CONFIG_HOME"] = str(config)
            environment["QT_QPA_PLATFORM"] = environment.get("NATIVE_TAB_FIXTURE_QPA_PLATFORM", "offscreen")
            environment["NATIVE_TAB_FIXTURE_BASE"] = f"http://127.0.0.1:{server.server_port}"

            process = subprocess.Popen(
                [sys.argv[1], f"--profile-path={profile}"],
                env=environment,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
                start_new_session=True,
            )
            group_terminated = False
            try:
                stdout, stderr = process.communicate(timeout=100)
            except subprocess.TimeoutExpired:
                terminate_owned_process_group(process)
                group_terminated = True
                stdout, stderr = process.communicate()
                if stdout:
                    print(stdout, end="")
                if stderr:
                    print(stderr, file=sys.stderr, end="")
                raise AssertionError("native tab fixture exceeded 100 seconds; owned process group was terminated")
            finally:
                # A successful UI exit must not leave Hub/helpers holding the temporary profile either.
                if not group_terminated:
                    terminate_owned_process_group(process)

            if stdout:
                print(stdout, end="")
            if stderr:
                print(stderr, file=sys.stderr, end="")
            assert process.returncode == 0, f"native tab fixture exited {process.returncode}"
            assert "PASS: ordinary background navigation loaded once" in stdout

            with server.request_lock:
                requests = list(server.requests)
            counts = collections.Counter(requests)
            assert counts["/start"] == 1, f"start document request mismatch: {requests}"
            assert counts["/ordinary-background"] == 1, f"ordinary background request mismatch: {requests}"
            assert set(requests) <= {"/start", "/ordinary-background"}, f"unexpected request: {requests}"
            assert not any(path.startswith("/bulk/") for path in requests), f"a dormant bookmark leaf unexpectedly loaded: {requests}"
            print("PASS: one temporary profile, one normal background GET, and zero requests for 3000 dormant leaves.")
    finally:
        server.shutdown()
        server.server_close()
        thread.join(timeout=2)


def terminate_owned_process_group(process):
    """Stop only the session/process group created for this fixture child."""
    try:
        os.killpg(process.pid, signal.SIGTERM)
    except ProcessLookupError:
        pass

    deadline = time.monotonic() + 2
    while time.monotonic() < deadline:
        try:
            os.killpg(process.pid, 0)
        except ProcessLookupError:
            break
        time.sleep(0.05)
    else:
        try:
            os.killpg(process.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass

    try:
        process.wait(timeout=2)
    except subprocess.TimeoutExpired:
        try:
            os.killpg(process.pid, signal.SIGKILL)
        except ProcessLookupError:
            pass
        process.wait()


if __name__ == "__main__":
    main()
