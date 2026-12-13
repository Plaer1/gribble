#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause

import http.server
import json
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
            first_pending_get = self.path == "/pending-get" and self.server.requests.count(self.path) == 1
            if self.path == "/hibernation-live":
                self.server.hibernation_request_headers.append({
                    name.lower(): value
                    for name, value in self.headers.items()
                    if name.lower() in ("sec-fetch-site", "sec-fetch-user", "referer")
                })
            fail_hibernation_request = self.path == "/hibernation-live" and self.server.fail_next_hibernation
            if fail_hibernation_request:
                self.server.fail_next_hibernation = False
                self.server.error_body_responses += 1
        if first_pending_get:
            self.server.pending_get_started.set()
            self.connection.settimeout(30)
            try:
                self.server.pending_get_cancelled = self.connection.recv(1) == b""
            except ConnectionResetError:
                self.server.pending_get_cancelled = True
            except TimeoutError:
                pass
            finally:
                self.server.pending_get_finished.set()
            return
        if fail_hibernation_request and not self.server.failure_response_release.wait(timeout=10):
            with self.server.request_lock:
                self.server.failure_response_timed_out = True
        status = 200
        if self.path == "/a":
            title, body = "Active hibernation fixture tab", "<p>Keep this tab current while the candidate sleeps.</p>"
        elif self.path == "/pending-get":
            title, body = "Awake pending GET", "<p>Restored.</p>"
        elif self.path == "/favicon.ico":
            payload = b"not found"
            with self.server.request_lock:
                self.server.responses.append((self.path, 404))
                self.server.favicon_error_body_bytes += len(payload)
            self.send_response(404)
            self.send_header("Content-Type", "text/plain")
            self.send_header("Content-Length", str(len(payload)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(payload)
            return
        elif self.path == "/hibernation-live":
            if fail_hibernation_request:
                status = 500
                title = "Controlled wake error"
                body = "<script>document.title='hibernation-error-body-executed'</script>"
            else:
                title = "Hibernation storage consumer"
                body = """<link rel="icon" href="data:,"><script>
                    const value = sessionStorage.getItem('hibernation-live-state');
                    document.title = 'hibernation-seen:' + (value ?? 'MISSING');
                    const nextValue = value === null ? 'v1' : value === 'v1' ? 'v2' : value === 'v2' ? 'v3' : 'unexpected';
                    sessionStorage.setItem('hibernation-live-state', nextValue);
                </script><p>Root-only safe loopback GET.</p>"""
        else:
            self.send_response(404)
            self.end_headers()
            return
        cache_control = "public, max-age=3600" if self.path == "/hibernation-live" and self.server.cacheable_hibernation_response else "no-store"
        with self.server.request_lock:
            self.server.responses.append((self.path, status))
            self.server.cache_control_responses.append((self.path, cache_control))
        payload = f"<!doctype html><meta charset=utf-8><title>{title}</title>{body}".encode()
        self.send_response(status)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Cache-Control", cache_control)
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


def candidate_snapshot(profile, tab_id, incarnation):
    database = profile / "data" / "HibernationJournal.db"
    connection = sqlite3.connect(f"file:{database}?mode=ro", uri=True, timeout=5)
    try:
        candidate = connection.execute(
            "SELECT * FROM HibernationCandidates WHERE tab_id=? AND incarnation=?",
            (tab_id, incarnation),
        ).fetchall()
        history = connection.execute(
            "SELECT e.entry_ordinal, e.step, e.url, e.document_state_namespace_id, e.document_state_local_id, e.navigation_api_id "
            "FROM SessionHistories AS h JOIN SessionEntries AS e ON e.history_id=h.id "
            "WHERE h.tab_id=? ORDER BY h.id, e.entry_ordinal",
            (tab_id,),
        ).fetchall()
    finally:
        connection.close()
    assert len(candidate) == 1, f"expected one retained exact candidate for tab {tab_id}, got {candidate!r}"
    return candidate[0], history


def candidate_is_absent(profile, tab_id, incarnation):
    database = profile / "data" / "HibernationJournal.db"
    connection = sqlite3.connect(f"file:{database}?mode=ro", uri=True, timeout=5)
    try:
        return connection.execute(
            "SELECT 1 FROM HibernationCandidates WHERE tab_id=? AND incarnation=?",
            (tab_id, incarnation),
        ).fetchone() is None
    finally:
        connection.close()


def launch_fixture(executable, profile, config, server_port, mode, extra_environment=None):
    environment = os.environ.copy()
    environment["XDG_CONFIG_HOME"] = str(config)
    environment["QT_QPA_PLATFORM"] = environment.get("HUB_HIBERNATION_QPA_PLATFORM", "offscreen")
    environment["HUB_HIBERNATION_CONSUMER_BASE"] = f"http://127.0.0.1:{server_port}"
    environment["HUB_HIBERNATION_MODE"] = mode
    if extra_environment:
        environment.update(extra_environment)
    return subprocess.Popen(
        [executable, f"--profile-path={profile}"],
        env=environment,
        stdin=subprocess.PIPE,
        stdout=subprocess.PIPE,
        stderr=subprocess.STDOUT,
        text=True,
        bufsize=1,
        start_new_session=True,
    )


def consume_fixture(process, on_line):
    output = []
    timer = threading.Timer(150, lambda: terminate_owned_process_group(process))
    timer.start()
    try:
        assert process.stdout
        for line in process.stdout:
            print(line, end="", flush=True)
            output.append(line)
            on_line(line, process)
        return_code = process.wait(timeout=5)
    finally:
        timer.cancel()
        cleanup = terminate_owned_process_group(process)
    return return_code, "".join(output), cleanup


def request_snapshot(server):
    with server.request_lock:
        return list(server.responses), list(server.requests), server.error_body_responses, server.failure_response_timed_out


def run_restart_mode(executable, profile, config, server):
    source_markers = []
    source_candidate = []
    source_output = []
    source = launch_fixture(executable, profile, config, server.server_port, "restart-source")

    def on_source_line(line, process):
        source_output.append(line)
        if "HIBERNATION_CYCLE_1_DURABLE" in line:
            expected_url = f"http://127.0.0.1:{server.server_port}/hibernation-live"
            source_markers.append(verify_durable_terminal(profile, line, expected_url))
            source_candidate.append(candidate_snapshot(profile, source_markers[0][0], source_markers[0][1]))

    source_exit, source_text, source_cleanup = consume_fixture(source, on_source_line)
    assert source_exit == 0, f"restart-source browser exited {source_exit}"
    assert "HIBERNATION_RESTART_SOURCE_READY" in source_text
    assert len(source_markers) == len(source_candidate) == 1
    tab_id, incarnation = source_markers[0][:2]
    candidate_before = source_candidate[0]
    rows, requests, errors, failure_wait_timed_out = request_snapshot(server)
    assert not failure_wait_timed_out
    assert Counter(requests)["/hibernation-live"] == 1, f"unexpected candidate navigation before restart wake: {requests}"
    assert candidate_before[0][11] == 1, "restart source did not leave a durably Hibernated candidate"

    dormant = []
    wake_pids = []
    wake = launch_fixture(executable, profile, config, server.server_port, "restart-wake", {
        "HUB_HIBERNATION_EXPECTED_TAB": str(tab_id),
        "HUB_HIBERNATION_EXPECTED_INCARNATION": incarnation,
    })

    def on_wake_line(line, process):
        if "HIBERNATION_RESTART_DORMANT" in line:
            match = re.search(r"HIBERNATION_RESTART_DORMANT tab=(\d+) incarnation=(\S+)", line)
            assert match and int(match.group(1)) == tab_id and match.group(2) == incarnation, line
            assert candidate_snapshot(profile, tab_id, incarnation) == candidate_before, "restart changed the exact dormant candidate payload/history"
            _, current_requests, _, _ = request_snapshot(server)
            assert Counter(current_requests)["/hibernation-live"] == 1, "candidate URL was fetched before explicit selection after restart"
            assert process.stdin
            process.stdin.write("A\n")
            process.stdin.flush()
            dormant.append(True)
        if "HIBERNATION_RESTART_WAKE_LIVE" in line:
            match = re.search(r"HIBERNATION_RESTART_WAKE_LIVE pid=(\d+)", line)
            assert match, line
            pid = int(match.group(1))
            ticks = process_start_ticks(pid)
            assert ticks is not None
            wake_pids.append((pid, ticks))

    wake_exit, wake_text, wake_cleanup = consume_fixture(wake, on_wake_line)
    assert wake_exit == 0, f"restart-wake browser exited {wake_exit}"
    assert dormant and wake_pids and "HIBERNATION_RESTART_TITLE hibernation-seen:v1" in wake_text
    assert candidate_is_absent(profile, tab_id, incarnation), "successful restart wake did not consume the candidate"
    rows, requests, errors, failure_wait_timed_out = request_snapshot(server)
    assert not failure_wait_timed_out
    assert Counter(requests)["/hibernation-live"] == 2, f"restart fetched candidate URL other than once on selection: {requests}"
    assert set(requests) == {"/a", "/hibernation-live", "/favicon.ico"} and errors == 0
    assert Counter(requests)["/favicon.ico"] >= 1 and server.favicon_error_body_bytes > 0
    assert not source_cleanup["process_group_alive"] and not wake_cleanup["process_group_alive"]
    print(json.dumps({"mode": "restart", "source_exit": source_exit, "wake_exit": wake_exit, "requests": requests, "durable_candidate": True, "cleanup": [source_cleanup, wake_cleanup]}, sort_keys=True), flush=True)
    print("PASS: exact dormant candidate survived a clean process restart and restored storage before its first script.")


def run_http_failure_mode(executable, profile, config, server):
    source_markers = []
    candidate_before = []
    failed_birth = []
    retry_live = []
    process = launch_fixture(executable, profile, config, server.server_port, "http-failure")

    def on_line(line, child):
        if "HIBERNATION_CYCLE_1_DURABLE" in line:
            expected_url = f"http://127.0.0.1:{server.server_port}/hibernation-live"
            source_markers.append(verify_durable_terminal(profile, line, expected_url))
            candidate_before.append(candidate_snapshot(profile, source_markers[0][0], source_markers[0][1]))
        elif "HIBERNATION_HTTP_FAILURE_ARM_WAIT" in line:
            with server.request_lock:
                server.fail_next_hibernation = True
                server.failure_response_timed_out = False
                server.failure_response_release.clear()
            assert child.stdin
            child.stdin.write("F\n")
            child.stdin.flush()
        elif "HIBERNATION_FAILURE_WAKE_CHILD" in line:
            match = re.search(r"HIBERNATION_FAILURE_WAKE_CHILD pid=(\d+)", line)
            assert match, line
            pid = int(match.group(1))
            ticks = process_start_ticks(pid)
            assert ticks is not None, f"failed wake process {pid} was not live when selected"
            failed_birth.append((pid, ticks))
            server.failure_response_release.set()
        elif "HIBERNATION_RETRY_READY" in line:
            assert source_markers and candidate_before and failed_birth
            match = re.search(r"HIBERNATION_RETRY_READY tab=(\d+) incarnation=(\S+) failed_pid=(\d+)", line)
            assert match and int(match.group(1)) == source_markers[0][0] and match.group(2) == source_markers[0][1]
            assert int(match.group(3)) == failed_birth[0][0], "retry proof refers to a different provisional child"
            assert candidate_snapshot(profile, source_markers[0][0], source_markers[0][1]) == candidate_before[0], "failed wake changed the retained candidate payload/history"
            current_ticks = process_start_ticks(failed_birth[0][0])
            assert current_ticks != failed_birth[0][1], "failed provisional renderer birth is not terminal before Retry Restore"
            _, _, error_bodies, failure_wait_timed_out = request_snapshot(server)
            assert error_bodies == 1, "the controlled HTTP 500 response was not consumed exactly once"
            assert not failure_wait_timed_out, "the HTTP 500 response hold expired before the renderer birth was captured"
            assert child.stdin
            child.stdin.write("R\n")
            child.stdin.flush()
        elif "HIBERNATION_FAILURE_RETRY_LIVE" in line:
            match = re.search(r"HIBERNATION_FAILURE_RETRY_LIVE pid=(\d+)", line)
            assert match, line
            pid = int(match.group(1))
            ticks = process_start_ticks(pid)
            assert ticks is not None and (pid, ticks) != failed_birth[0]
            retry_live.append((pid, ticks))

    try:
        exit_code, text, cleanup = consume_fixture(process, on_line)
    finally:
        server.failure_response_release.set()
    assert exit_code == 0, f"HTTP-failure/retry browser exited {exit_code}"
    assert source_markers and candidate_before and failed_birth and retry_live
    assert "HIBERNATION_FAILURE_RETRY_TITLE hibernation-seen:v1" in text
    assert "hibernation-error-body-executed" not in text
    assert candidate_is_absent(profile, source_markers[0][0], source_markers[0][1]), "successful explicit retry did not consume the retained candidate"
    responses, requests, error_bodies, failure_wait_timed_out = request_snapshot(server)
    assert not failure_wait_timed_out, "the controlled HTTP 500 response hold expired before renderer birth capture"
    live_statuses = [status for path, status in responses if path == "/hibernation-live"]
    assert live_statuses == [200, 500, 200], f"expected initial success, one controlled 500, and successful retry: {live_statuses}"
    assert Counter(requests)["/hibernation-live"] == 3 and Counter(requests)["/a"] == 1
    assert set(requests) == {"/a", "/hibernation-live", "/favicon.ico"}
    assert Counter(requests)["/favicon.ico"] >= 1 and server.favicon_error_body_bytes > 0
    assert error_bodies == 1 and not cleanup["process_group_alive"]
    print(json.dumps({"mode": "http-failure", "exit": exit_code, "responses": responses, "requests": requests, "failed_birth": failed_birth, "retry_live": retry_live, "cleanup": cleanup}, sort_keys=True), flush=True)
    print("PASS: HTTP 500 body did not run, exact candidate survived until explicit Retry Restore, and original storage was restored.")


def verify_durable_terminal(profile, marker, expected_url):
    match = re.search(
        r"HIBERNATION_CYCLE_(\d)_DURABLE tab=(\d+) incarnation=(\S+) source_pid=(\d+) ui_epoch=(\d+)",
        marker,
    )
    assert match, f"malformed Hub hibernation marker: {marker!r}"
    cycle, tab_id, incarnation, reported_pid, ui_epoch = match.groups()
    assert int(ui_epoch) > 0, f"cycle {cycle} lacks its captured local UI epoch"
    assert re.fullmatch(r"[0-9a-f]{32}", incarnation), "candidate incarnation is not the full persisted identity"
    database = profile / "data" / "HibernationJournal.db"
    assert database.is_file(), f"Hub journal was not created: {database}"
    connection = sqlite3.connect(f"file:{database}?mode=ro", uri=True, timeout=5)
    try:
        rows = connection.execute(
            "SELECT source_boot_id, source_pid, source_start_time_ticks, source_child_id, source_pidfs_inode, source_page_id, phase, source_generation, target_generation, operation_nonce, history_current_used_step_index "
            "FROM HibernationCandidates WHERE tab_id=? AND incarnation=?",
            (int(tab_id), incarnation),
        ).fetchall()
        entries = connection.execute(
            "SELECT e.entry_ordinal, e.step, e.url, e.document_state_namespace_id, e.document_state_local_id, e.navigation_api_id "
            "FROM SessionHistories AS h "
            "JOIN SessionEntries AS e ON e.history_id=h.id WHERE h.tab_id=? ORDER BY h.id, e.entry_ordinal",
            (int(tab_id),),
        ).fetchall()
    finally:
        connection.close()
    assert len(rows) == 1, f"expected the exact candidate row after cycle {cycle}, got {rows!r}"
    boot_id, pid, start_ticks, child_id, pidfs_inode, source_page_id, phase, stored_source_generation, target_generation, operation_nonce, current_used_step_index = rows[0]
    assert pid == int(reported_pid), f"UI and Hub disagree on cycle {cycle} source PID: {reported_pid} vs {pid}"
    assert phase == 1, f"cycle {cycle} row is not durably Hibernated (phase={phase})"
    assert stored_source_generation > 0 and target_generation == stored_source_generation + 1
    assert operation_nonce > 0, "journal lacks the exact Hub operation nonce"
    assert child_id > 0 and pidfs_inode and boot_id and start_ticks > 0, "journal lacks exact source-process birth identity"
    assert source_page_id > 0, "journal lacks the exact source page identity"
    assert current_used_step_index == 0 and len(entries) == 1
    entry_ordinal, entry_step, entry_url, document_namespace_id, document_local_id, navigation_api_id = entries[0]
    assert entry_ordinal == 0 and entry_step == 0 and entry_url == expected_url, "saved history entry does not match the exact source document"
    assert document_namespace_id > 0 and document_local_id > 0 and navigation_api_id, "saved history entry lacks its exact identity"
    assert process_start_ticks(pid) != start_ticks, f"exact renderer birth is still running after cycle {cycle}"
    entry_identity = (document_namespace_id, document_local_id, navigation_api_id)
    return (int(tab_id), incarnation, pid, start_ticks, child_id, stored_source_generation, target_generation, operation_nonce, source_page_id, boot_id, pidfs_inode, ui_epoch, entry_identity)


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
    try:
        os.killpg(process.pid, 0)
        group_alive = True
    except ProcessLookupError:
        group_alive = False
    return {"exit": process.returncode, "process_group_alive": group_alive}


def main():
    if len(sys.argv) not in (2, 3):
        raise SystemExit(f"Usage: {Path(sys.argv[0]).name} TestHubHibernationConsumer [loading|restart|http-failure|reload-capture|reload-capture-bypass]")
    mode = sys.argv[2] if len(sys.argv) == 3 else "cycles"
    if mode not in ("cycles", "loading", "restart", "http-failure", "reload-capture", "reload-capture-bypass"):
        raise SystemExit(f"Unknown hibernation fixture mode: {mode}")
    if not Path("/proc/self/stat").is_file():
        raise SystemExit("The exact Linux process-birth proof requires /proc")

    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    server.daemon_threads = True
    server.request_lock = threading.Lock()
    server.pending_get_started = threading.Event()
    server.pending_get_finished = threading.Event()
    server.pending_get_cancelled = False
    server.requests = []
    server.hibernation_request_headers = []
    server.responses = []
    server.fail_next_hibernation = False
    server.error_body_responses = 0
    server.failure_response_release = threading.Event()
    server.failure_response_release.set()
    server.failure_response_timed_out = False
    server.favicon_error_body_bytes = 0
    server.cacheable_hibernation_response = mode in ("reload-capture", "reload-capture-bypass")
    server.cache_control_responses = []
    server_thread = threading.Thread(target=server.serve_forever, daemon=True)
    server_thread.start()

    try:
        with tempfile.TemporaryDirectory(prefix="ladybird-hub-hibernation-consumer-") as temporary:
            root = Path(temporary)
            profile = root / "profile"
            config = root / "config"
            (profile / "config").mkdir(parents=True)
            (profile / "config" / "Settings.json").write_text(json.dumps({"tabs": {"tabProcesses": "perTab"}}))
            config.mkdir()
            environment = os.environ.copy()
            environment["XDG_CONFIG_HOME"] = str(config)
            environment["QT_QPA_PLATFORM"] = environment.get("HUB_HIBERNATION_QPA_PLATFORM", "offscreen")
            environment["HUB_HIBERNATION_CONSUMER_BASE"] = f"http://127.0.0.1:{server.server_port}"
            if mode in ("reload-capture", "reload-capture-bypass"):
                environment["HUB_HIBERNATION_MODE"] = mode
            if mode == "loading":
                process = launch_fixture(sys.argv[1], profile, config, server.server_port, mode)

                def acknowledge_first_get(line, child):
                    if line.startswith("HIBERNATION_WAIT_FOR_PENDING_GET"):
                        assert server.pending_get_started.wait(10)
                        child.stdin.write("A\n")
                        child.stdin.flush()

                exit_code, output, _ = consume_fixture(process, acknowledge_first_get)
                assert exit_code == 0 and "PASS: manual background hibernation" in output
                assert server.pending_get_finished.wait(5) and server.pending_get_cancelled
                assert Counter(server.requests)["/pending-get"] == 2
                return
            if mode == "restart":
                run_restart_mode(sys.argv[1], profile, config, server)
                return
            if mode == "http-failure":
                run_http_failure_mode(sys.argv[1], profile, config, server)
                return
            process = subprocess.Popen(
                [sys.argv[1], f"--profile-path={profile}"],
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
            cleanup_observations = {}
            phase_request_receipts = []
            def record_phase_request_count(phase):
                with server.request_lock:
                    phase_request_receipts.append({
                        "phase": phase,
                        "candidate_gets": sum(path == "/hibernation-live" for path in server.requests),
                        "candidate_responses": sum(path == "/hibernation-live" for path, _ in server.responses),
                    })
            try:
                assert process.stdout
                for line in process.stdout:
                    print(line, end="", flush=True)
                    output.append(line)
                    if "HIBERNATION_PROCESS_ISOLATION" in line:
                        record_phase_request_count("initial_document")
                    elif "HIBERNATION_UI_RELOAD_DONE" in line:
                        record_phase_request_count("browser_reload")
                    elif "HIBERNATION_WAKE_1_TITLE" in line:
                        record_phase_request_count("wake_one")
                    elif "HIBERNATION_WAKE_2_TITLE" in line:
                        record_phase_request_count("wake_two")
                    if "HIBERNATION_CYCLE_1_DURABLE" in line or "HIBERNATION_CYCLE_2_DURABLE" in line:
                        expected_url = f"http://127.0.0.1:{server.server_port}/hibernation-live"
                        source = verify_durable_terminal(profile, line, expected_url)
                        durable_sources.append(source)
                        if len(durable_sources) == 2:
                            assert source[:2] == durable_sources[0][:2], "second cycle changed the exact logical tab identity"
                            assert source[2:4] == live_wakes[0], "cycle two source is not the exact renderer birth accepted by wake one"
                            assert source[4] != durable_sources[0][4], "the two release operations reused a child identity"
                            assert source[7] != durable_sources[0][7], "the two Hub operations reused an operation nonce"
                            assert source[8] != durable_sources[0][8], "the two releases reused a source page identity"
                            assert source[12][:2] != durable_sources[0][12][:2], "cycle two did not use the fresh canonical document-state identity created by history restoration"
                            assert source[12][2] == durable_sources[0][12][2], "cycle two changed the stable history-entry Navigation API ID"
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
                cleanup_observations = terminate_owned_process_group(process)
                with server.request_lock:
                    request_counts = dict(Counter(server.requests))
                print(json.dumps({
                    "pid": process.pid,
                    "exit": process.returncode,
                    "requests": request_counts,
                    "cache_control_responses": [entry for entry in server.cache_control_responses if entry[0] == "/hibernation-live"],
                    "navigation_headers": server.hibernation_request_headers,
                    "phase_request_receipts": phase_request_receipts,
                    "durable_sources": durable_sources,
                    "live_wakes": live_wakes,
                    "cleanup_observations": cleanup_observations,
                }, sort_keys=True), flush=True)

            text = "".join(output)
            assert return_code == 0, f"Hub hibernation consumer exited {return_code}"
            isolation = re.search(r"HIBERNATION_PROCESS_ISOLATION active_pid=(\d+) candidate_pid=(\d+)", text)
            assert isolation and isolation.group(1) != isolation.group(2), "positive fixture did not isolate its same-origin pages"
            assert len(durable_sources) == 2 and len(live_wakes) == 2, (durable_sources, live_wakes)
            if mode in ("reload-capture", "reload-capture-bypass"):
                assert "HIBERNATION_UI_RELOAD_DONE" in text, "browser-initiated reload did not complete before capture"
                assert "hibernation-seen:v2" in text and "hibernation-seen:v3" in text
            else:
                assert "hibernation-seen:v1" in text and "hibernation-seen:v2" in text
            with server.request_lock:
                requests = Counter(server.requests)
                cache_control_responses = list(server.cache_control_responses)
                hibernation_statuses = [status for path, status in server.responses if path == "/hibernation-live"]
                navigation_headers = list(server.hibernation_request_headers)
            if mode in ("reload-capture", "reload-capture-bypass"):
                phase_counts = {receipt["phase"]: receipt["candidate_gets"] for receipt in phase_request_receipts}
                phase_responses = {receipt["phase"]: receipt["candidate_responses"] for receipt in phase_request_receipts}
                assert phase_counts.get("initial_document") == 1, phase_request_receipts
                assert phase_counts.get("browser_reload") == 2, f"native NoCache/Reload operation did not reach the HTTP server: {phase_request_receipts}"
                assert phase_responses.get("browser_reload") == 2, f"browser reload did not receive its network response before script completion: {phase_request_receipts}"
                previous_count = 2
                for phase in ("wake_one", "wake_two"):
                    current_count = phase_counts.get(phase)
                    assert current_count in (previous_count, previous_count + 1), f"{phase} produced an unexpected number of network requests: {phase_request_receipts}"
                    assert phase_responses.get(phase) == current_count, f"{phase} network response count did not settle before author script: {phase_request_receipts}"
                    previous_count = current_count
                expected_candidate_gets = previous_count
                assert requests["/hibernation-live"] == expected_candidate_gets, f"phase receipts disagree with request count: {phase_request_receipts}, {requests}"
            else:
                expected_candidate_gets = 3
                assert requests["/hibernation-live"] == expected_candidate_gets, f"expected initial and two wake GETs, got {requests}"
            assert hibernation_statuses == [200] * expected_candidate_gets, f"not every recorded network response returned its document: {hibernation_statuses}"
            assert requests["/a"] == 1 and set(requests) == {"/a", "/hibernation-live", "/favicon.ico"}, requests
            assert requests["/favicon.ico"] >= 1 and server.favicon_error_body_bytes > 0
            if mode in ("reload-capture", "reload-capture-bypass"):
                cacheable_responses = [header for path, header in cache_control_responses if path == "/hibernation-live"]
                assert len(cacheable_responses) == expected_candidate_gets and all(header == "public, max-age=3600" for header in cacheable_responses), cacheable_responses
                assert len(navigation_headers) == expected_candidate_gets and navigation_headers[1].get("sec-fetch-site") == "none" and "referer" not in navigation_headers[1], navigation_headers
                print(f"PASS: native UI reload ({mode}) issued a fresh cache-revalidating GET with native Sec-Fetch/referrer metadata; subsequent storage-restoring wakes may use their fresh HTTP cache entries.")
            else:
                print("PASS: two native Hub releases reached exact terminal process births; each activation restored storage before the first script.")
    finally:
        server.shutdown()
        server.server_close()
        server_thread.join(timeout=2)


if __name__ == "__main__":
    main()
