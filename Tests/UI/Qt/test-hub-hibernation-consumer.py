#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause

import http.server
import os
import re
import signal
import sqlite3
import subprocess
import sys
import tempfile
import threading
import time
from collections import Counter
from pathlib import Path


class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        with self.server.request_lock:
            self.server.requests.append(self.path)
        if self.path == "/a":
            title, body = "Active hibernation fixture tab", '<link rel="icon" href="data:,"><p>Keep this tab current while the candidate sleeps.</p>'
        elif self.path == "/hibernation-live":
            title = "Hibernation storage consumer"
            body = """<link rel="icon" href="data:,"><script>
                const value = sessionStorage.getItem('hibernation-live-state');
                document.title = 'hibernation-seen:' + (value ?? 'MISSING');
            </script><p>Root-only safe loopback GET.</p>"""
        else:
            self.send_response(404)
            self.end_headers()
            return
        payload = f"<!doctype html><meta charset=utf-8><title>{title}</title>{body}".encode()
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(payload)))
        self.end_headers()
        self.wfile.write(payload)

    def log_message(self, _format, *_args):
        pass


def process_start_ticks(pid):
    try:
        stat = Path(f"/proc/{pid}/stat").read_text()
    except FileNotFoundError:
        return None
    # The command name is parenthesized and can contain spaces; field 22 is
    # index 19 after the closing parenthesis (field 3 onward).
    fields = stat[stat.rfind(")") + 2 :].split()
    return int(fields[19])


def verify_durable_terminal(profile, marker):
    match = re.search(
        r"HIBERNATION_CYCLE_(\d)_DURABLE tab=(\d+) incarnation=(\S+) source_pid=(\d+) source_generation=(\d+)",
        marker,
    )
    assert match, f"malformed Hub hibernation marker: {marker!r}"
    cycle, tab_id, incarnation, reported_pid, source_generation = match.groups()
    database = profile / "data" / "HibernationJournal.db"
    assert database.is_file(), f"Hub journal was not created: {database}"
    connection = sqlite3.connect(f"file:{database}?mode=ro", uri=True, timeout=5)
    try:
        rows = connection.execute(
            "SELECT source_pid, source_start_time_ticks, source_child_id, source_pidfs_inode, phase, source_generation, target_generation "
            "FROM HibernationCandidates WHERE tab_id=? AND incarnation=?",
            (int(tab_id), incarnation),
        ).fetchall()
    finally:
        connection.close()
    assert len(rows) == 1, f"expected the exact candidate row after cycle {cycle}, got {rows!r}"
    pid, start_ticks, child_id, pidfs_inode, phase, stored_source_generation, target_generation = rows[0]
    assert pid == int(reported_pid), f"UI and Hub disagree on cycle {cycle} source PID: {reported_pid} vs {pid}"
    assert phase == 1, f"cycle {cycle} row is not durably Hibernated (phase={phase})"
    assert stored_source_generation == int(source_generation) and target_generation == stored_source_generation + 1
    assert child_id > 0 and pidfs_inode and start_ticks > 0, "journal lacks exact source-process birth identity"
    assert process_start_ticks(pid) != start_ticks, f"exact renderer birth is still running after cycle {cycle}"
    return (int(tab_id), incarnation, pid, start_ticks, child_id, stored_source_generation)


def terminate_owned_process_group(process):
    """Stop and drain only the session/process group created for this fixture child."""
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


def main():
    if len(sys.argv) != 2:
        raise SystemExit(f"Usage: {Path(sys.argv[0]).name} TestHubHibernationConsumer")
    if not Path("/proc/self/stat").is_file():
        raise SystemExit("The exact Linux process-birth proof requires /proc")

    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    server.daemon_threads = True
    server.request_lock = threading.Lock()
    server.requests = []
    server_thread = threading.Thread(target=server.serve_forever, daemon=True)
    server_thread.start()

    try:
        with tempfile.TemporaryDirectory(prefix="ladybird-hub-hibernation-consumer-") as temporary:
            root = Path(temporary)
            profile = root / "profile"
            config = root / "config"
            profile.mkdir()
            config.mkdir()
            environment = os.environ.copy()
            environment["XDG_CONFIG_HOME"] = str(config)
            environment["QT_QPA_PLATFORM"] = environment.get("HUB_HIBERNATION_QPA_PLATFORM", "offscreen")
            environment["HUB_HIBERNATION_CONSUMER_BASE"] = f"http://127.0.0.1:{server.server_port}"
            process = subprocess.Popen(
                [sys.argv[1], "--disable-same-origin-tab-sharing", f"--profile-path={profile}"],
                env=environment,
                stdout=subprocess.PIPE,
                stderr=subprocess.STDOUT,
                text=True,
                bufsize=1,
                start_new_session=True,
            )
            timer = threading.Timer(150, lambda: terminate_owned_process_group(process))
            timer.start()
            durable_sources = []
            live_wakes = []
            output = []
            try:
                assert process.stdout
                for line in process.stdout:
                    print(line, end="", flush=True)
                    output.append(line)
                    if "HIBERNATION_CYCLE_1_DURABLE" in line or "HIBERNATION_CYCLE_2_DURABLE" in line:
                        source = verify_durable_terminal(profile, line)
                        durable_sources.append(source)
                        if len(durable_sources) == 2:
                            assert source[:2] == durable_sources[0][:2], "second cycle changed the exact logical tab identity"
                            assert source[2:4] == live_wakes[0], "cycle two source is not the exact renderer birth accepted by wake one"
                    elif "HIBERNATION_WAKE_1_LIVE" in line or "HIBERNATION_WAKE_2_LIVE" in line:
                        match = re.search(r"HIBERNATION_WAKE_(\d)_LIVE pid=(\d+)", line)
                        assert match, f"malformed wake marker: {line!r}"
                        pid = int(match.group(2))
                        ticks = process_start_ticks(pid)
                        assert ticks is not None, f"replacement renderer {pid} was not live after wake"
                        live = (pid, ticks)
                        wake_number = int(match.group(1))
                        source = durable_sources[wake_number - 1]
                        assert live != source[2:4], f"wake {wake_number} did not use a new process birth"
                        live_wakes.append(live)
                return_code = process.wait(timeout=5)
            finally:
                timer.cancel()
                terminate_owned_process_group(process)

            text = "".join(output)
            assert return_code == 0, f"Hub hibernation consumer exited {return_code}"
            isolation = re.search(r"HIBERNATION_PROCESS_ISOLATION active_pid=(\d+) candidate_pid=(\d+)", text)
            assert isolation and isolation.group(1) != isolation.group(2), "positive fixture did not isolate its same-origin pages"
            assert len(durable_sources) == 2 and len(live_wakes) == 2, (durable_sources, live_wakes)
            assert durable_sources[0][4] != durable_sources[1][4], "the two successful release operations reused a child identity"
            assert "hibernation-seen:v1" in text and "hibernation-seen:v2" in text
            with server.request_lock:
                requests = Counter(server.requests)
            assert requests["/hibernation-live"] == 3, f"expected initial GET plus two wake GETs, got {requests}"
            assert requests["/a"] == 1 and set(requests) == {"/a", "/hibernation-live"}, requests
            print("PASS: two native Hub releases reached exact terminal process births; each activation restored storage before the first script.")
    finally:
        server.shutdown()
        server.server_close()
        server_thread.join(timeout=2)


if __name__ == "__main__":
    main()
