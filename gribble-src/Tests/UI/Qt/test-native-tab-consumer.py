#!/usr/bin/env python3

"""Run the native tab consumer fixture with an owned loopback server/profile."""

import collections
import http.server
import json
import os
import signal
import sqlite3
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
        elif self.path.startswith("/window-tile/"):
            title = "Window tile " + self.path.rsplit("/", 1)[1]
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



def read_process_rss_kib(pid):
    try:
        with open(f"/proc/{pid}/status", encoding="ascii") as status:
            for line in status:
                if line.startswith("VmRSS:"):
                    return int(line.split()[1])
    except (FileNotFoundError, ProcessLookupError, PermissionError, ValueError):
        return None
    return None


def read_process_comm(pid):
    try:
        return Path(f"/proc/{pid}/comm").read_text(encoding="ascii").strip()
    except OSError:
        return "unknown"


def process_tree_sample(root_pid):
    pending = [root_pid]
    seen = set()
    processes = []
    while pending:
        pid = pending.pop()
        if pid in seen:
            continue
        seen.add(pid)
        rss_kib = read_process_rss_kib(pid)
        if rss_kib is not None:
            processes.append({"pid": pid, "comm": read_process_comm(pid), "rss_kib": rss_kib})
        try:
            task_dirs = list(Path(f"/proc/{pid}/task").iterdir())
        except OSError:
            continue
        for task_dir in task_dirs:
            try:
                child_ids = (task_dir / "children").read_text(encoding="ascii").split()
            except OSError:
                continue
            pending.extend(int(child) for child in child_ids)
    processes.sort(key=lambda item: item["pid"])
    ui = next((item for item in processes if item["pid"] == root_pid), None)
    children = [item for item in processes if item["pid"] != root_pid]
    return {
        "timestamp_ns": time.time_ns(),
        "ui_rss_kib": None if ui is None else ui["rss_kib"],
        "children_rss_kib": sum(item["rss_kib"] for item in children),
        "processes": processes,
    }


def marker_timestamp_ns(stdout, marker):
    prefix = marker + " timestamp_ns="
    for line in stdout.splitlines():
        if line.startswith(prefix):
            try:
                return int(line[len(prefix):])
            except ValueError:
                return None
    return None


def summarize_memory(stdout, samples):
    pre_import_ns = marker_timestamp_ns(stdout, "NATIVE_TAB_IMPORT_MEMORY pre-import")
    settled_ns = marker_timestamp_ns(stdout, "NATIVE_TAB_IMPORT_MEMORY settled")
    interaction_start_ns = marker_timestamp_ns(stdout, "NATIVE_TAB_INTERACTION_MEMORY baseline")
    interaction_end_ns = marker_timestamp_ns(stdout, "NATIVE_TAB_INTERACTION_MEMORY end")
    import_samples = []
    if pre_import_ns is not None and settled_ns is not None:
        import_samples = [sample for sample in samples if pre_import_ns <= sample["timestamp_ns"] <= settled_ns]
    before_import = [sample for sample in samples if pre_import_ns is not None and sample["timestamp_ns"] <= pre_import_ns]
    interaction_samples = [sample for sample in samples if interaction_start_ns is not None and interaction_end_ns is not None and interaction_start_ns <= sample["timestamp_ns"] <= interaction_end_ns]

    result = {
        "available": False,
        "sample_count": len(samples),
        "pre_import_marker_ns": pre_import_ns,
        "settled_marker_ns": settled_ns,
        "import_interval_sample_count": len(import_samples),
        "interaction_interval_sample_count": len(interaction_samples),
        "interaction_memory_available": bool(interaction_samples),
        "active_http_load_during_interactions": False,
        "http_load_note": "The fixture completes its loopback page loads before the interaction interval.",
    }
    if pre_import_ns is None or settled_ns is None or settled_ns < pre_import_ns:
        result["unavailable_reason"] = "Missing or invalid pre-import/settled markers."
        return result
    if not before_import or not import_samples:
        result["unavailable_reason"] = "Sampler did not bracket and sample the import interval."
        return result

    baseline = max(before_import, key=lambda sample: sample["timestamp_ns"])
    # Use the final sample no later than the settled marker. The native fixture
    # can exit immediately after that marker, so requiring a later poll would
    # turn a valid measured run into a sampler scheduling race.
    post_import = max(import_samples, key=lambda sample: sample["timestamp_ns"])
    peak_ui = max(import_samples, key=lambda sample: sample["ui_rss_kib"] or 0)
    peak_children = max(import_samples, key=lambda sample: sample["children_rss_kib"])
    peak_total = max(import_samples, key=lambda sample: (sample["ui_rss_kib"] or 0) + sample["children_rss_kib"])
    result.update({
        "available": baseline["ui_rss_kib"] is not None and post_import["ui_rss_kib"] is not None,
        "baseline": baseline,
        "post_import_settled": post_import,
        "baseline_sample_age_ns_at_import_start": pre_import_ns - baseline["timestamp_ns"],
        "post_import_sample_age_ns_at_settle": settled_ns - post_import["timestamp_ns"],
        "peak_ui_during_import": peak_ui,
        "peak_recursive_children_during_import": peak_children,
        "peak_combined_during_import": peak_total,
        "baseline_to_peak_ui_delta_kib": None if baseline["ui_rss_kib"] is None else peak_ui["ui_rss_kib"] - baseline["ui_rss_kib"],
        "baseline_to_peak_children_delta_kib": peak_children["children_rss_kib"] - baseline["children_rss_kib"],
        "baseline_to_peak_combined_delta_kib": None if baseline["ui_rss_kib"] is None else (peak_total["ui_rss_kib"] + peak_total["children_rss_kib"]) - (baseline["ui_rss_kib"] + baseline["children_rss_kib"]),
    })
    if not result["available"]:
        result["unavailable_reason"] = "UI RSS was missing from the baseline or settled sample."
    return result

def main():
    if len(sys.argv) not in (2, 3) or (len(sys.argv) == 3 and sys.argv[2] not in ("baseline", "phases", "stack-close-scope", "window-recovery")):
        raise SystemExit(f"Usage: {Path(sys.argv[0]).name} TestNativeTabConsumer [baseline|phases|stack-close-scope|window-recovery]")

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
            measure_ui = selected_mode == "phases" and mode == "bulk-background" and os.environ.get("NATIVE_TAB_FIXTURE_MEASURE_UI") == "1"
            environment.pop("NATIVE_TAB_FIXTURE_MEASURE_UI", None)
            if measure_ui:
                if environment.get("QT_QPA_PLATFORM") != "xcb":
                    raise AssertionError("30-interaction measurement requires the caller's owned X11 display with NATIVE_TAB_FIXTURE_QPA_PLATFORM=xcb")
                environment["NATIVE_TAB_FIXTURE_MEASURE_UI"] = "1"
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
            rss_samples = []
            sampler_stop = threading.Event()
            sampler_thread = None
            if measure_ui:
                def sample_owned_tree():
                    while not sampler_stop.is_set():
                        rss_samples.append(process_tree_sample(process.pid))
                        sampler_stop.wait(0.01)
                sampler_thread = threading.Thread(target=sample_owned_tree, daemon=True)
                sampler_thread.start()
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
                sampler_stop.set()
                if sampler_thread is not None:
                    sampler_thread.join(timeout=2)

            with server.request_lock:
                requests = list(server.requests[request_start:])
            receipt = {
                "mode": mode,
                "pid": process.pid,
                "exit": process.returncode,
                "requests": requests,
            }
            if measure_ui:
                receipt["memory"] = summarize_memory(stdout, rss_samples)
            print(json.dumps(receipt, sort_keys=True), flush=True)
            if stdout:
                print(stdout, end="")
            if stderr:
                print(stderr, file=sys.stderr, end="")
            if timed_out:
                raise AssertionError(f"native tab fixture mode {mode} exceeded 100 seconds; owned process group was terminated")
            assert process.returncode == 0, f"native tab fixture mode {mode} exited {process.returncode}"
            if measure_ui:
                interaction_lines = [line for line in stdout.splitlines() if line.startswith("[native-tab-ui-interaction]")]
                assert len(interaction_lines) == 30, f"expected 30 measured native stack interactions, got {len(interaction_lines)}"
                assert "PASS: 30 visible native stack-list wheel interactions" in stdout, "native interaction checks did not report PASS"
                memory = receipt["memory"]
                if memory["available"]:
                    assert "children_rss_kib" in memory["baseline"] and "children_rss_kib" in memory["peak_recursive_children_during_import"]
                else:
                    print(f"RSS measurement unavailable (fixture assertions still passed): {memory}", flush=True)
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

        if selected_mode == "window-recovery":
            with tempfile.TemporaryDirectory(prefix="gribble-window-recovery-") as directory:
                root = Path(directory)
                profile, recovered, config = root / "seed", root / "copy", root / "config"
                for path in (profile, recovered, config):
                    path.mkdir()
                seeded, _ = run_process(profile, config, "window-seed")
                assert "PASS: created two windows" in seeded
                source = next(profile.rglob("Sessions.db"))
                target = recovered / source.relative_to(profile)
                target.parent.mkdir(parents=True, exist_ok=True)
                with sqlite3.connect(source) as original, sqlite3.connect(target) as copied:
                    original.backup(copied)
                    copied.execute("UPDATE SessionLifecycle SET clean_exit=0, consecutive_unclean_exits=0, restart=0 WHERE id=1")
                restored, _ = run_process(recovered, config, "window-restore")
                assert "PASS: restored two windows" in restored
            return

        if selected_mode == "stack-close-scope":
            stdout, requests = fresh_profile_case("stack-close-scope")
            assert "PASS: closing the active tail child kept selection and the secondary strip within its sibling stack." in stdout
            assert requests == ["/start"], f"stack close fixture caused unexpected network traffic: {requests}"
            print("PASS: active tail-child close kept same-stack selection; following root remained untouched.")
        elif selected_mode == "baseline":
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
