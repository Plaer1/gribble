#!/usr/bin/env python3

"""Run the native tab consumer fixture with an owned loopback server/profile."""

import collections
import http.server
import json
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
        elif self.path == "/bulk/0":
            title = "Bulk leaf 0"
        elif self.path.startswith("/bulk/") or self.path.startswith("/nested/"):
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
    if len(sys.argv) not in (2, 3) or (len(sys.argv) == 3 and sys.argv[2] not in ("baseline", "phases")):
        raise SystemExit(f"Usage: {Path(sys.argv[0]).name} TestNativeTabConsumer [baseline|phases]")

    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    server.daemon_threads = True
    server.request_lock = threading.Lock()
    server.requests = []
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()

    try:
        selected_mode = sys.argv[2] if len(sys.argv) == 3 else "baseline"

        def run_process(profile, config, mode, tree_receipt=None):
            environment = os.environ.copy()
            # Keep platform_init from discovering user-installed ~/.lagom
            # resources; preserve HOME and isolate only XDG config lookup.
            environment["XDG_CONFIG_HOME"] = str(config)
            environment["QT_QPA_PLATFORM"] = environment.get("NATIVE_TAB_FIXTURE_QPA_PLATFORM", "offscreen")
            environment["NATIVE_TAB_FIXTURE_BASE"] = f"http://127.0.0.1:{server.server_port}"
            environment["NATIVE_TAB_FIXTURE_MODE"] = mode
            if mode in ("baseline", "bulk-background"):
                environment["LADYBIRD_BOOKMARK_SCALE_PROFILE"] = "1"
            environment.pop("NATIVE_TAB_FIXTURE_TREE_RECEIPT", None)
            if tree_receipt is not None:
                environment["NATIVE_TAB_FIXTURE_TREE_RECEIPT"] = str(tree_receipt)

            with server.request_lock:
                request_start = len(server.requests)
            process = subprocess.Popen(
                [sys.argv[1], f"--profile-path={profile}"],
                env=environment,
                stdout=subprocess.PIPE,
                stderr=subprocess.PIPE,
                text=True,
                start_new_session=True,
            )
            group_terminated = False
            timed_out = False
            try:
                stdout, stderr = process.communicate(timeout=100)
            except subprocess.TimeoutExpired:
                terminate_owned_process_group(process)
                group_terminated = True
                stdout, stderr = process.communicate()
                timed_out = True
            finally:
                if not group_terminated:
                    terminate_owned_process_group(process)

            with server.request_lock:
                requests = list(server.requests[request_start:])
            print(json.dumps({
                "mode": mode,
                "pid": process.pid,
                "exit": process.returncode,
                "requests": requests,
            }, sort_keys=True), flush=True)
            if stdout:
                print(stdout, end="")
            if stderr:
                print(stderr, file=sys.stderr, end="")
            if timed_out:
                raise AssertionError(f"native tab fixture mode {mode} exceeded 100 seconds; owned process group was terminated")
            assert process.returncode == 0, f"native tab fixture mode {mode} exited {process.returncode}"
            return stdout, requests

        def fresh_profile_case(mode):
            with tempfile.TemporaryDirectory(prefix=f"ladybird-native-tab-consumer-{mode}-") as directory:
                profile = Path(directory) / "profile"
                profile.mkdir()
                config = Path(directory) / "config"
                config.mkdir()
                return run_process(profile, config, mode)

        def assert_common(requests, expect_ordinary_background):
            counts = collections.Counter(requests)
            assert counts["/start"] == 1, f"start document request mismatch: {requests}"
            assert counts["/ordinary-background"] == int(expect_ordinary_background), f"ordinary background GET mismatch: {requests}"
            assert not any(path.startswith("/nested/") for path in requests), f"a dormant nested leaf unexpectedly loaded: {requests}"
            return counts

        if selected_mode == "baseline":
            stdout, requests = fresh_profile_case("baseline")
            assert "PASS: ordinary background navigation loaded once" in stdout
            counts = assert_common(requests, True)
            assert set(requests) <= {"/start", "/ordinary-background"}, f"unexpected request: {requests}"
            assert not any(path.startswith("/bulk/") for path in requests), f"a dormant bookmark leaf unexpectedly loaded: {requests}"
            print("PASS: unchanged baseline mode, one normal background GET, and zero requests for 3000 dormant leaves.")
        else:
            for mode in ("bulk-background", "bulk-foreground"):
                stdout, requests = fresh_profile_case(mode)
                counts = assert_common(requests, True)
                bulk = [path for path in requests if path.startswith("/bulk/")]
                if mode == "bulk-background":
                    assert not bulk, f"background bulk import loaded a leaf: {requests}"
                else:
                    assert bulk == ["/bulk/0"], f"foreground bulk import should load only its selected first leaf: {requests}"
                assert set(requests) <= {"/start", "/ordinary-background", "/bulk/0"}, f"unexpected request: {requests}"
                expected_pass_marker = (
                    "PASS: foreground 3,000-row import"
                    if mode == "bulk-foreground"
                    else "PASS: ordinary background navigation loaded once; 3,000-row background stack stayed dormant"
                )
                assert expected_pass_marker in stdout, f"missing native {mode} success marker: {stdout}"
                print(f"PASS: {mode} used a fresh profile; ordinary background GETs={counts['/ordinary-background']}, bulk GETs={bulk}.")

            with tempfile.TemporaryDirectory(prefix="ladybird-native-tab-consumer-nested-") as directory:
                profile = Path(directory) / "profile"
                profile.mkdir()
                config = Path(directory) / "config"
                config.mkdir()
                receipt = Path(directory) / "expected-stack-tree.json"
                seed_output, seed_requests = run_process(profile, config, "nested-seed", receipt)
                assert "PASS: actual child and parent bookmark actions" in seed_output
                seed_counts = assert_common(seed_requests, True)
                assert set(seed_requests) <= {"/start", "/ordinary-background"}, f"unexpected nested seed request: {seed_requests}"
                assert not any(path.startswith("/bulk/") for path in seed_requests)
                assert seed_counts["/ordinary-background"] == 1

                restore_output, restore_requests = run_process(profile, config, "nested-restore", receipt)
                assert "PASS: nested bookmark stack IDs, incarnations, order, and hierarchy restored exactly" in restore_output
                restore_counts = collections.Counter(restore_requests)
                assert restore_counts["/start"] == 1, f"selected ordinary tab restore mismatch: {restore_requests}"
                assert restore_counts["/ordinary-background"] <= 1, f"ordinary background restore was not accounted separately: {restore_requests}"
                assert not any(path.startswith("/bulk/") or path.startswith("/nested/") for path in restore_requests), f"a dormant leaf loaded on restart: {restore_requests}"
                assert set(restore_requests) <= {"/start", "/ordinary-background"}, f"unexpected restart request: {restore_requests}"
                print(f"PASS: nested tree survived clean restart; ordinary restored GETs: start={restore_counts['/start']} background={restore_counts['/ordinary-background']}; bulk leaf GETs=0.")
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
