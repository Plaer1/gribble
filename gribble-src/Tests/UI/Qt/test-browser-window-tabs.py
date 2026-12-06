#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

import os
import json
import gzip
import http.server
import ipaddress
import queue
import runpy
import shutil
import socket
import subprocess
import sys
import tempfile
import threading
import time
from urllib.parse import urlsplit
from pathlib import Path

restore_helpers = runpy.run_path(str(Path(__file__).parents[2] / "LibWebView" / "test-qt-tab-session-restore.py"), run_name="qt_tab_restore_helpers")
BackgroundRequestServer = restore_helpers["BackgroundRequestServer"]
prepare_profile = restore_helpers["prepare_profile"]
request_handler = restore_helpers["BackgroundRequestHandler"]
original_get = request_handler.do_GET


class DualStackBackgroundRequestServer(BackgroundRequestServer):
    address_family = socket.AF_INET6

    def server_bind(self):
        self.socket.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_V6ONLY, 0)
        super().server_bind()

    def verify_request(self, request, client_address):
        try:
            peer = ipaddress.ip_address(client_address[0].split("%", 1)[0])
        except ValueError:
            return False
        if isinstance(peer, ipaddress.IPv6Address) and peer.ipv4_mapped is not None:
            peer = peer.ipv4_mapped
        return peer.is_loopback

    def __init__(self):
        http.server.ThreadingHTTPServer.__init__(self, ("::", 0), request_handler)
        self._lock = threading.Lock()
        self.background_requests = []


def record_import_requests(self):
    if self.path == "/site-customization/page":
        self.server.record_background_request((self.path, self.headers.get("Host")))
        body = b"""<!doctype html><meta charset=utf-8><body><div id=site-probe>probe</div>
<script>
addEventListener('DOMContentLoaded', () => {
    const started = Date.now();
    const report = () => {
        const script = document.documentElement.dataset.siteOverrideScript ? 'ran' : 'absent';
        const color = getComputedStyle(document.querySelector('#site-probe')).color;
        document.title = `site-ready:${location.hostname}:${script}:${color}`;
        if (Date.now() - started < 3000 && color === 'rgba(0, 0, 0, 0)') setTimeout(report, 20);
    };
    report();
});
</script></body>"""
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)
        return
    if self.path.startswith("/hibernation-prepare/"):
        self.server.record_background_request((self.path, self.headers.get("Referer")))
        name = self.path.removeprefix("/hibernation-prepare/")
        if name not in ("clean", "form", "early"):
            raise AssertionError(f"unknown hibernation prepare route: {name}")
        filler = b"hibernation-scroll-content " * 400
        form = b"<form><input id=prepared-control value=unchanged></form>" if name in ("clean", "form") else b""
        body = b"<!doctype html><meta charset=utf-8><title>hibernation-" + name.encode() + b"-ready</title><body><main>" + filler + form + b"</main></body>"
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)
        return
    if self.path.startswith("/owned-nav/"):
        self.server.record_background_request((self.path, self.headers.get("Referer"), dict(self.headers.items())))
        name = self.path.removeprefix("/owned-nav/")

        def html_document(label, filler=0):
            start = f"BEGIN_{label}:".encode()
            end = f":END_{label}".encode()
            return (
                b"<!doctype html><meta charset=utf-8><title>pending</title>"
                + f"<script>addEventListener('DOMContentLoaded',()=>{{const s=document.body.textContent;document.title='owned:{label}:'+s.length+':'+s.slice(0,10)+':'+s.slice(-{len(end)})}})</script>".encode()
                + b"<body>"
                + start
                + b"x" * filler
                + end
                + b"</body>"
            )

        if name == "redirect":
            self.send_response(302)
            self.send_header("Location", "/owned-nav/final")
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            return
        if name == "redirect-cross":
            self.send_response(302)
            self.send_header("Location", f"http://localhost:{self.server.server_port}/owned-nav/final-cross")
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            return
        if name == "final":
            body = html_document("redirect-final", 120)
            status, content_type = 200, "text/html; charset=utf-8"
        elif name == "final-cross":
            body = html_document("cross-final", 120)
            status, content_type = 200, "text/html; charset=utf-8"
        elif name == "retry":
            count = sum(1 for hit in self.server.request_snapshot() if request_path(hit) == self.path)
            if count == 1:
                body, status, content_type = b"misdirected", 421, "text/plain"
            else:
                body, status, content_type = html_document("retry", 120), 200, "text/html; charset=utf-8"
        elif name == "empty":
            body, status, content_type = b"", 200, "text/html; charset=utf-8"
        elif name in ("204", "205"):
            body, status, content_type = b"", int(name), "text/html; charset=utf-8"
        elif name == "404":
            body, status, content_type = html_document("not-found", 80), 404, "text/html; charset=utf-8"
        elif name == "sandbox":
            body, status, content_type = html_document("sandbox", 80), 200, "text/html; charset=utf-8"
        elif name == "bootstrap":
            body = b"<!doctype html><title>bootstrap</title><script>document.cookie='owned=normal; SameSite=Lax';document.title='bootstrap-ready'</script>"
            status, content_type = 200, "text/html; charset=utf-8"
        elif name == "short":
            body, status, content_type = html_document("short", 8), 200, "text/html; charset=utf-8"
        elif name == "slow":
            body, status, content_type = html_document("slow", 4096), 200, "text/html; charset=utf-8"
        elif name == "large":
            body, status, content_type = html_document("large", 4096), 200, "text/html; charset=utf-8"
        elif name == "cache":
            body, status, content_type = html_document("cache", 9000), 200, "text/html; charset=utf-8"
        elif name == "script-target":
            body, status, content_type = html_document("script-target", 50), 200, "text/html; charset=utf-8"
        elif name == "private":
            body, status, content_type = html_document("private", 50), 200, "text/html; charset=utf-8"
        elif name in ("download-large", "download-short", "download-gzip"):
            if name == "download-short":
                body = b"short-download-" + b"s" * 498
                suggested_name = "owned-short.bin"
            elif name == "download-gzip":
                body = gzip.compress(b"A" * 513, mtime=0)
                suggested_name = "owned-gzip.bin"
            else:
                body = b"OWNED-DOWNLOAD-BEGIN" + bytes(range(256)) * 1024 + b"OWNED-DOWNLOAD-END"
                suggested_name = "owned-large.bin"
            if name == "download-large":
                # The navigation's native owner is observable before response classification transfers the body.
                time.sleep(0.12)
            self.send_response(200)
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("Content-Disposition", f'attachment; filename="{suggested_name}"')
            self.send_header("Content-Length", str(len(body)))
            if name == "download-gzip":
                self.send_header("Content-Encoding", "gzip")
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            if name == "download-large":
                try:
                    self.wfile.write(body[:512])
                    self.wfile.flush()
                    time.sleep(0.08)
                    self.wfile.write(body[512:4096])
                    self.wfile.flush()
                    time.sleep(0.08)
                    self.wfile.write(body[4096:])
                except OSError:
                    pass
            else:
                self.wfile.write(body)
            return
        else:
            raise AssertionError(f"unknown owned-navigation route: {name}")

        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Cache-Control", "max-age=3600" if name == "cache" else "no-store")
        if name == "cache":
            self.send_header("Content-Length", str(len(body)))
        if name == "sandbox":
            self.send_header("Content-Security-Policy", "sandbox allow-scripts")
        if name == "slow":
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            try:
                self.wfile.write(body[:512])
                self.wfile.flush()
                time.sleep(0.08)
                self.wfile.write(body[512:1500])
                self.wfile.flush()
                time.sleep(0.08)
                self.wfile.write(body[1500:])
            except OSError:
                pass
            return
        self.end_headers()
        if body:
            self.wfile.write(body)
        return
    if self.path in ("/imports/snapshot-success", "/imports/snapshot-abort"):
        self.server.record_background_request((self.path, self.headers.get("Referer")))
        time.sleep(1.5)
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        body = b"<!doctype html><title>Snapshot navigation committed</title>"
        try:
            self.wfile.write(body)
        except OSError:
            # The abort case deliberately stops the browser request before this delayed response.
            pass
        return
    if self.path.startswith("/imports/") or self.path == "/favicon.ico":
        self.server.record_background_request((self.path, self.headers.get("Referer")))
    original_get(self)


request_handler.do_GET = record_import_requests

TAB_COUNT = 3000
TIMEOUT_SECONDS = 240


def request_path(record):
    if isinstance(record, str):
        return record
    if isinstance(record, tuple) and record and isinstance(record[0], str):
        return record[0]
    raise TypeError(f"unexpected background request record: {record!r}")


def request_referer(record):
    if isinstance(record, str):
        return None
    if isinstance(record, tuple) and record and isinstance(record[0], str):
        return record[1] if len(record) > 1 else None
    raise TypeError(f"unexpected background request record: {record!r}")


assert request_path("/tabs/1") == "/tabs/1"
assert request_path(("/imports/example", "http://127.0.0.1/")) == "/imports/example"
assert request_path(("/favicon.ico", None)) == "/favicon.ico"
assert request_referer("/tabs/1") is None
assert request_referer(("/favicon.ico", "http://127.0.0.1/")) == "http://127.0.0.1/"


def run_case(harness_binary, seed_binary, server, mode, screenshot_root):
    with tempfile.TemporaryDirectory(prefix=f"ladybird-window-tabs-{mode}-") as temporary_directory:
        profile = Path(temporary_directory) / "profile"
        url_prefix = f"http://127.0.0.1:{server.server_port}/tabs/"
        harness_mode = os.environ.get("LADYBIRD_TAB_HARNESS_MODE")
        if harness_mode == "root-stack-transfer-scale-only":
            tab_count = 3_001
            seed_mode = "root-stack-scale"
        elif harness_mode == "bookmark-import-scale-only":
            tab_count = 2
            seed_mode = "flat"
        elif harness_mode == "hibernation-prepare-only":
            tab_count = 2
            seed_mode = "flat"
        elif harness_mode == "site-customization-only":
            tab_count = 2
            seed_mode = "flat"
        else:
            tab_count = 3 if harness_mode in ("window-transfer-only", "keyboard-collapse-restart-only", "keyboard-reorder-restart-only", "bulk-collapse-window-scope-only", "root-stack-transfer-restart-only", "stack-search-only") else (2 if harness_mode in ("owned-navigation-only", "private-dashboard-only", "temporary-dynamic-rules-only", "customization-menu-only", "private-google-identity-import-only", "copy-stack-urls-only", "keyboard-context-menu-only", "keyboard-reorder-only") else TAB_COUNT)
            seed_mode = mode
        prepare_profile(profile, seed_binary, tab_count, url_prefix, seed_mode)

        environment = os.environ.copy()
        qt_platform = os.environ.get("LADYBIRD_TAB_HARNESS_QPA_PLATFORM", "offscreen")
        environment["QT_QPA_PLATFORM"] = qt_platform
        environment["LADYBIRD_TAB_IMPORT_URL_PREFIX"] = f"http://127.0.0.1:{server.server_port}/imports/"
        if harness_mode == "presentation-performance-only":
            environment["LADYBIRD_TAB_PERFORMANCE_SEED"] = mode
        if harness_mode == "hibernation-prepare-only":
            environment["LADYBIRD_TAB_HIBERNATION_PREPARE_URL_PREFIX"] = f"http://127.0.0.1:{server.server_port}/hibernation-prepare/"
        if harness_mode == "owned-navigation-only":
            download_directory = Path(temporary_directory) / "downloads"
            download_directory.mkdir()
            environment["XDG_DOWNLOAD_DIR"] = str(download_directory)
            environment["LADYBIRD_TAB_OWNED_NAV_DOWNLOAD_DIR"] = str(download_directory)
        restart_marker = profile / "expected-selected-stack.txt"
        environment["LADYBIRD_TAB_SELECTION_RESTART_MARKER"] = str(restart_marker)
        keyboard_reorder_restart_marker = profile / "expected-keyboard-reorder.json"
        environment["LADYBIRD_TAB_KEYBOARD_REORDER_RESTART_MARKER"] = str(keyboard_reorder_restart_marker)
        bookmark_restart_marker = profile / "expected-bookmark-import-snapshot.json"
        environment["LADYBIRD_TAB_BOOKMARK_IMPORT_RESTART_MARKER"] = str(bookmark_restart_marker)
        root_stack_transfer_restart_marker = profile / "expected-root-stack-transfer.txt"
        environment["LADYBIRD_TAB_ROOT_STACK_TRANSFER_RESTART_MARKER"] = str(root_stack_transfer_restart_marker)
        root_stack_transfer_scale_marker = profile / "expected-root-stack-transfer-scale.txt"
        environment["LADYBIRD_TAB_ROOT_STACK_TRANSFER_SCALE_MARKER"] = str(root_stack_transfer_scale_marker)
        if harness_mode == "keyboard-collapse-restart-only":
            environment["LADYBIRD_TAB_HARNESS_MODE"] = "keyboard-collapse-restart-write"
        elif harness_mode == "keyboard-reorder-restart-only":
            environment["LADYBIRD_TAB_HARNESS_MODE"] = "keyboard-reorder-restart-write"
        elif harness_mode == "root-stack-transfer-restart-only":
            environment["LADYBIRD_TAB_HARNESS_MODE"] = "root-stack-transfer-restart-write"
        elif harness_mode == "root-stack-transfer-scale-only":
            environment["LADYBIRD_TAB_HARNESS_MODE"] = "root-stack-transfer-scale-write"
        elif harness_mode == "bookmark-import-scale-only":
            environment["LADYBIRD_TAB_HARNESS_MODE"] = "bookmark-import-scale-write"
        native_stack_search = os.environ.get("LADYBIRD_TAB_STACK_SEARCH_NATIVE_X11") == "1"
        if native_stack_search:
            if harness_mode != "stack-search-only":
                raise RuntimeError("native X11 result input is only valid for stack-search-only")
            environment["QT_QPA_PLATFORM"] = "xcb"
            requests_before = len(server.request_snapshot())
            run_stack_search_with_native_x11(harness_binary, profile, environment, server, requests_before)
            return
        if screenshot_root is not None:
            screenshot_directory = screenshot_root / mode
            screenshot_directory.mkdir(parents=True, exist_ok=True)
            environment["LADYBIRD_TAB_HARNESS_SCREENSHOT_DIR"] = str(screenshot_directory)
        requests_before = len(server.request_snapshot())
        try:
            harness_arguments = [harness_binary, f"--profile-path={profile}"]
            if harness_mode == "owned-navigation-only":
                harness_arguments.append("--disable-http-memory-cache")
            process = subprocess.run(
                harness_arguments,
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
        if harness_mode == "presentation-performance-only":
            assert "PASS: isolated 3,000-tab flat/stack presentation measurements retained one host, exact active-load overlap, and zero dormant requests." in process.stdout
            assert "METRIC: tab_presentation_loading samples=30 expected=30 endpoint=snapshot-success" in process.stdout
            requests = server.request_snapshot()[requests_before:]
            active_loads = [hit for hit in requests if request_path(hit) == "/imports/snapshot-success"]
            assert len(active_loads) == 1, f"{mode}: expected exactly one selected-page delayed load, saw {active_loads}"
            dormant_loads = [hit for hit in requests if request_path(hit).startswith("/tabs/")]
            assert not dormant_loads, f"{mode}: measurement woke dormant tabs: {dormant_loads[:10]}"
            print(f"PASS: isolated 3,000-tab {mode} presentation matrix; one active delayed-page request, zero dormant page requests; no FPS claim")
            return
        if harness_mode == "private-dashboard-only":
            assert "PASS: private dashboard CAS conflict, stack summaries, activation and normal-session isolation verified through the live WebUI bridge." in process.stdout
            print(f"PASS: private dashboard bridge checks in {mode} profile on Qt platform {qt_platform}")
            return
        if harness_mode == "site-customization-only":
            assert "PASS: exact-host site exclusions updated UserCSS live and affected userscripts only on matching browser-owned navigations across two loopback hostnames." in process.stdout
            hits = [hit for hit in server.request_snapshot()[requests_before:] if request_path(hit) == "/site-customization/page"]
            actual_hosts = [hit[1] for hit in hits]
            expected_hosts = [f"127.0.0.1:{server.server_port}", f"localhost:{server.server_port}", f"localhost:{server.server_port}", f"127.0.0.1:{server.server_port}"]
            assert actual_hosts == expected_hosts, f"{mode}: expected two initial host loads and one native reload per hostname: {hits}"
            print("PASS: host-specific UserCSS and userscript controls used actual UI navigation and exactly four loopback document requests")
            return
        if harness_mode == "hibernation-prepare-only":
            assert "PASS: clean and form-control tagged prepare requests reached an OS-observed stop" in process.stdout
            prepare_hits = [hit for hit in server.request_snapshot()[requests_before:] if request_path(hit).startswith("/hibernation-prepare/")]
            expected = ["/hibernation-prepare/clean", "/hibernation-prepare/form", "/hibernation-prepare/early"]
            actual = [request_path(hit) for hit in prepare_hits]
            assert sorted(actual) == sorted(expected), f"{mode}: prepare pages were loaded an unexpected number of times: {actual}"
            print(f"PASS: three exact no-store prepare pages were each requested once in {mode}; no page reload/extra fixture request occurred.")
            return
        if harness_mode == "owned-navigation-only":
            assert "PASS: real UI URL navigations preserved owned request/server/body association" in process.stdout
            owned_hits = [hit for hit in server.request_snapshot()[requests_before:] if request_path(hit).startswith("/owned-nav/")]
            expected_counts = {
                "/owned-nav/bootstrap": 1,
                "/owned-nav/cache": 1,
                "/owned-nav/large": 1,
                "/owned-nav/slow": 1,
                "/owned-nav/short": 1,
                "/owned-nav/empty": 1,
                "/owned-nav/404": 1,
                "/owned-nav/204": 1,
                "/owned-nav/205": 1,
                "/owned-nav/redirect": 1,
                "/owned-nav/final": 1,
                "/owned-nav/redirect-cross": 1,
                "/owned-nav/final-cross": 1,
                "/owned-nav/retry": 2,
                "/owned-nav/sandbox": 1,
                "/owned-nav/script-target": 1,
                "/owned-nav/private": 1,
                "/owned-nav/download-large": 1,
                "/owned-nav/download-short": 1,
                "/owned-nav/download-gzip": 1,
            }
            actual_counts = {path: sum(1 for hit in owned_hits if request_path(hit) == path) for path in expected_counts}
            assert actual_counts == expected_counts, f"{mode}: native/legacy request route counts differed: {actual_counts}; records={owned_hits[:20]}"
            native_receipt_line = next((line for line in process.stdout.splitlines() if line.startswith("NATIVE_HEADER_RECEIPT ")), None)
            assert native_receipt_line is not None, f"{mode}: the committed native document did not expose its bounded header receipt"
            native_receipt = json.loads(native_receipt_line.removeprefix("NATIVE_HEADER_RECEIPT "))
            large_hit = next(hit for hit in owned_hits if request_path(hit) == "/owned-nav/large")
            actual_headers = large_hit[2]
            assert native_receipt["userAgent"] == actual_headers.get("User-Agent")
            assert native_receipt["secFetchDest"] == actual_headers.get("Sec-Fetch-Dest")
            assert native_receipt["secFetchMode"] == actual_headers.get("Sec-Fetch-Mode")
            assert native_receipt["secFetchSite"] == actual_headers.get("Sec-Fetch-Site")
            assert native_receipt["referer"] == (actual_headers.get("Referer") or "")
            assert native_receipt["origin"] == (actual_headers.get("Origin") or "")
            for hit in owned_hits:
                path = request_path(hit)
                headers = hit[2] if isinstance(hit, tuple) and len(hit) > 2 else {}
                if path == "/owned-nav/large":
                    assert headers.get("Sec-Fetch-Dest") == "document", f"{mode}: native route was not a document request: {headers}"
                    assert headers.get("Sec-Fetch-Mode") == "navigate", f"{mode}: native route was not a navigation: {headers}"
                    assert headers.get("Sec-Fetch-Site") == "none", f"{mode}: source-less native route had unexpected site classification: {headers}"
                    assert headers.get("User-Agent"), f"{mode}: native request omitted User-Agent: {headers}"
                    assert not headers.get("Referer") and not headers.get("Origin"), f"{mode}: source-less native request carried a page initiator: {headers}"
                if path == "/owned-nav/private":
                    assert not headers.get("Cookie"), f"{mode}: private request exposed a cookie: {headers}"
            non_owned_tab_requests = [hit for hit in server.request_snapshot()[requests_before:] if request_path(hit).startswith("/tabs/") and request_path(hit) != "/tabs/1"]
            assert not non_owned_tab_requests, f"{mode}: the 2-tab profile loaded a dormant /tabs/ page: {non_owned_tab_requests}"

            downloads = Path(environment["XDG_DOWNLOAD_DIR"])
            expected_downloads = {
                "owned-large.bin": b"OWNED-DOWNLOAD-BEGIN" + bytes(range(256)) * 1024 + b"OWNED-DOWNLOAD-END",
                "owned-short.bin": b"short-download-" + b"s" * 498,
                "owned-gzip.bin": b"A" * 513,
            }
            for filename, expected_bytes in expected_downloads.items():
                path = downloads / filename
                assert path.is_file(), f"{mode}: actual native download did not create {filename}"
                assert path.read_bytes() == expected_bytes, f"{mode}: downloaded bytes differed for {filename}"
            print(f"PASS: owned-navigation matrix in {mode} profile on Qt platform {qt_platform}; exact per-route counts, source-less native headers, private cookie absence, and 3 exact downloaded bodies")
            return
        if harness_mode == "stack-search-only":
            assert "PASS: keyboard menu route searched stacks beyond the initial list" in process.stdout
            search_hits = server.request_snapshot()[requests_before:]
            dormant_hits = [hit for hit in search_hits if request_path(hit).startswith("/tabs/")]
            assert not dormant_hits, f"{mode}: stack search materialized a dormant tab: {dormant_hits[:10]}"
            print(f"PASS: isolated mixed keyboard/pointer stack-search interaction in {mode} profile on Qt platform {qt_platform}; zero dormant requests")
            return
        if harness_mode == "temporary-dynamic-rules-only":
            assert "PASS: temporary dynamic rules stayed within their originating session, private permanent save was rejected, revert restored the current base, and temporary-only status stayed session-scoped." in process.stdout
            print(f"PASS: temporary dynamic-rule isolation and status checks in {mode} profile on Qt platform {qt_platform}")
            return
        if harness_mode == "customization-menu-only":
            assert "PASS: customization menu actions open about:customization in the invoking normal/private window session." in process.stdout
            assert "GM command actions run only for the active session/page and stale actions fail closed." in process.stdout
            print(f"PASS: customization menu checks in {mode} profile on Qt platform {qt_platform}")
            return
        if harness_mode == "identity-menu-only":
            assert "PASS: normal/private identity profile menus refreshed" in process.stdout
            print(f"PASS: identity menu interaction checks in {mode} profile on Qt platform {qt_platform}")
            return
        if harness_mode == "private-google-identity-import-only":
            assert "PASS: Google identity import through the real private about:identity UI changed only the private session policy." in process.stdout
            print(f"PASS: private Google identity import checks in {mode} profile on Qt platform {qt_platform}")
            return
        if harness_mode == "snapshot-navigation-only":
            assert "PASS: new-tab snapshots remain valid while navigation is pending" in process.stdout
            snapshot_hits = server.request_snapshot()[requests_before:]
            assert any(request_path(hit) == "/imports/snapshot-success" for hit in snapshot_hits), f"{mode}: delayed success endpoint was not requested: {snapshot_hits}"
            assert any(request_path(hit) == "/imports/snapshot-abort" for hit in snapshot_hits), f"{mode}: delayed abort endpoint was not requested: {snapshot_hits}"
            print(f"PASS: snapshot navigation checks in {mode} profile on Qt platform {qt_platform}")
            return
        if harness_mode == "bookmark-import-scale-only":
            assert "PASS: direct BrowserWindow imports created exact ordered 3,000-leaf background/foreground stacks with 0/1 added hosts; restart expectation recorded." in process.stdout
            assert bookmark_restart_marker.is_file(), f"{mode}: scale import did not record its expected topology"
            expected_foreground_document = "/imports/foreground/scale/0"
            writer_hits = server.request_snapshot()[requests_before:]
            writer_documents = [hit for hit in writer_hits if request_path(hit).startswith(("/tabs/", "/imports/"))]
            assert [request_path(hit) for hit in writer_documents] == [expected_foreground_document], (
                f"{mode}: scale import should issue only its one explicitly active foreground URL; observed {writer_documents[:20]}"
            )
            writer_favicons = [hit for hit in writer_hits if request_path(hit) == "/favicon.ico"]
            assert len(writer_favicons) <= 1 and all(request_referer(hit) == f"{environment['LADYBIRD_TAB_IMPORT_URL_PREFIX']}foreground/scale/0" for hit in writer_favicons), (
                f"{mode}: favicon was not attributable to the single active foreground page: {writer_favicons[:10]}"
            )

            verify_environment = environment.copy()
            verify_environment["LADYBIRD_TAB_HARNESS_MODE"] = "bookmark-import-scale-verify"
            restart_requests_before = len(server.request_snapshot())
            restarted = subprocess.run(
                [harness_binary, f"--profile-path={profile}"],
                env=verify_environment,
                capture_output=True,
                text=True,
                timeout=TIMEOUT_SECONDS,
            )
            if restarted.stdout:
                print(restarted.stdout, end="")
            if restarted.stderr:
                print(restarted.stderr, file=sys.stderr, end="")
            assert restarted.returncode == 0, f"{mode}: scale import restart exited {restarted.returncode}"
            assert "PASS: 3,000-leaf bookmark stack identities, hierarchy, order, and dormant lifecycle survived same-profile restart." in restarted.stdout
            restart_hits = server.request_snapshot()[restart_requests_before:]
            restart_documents = [hit for hit in restart_hits if request_path(hit).startswith(("/tabs/", "/imports/"))]
            assert [request_path(hit) for hit in restart_documents] == [expected_foreground_document], (
                f"{mode}: restart should request only the restored active foreground URL; observed {restart_documents[:20]}"
            )
            restart_favicons = [hit for hit in restart_hits if request_path(hit) == "/favicon.ico"]
            assert len(restart_favicons) <= 1 and all(request_referer(hit) == f"{environment['LADYBIRD_TAB_IMPORT_URL_PREFIX']}foreground/scale/0" for hit in restart_favicons), (
                f"{mode}: restart favicon was not attributable to the restored active page: {restart_favicons[:10]}"
            )
            print(f"PASS: isolated 3,000-leaf foreground/background BrowserWindow import and same-profile restart in {mode} on {qt_platform}; one explicitly active document, zero dormant requests")
            return
        if harness_mode == "window-transfer-only":
            assert "PASS: tab context menu and native MIME-drop routes transfer same-session dormant/live root tabs" in process.stdout
            transfer_hits = server.request_snapshot()[requests_before:]
            tab_requests = [hit for hit in transfer_hits if request_path(hit).startswith("/tabs/")]
            tab_request_paths = [request_path(hit) for hit in tab_requests]
            expected_source_replacement = "/tabs/2"
            assert tab_request_paths == [expected_source_replacement], (
                f"{mode}: only the exact /tabs/2 source replacement page deliberately activated by the live context-menu move is allowed; observed {tab_requests[:10]}"
            )
            print(f"PASS: existing-window transfers in {mode} profile on Qt platform {qt_platform}; only the explicitly activated /tabs/2 source replacement loaded")
            return
        if harness_mode == "root-stack-transfer-restart-only":
            assert "PASS: nested root-stack transfer committed with the existing live host and dormant descendants for restart verification." in process.stdout
            assert root_stack_transfer_restart_marker.is_file(), f"{mode}: root-stack transfer writer did not record expected topology"
            initial_tab_requests = [hit for hit in server.request_snapshot()[requests_before:] if request_path(hit).startswith("/tabs/")]
            initial_tab_paths = [request_path(hit) for hit in initial_tab_requests]
            assert len(initial_tab_paths) <= 1 and all(path == "/tabs/1" for path in initial_tab_paths), (
                f"{mode}: root-stack writer loaded a non-active fixture page; only the source fallback /tabs/1 is expected: {initial_tab_requests[:10]}"
            )
            verify_environment = environment.copy()
            verify_environment["LADYBIRD_TAB_HARNESS_MODE"] = "root-stack-transfer-restart-verify"
            restart_requests_before = len(server.request_snapshot())
            try:
                restarted = subprocess.run(
                    [harness_binary, f"--profile-path={profile}"],
                    env=verify_environment,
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
                raise AssertionError(f"{mode}: root-stack transfer restart exceeded the unchanged {TIMEOUT_SECONDS}s limit") from error
            if restarted.stdout:
                print(restarted.stdout, end="")
            if restarted.stderr:
                print(restarted.stderr, file=sys.stderr, end="")
            assert restarted.returncode == 0, f"{mode}: root-stack transfer restart exited {restarted.returncode}"
            assert "PASS: nested root-stack ownership/order, active selection, and lazy live/dormant restoration survived a same-profile restart." in restarted.stdout
            restart_tab_requests = [hit for hit in server.request_snapshot()[restart_requests_before:] if request_path(hit).startswith("/tabs/")]
            restart_tab_paths = [request_path(hit) for hit in restart_tab_requests]
            assert len(restart_tab_paths) <= 1 and all(path == "/tabs/1" for path in restart_tab_paths), (
                f"{mode}: restart loaded a non-active fixture page; only active source URL /tabs/1 may request: {restart_tab_requests[:10]}"
            )
            print(f"PASS: nested root-stack transfer topology and active state survived an isolated same-profile restart in {mode} on {qt_platform}; only active restored pages could load")
            return
        if harness_mode == "root-stack-transfer-scale-only":
            assert "PASS: 3,000 dormant nested stack leaves transferred atomically with exact persistence and no dormant host loads." in process.stdout
            assert "METRIC: root_stack_scale descendants=3000 transfer_us=" in process.stdout
            assert root_stack_transfer_scale_marker.is_file(), f"{mode}: scale transfer did not record its expected topology"
            initial_tab_requests = [hit for hit in server.request_snapshot()[requests_before:] if request_path(hit).startswith("/tabs/")]
            assert not initial_tab_requests, f"{mode}: moving the dormant root stack loaded fixture pages: {initial_tab_requests[:10]}"
            verify_environment = environment.copy()
            verify_environment["LADYBIRD_TAB_HARNESS_MODE"] = "root-stack-transfer-scale-verify"
            restart_requests_before = len(server.request_snapshot())
            try:
                restarted = subprocess.run(
                    [harness_binary, f"--profile-path={profile}"],
                    env=verify_environment,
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
                raise AssertionError(f"{mode}: 3,000-leaf root-stack transfer restart exceeded the unchanged {TIMEOUT_SECONDS}s limit") from error
            if restarted.stdout:
                print(restarted.stdout, end="")
            if restarted.stderr:
                print(restarted.stderr, file=sys.stderr, end="")
            assert restarted.returncode == 0, f"{mode}: 3,000-leaf root-stack restart exited {restarted.returncode}"
            assert "PASS: 3,000-leaf nested root-stack topology, ownership, and dormant lifecycle survived same-profile restart." in restarted.stdout
            restart_tab_requests = [hit for hit in server.request_snapshot()[restart_requests_before:] if request_path(hit).startswith("/tabs/")]
            assert not restart_tab_requests, f"{mode}: restart loaded dormant stack descendants: {restart_tab_requests[:10]}"
            print(f"PASS: 3,000-leaf nested root-stack order and dormant state survived restart in {mode} on {qt_platform}; no dormant loopback requests")
            return
        if harness_mode == "copy-stack-urls-only":
            assert "PASS: Copy Stack URLs preserved ordered duplicate nested URLs" in process.stdout
            print(f"PASS: Copy Stack URLs integration in {mode} profile on Qt platform {qt_platform}")
            return
        if harness_mode == "keyboard-context-menu-only":
            assert "PASS: keyboard context menu opened the focused projected stack menu" in process.stdout
            print(f"PASS: keyboard context menu integration in {mode} profile on Qt platform {qt_platform}")
            return
        if harness_mode == "keyboard-reorder-only":
            assert "PASS: keyboard reorder moved one dormant sibling in the real tab strip" in process.stdout
            print(f"PASS: same-parent keyboard reorder in {mode} profile on Qt platform {qt_platform}")
            return
        if harness_mode == "keyboard-reorder-restart-only":
            assert "PASS: focused keyboard reorder preserved active/selected tabs, hosts and lifecycle, then persisted exact topology for restart verification." in process.stdout
            assert keyboard_reorder_restart_marker.is_file(), f"{mode}: keyboard-reorder writer did not record the exact topology"
            writer_tab_requests = [hit for hit in server.request_snapshot()[requests_before:] if request_path(hit).startswith("/tabs/")]
            assert not writer_tab_requests, f"{mode}: keyboard reorder loaded a dormant tab: {writer_tab_requests[:10]}"
            verify_environment = environment.copy()
            verify_environment["LADYBIRD_TAB_HARNESS_MODE"] = "keyboard-reorder-restart-verify"
            restart_requests_before = len(server.request_snapshot())
            try:
                restarted = subprocess.run(
                    [harness_binary, f"--profile-path={profile}"],
                    env=verify_environment,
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
                raise AssertionError(f"{mode}: keyboard-reorder restart exceeded the unchanged {TIMEOUT_SECONDS}s limit") from error
            if restarted.stdout:
                print(restarted.stdout, end="")
            if restarted.stderr:
                print(restarted.stderr, file=sys.stderr, end="")
            assert restarted.returncode == 0, f"{mode}: keyboard-reorder restart exited {restarted.returncode}"
            assert "PASS: keyboard-reordered root and nested sibling order, selection, and dormant restoration survived same-profile restart." in restarted.stdout
            restart_tab_requests = [hit for hit in server.request_snapshot()[restart_requests_before:] if request_path(hit).startswith("/tabs/")]
            assert not restart_tab_requests, f"{mode}: restart loaded a dormant tab: {restart_tab_requests[:10]}"
            print(f"PASS: root/nested keyboard reorder and dormant state survived same-profile restart in {mode} on {qt_platform}; zero dormant requests")
            return
        if harness_mode == "bulk-collapse-window-scope-only":
            assert "PASS: real Collapse All and Expand All menu actions changed nested stacks only in the invoking window" in process.stdout
            tab_requests = [hit for hit in server.request_snapshot()[requests_before:] if request_path(hit).startswith("/tabs/")]
            assert len(tab_requests) <= 1, f"{mode}: bulk stack visibility actions created dormant page requests: {tab_requests[:10]}"
            print(f"PASS: nested/foreign-window stack scope in {mode} profile on Qt platform {qt_platform}; dormant pages made zero requests")
            return
        if harness_mode == "keyboard-collapse-restart-only":
            assert "PASS: focused Space collapsed an accordion stack and scheduled the coalesced snapshot write; window-scoped Collapse All and Expand All persisted once per change." in process.stdout
            assert restart_marker.is_file(), f"{mode}: keyboard-collapse writer did not record expected stack state"
            verify_environment = environment.copy()
            verify_environment["LADYBIRD_TAB_HARNESS_MODE"] = "keyboard-collapse-restart-verify"
            try:
                restarted = subprocess.run(
                    [harness_binary, f"--profile-path={profile}"],
                    env=verify_environment,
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
                raise AssertionError(f"{mode}: isolated keyboard-collapse restart exceeded the unchanged {TIMEOUT_SECONDS}s limit") from error
            if restarted.stdout:
                print(restarted.stdout, end="")
            if restarted.stderr:
                print(restarted.stderr, file=sys.stderr, end="")
            assert restarted.returncode == 0, f"{mode}: keyboard-collapse restart exited {restarted.returncode}"
            assert "PASS: keyboard and window-scoped collapsed stack state with exact children survived an isolated BrowserWindow process restart." in restarted.stdout
            tab_requests = [hit for hit in server.request_snapshot()[requests_before:] if request_path(hit).startswith("/tabs/")]
            assert not tab_requests, f"{mode}: keyboard collapse/restart loaded a dormant tab: {tab_requests[:10]}"
            print(f"PASS: keyboard and window-scoped collapse persisted across an isolated same-profile BrowserWindow restart in {mode} profile on Qt platform {qt_platform}; dormant pages made zero requests")
            return
        assert "PASS: production BrowserWindow restored 3,000 logical leaves" in process.stdout
        hits = server.request_snapshot()[requests_before:]
        request_records = [
            {"path": request_path(hit), "referer": request_referer(hit)}
            for hit in hits
        ]
        dormant_hits = [request for request in request_records if request["path"].startswith("/tabs/") or "/imports/background/" in request["path"] or "/imports/nested/" in request["path"]]
        foreground_hits = [request for request in request_records if request["path"].startswith("/imports/foreground/")]
        assert not dormant_hits, f"{mode}: dormant pages generated loopback requests: {dormant_hits[:20]} (total {len(dormant_hits)})"
        import_prefix = environment["LADYBIRD_TAB_IMPORT_URL_PREFIX"]
        expected_foreground_documents = {
            f"{import_prefix}foreground/0",
            f"{import_prefix}foreground/thousand/0",
        }
        observed_foreground_documents = {
            f"{import_prefix}{request['path'].removeprefix('/imports/')}"
            for request in foreground_hits
        }
        expected_origin = urlsplit(import_prefix)
        favicon_hits = [request for request in request_records if request["path"] == "/favicon.ico"]
        favicon_counts = {}
        for request in favicon_hits:
            referer = request["referer"]
            parsed_referer = urlsplit(referer) if referer else None
            attributed_document = next((
                document for document in expected_foreground_documents
                if referer == document
                and parsed_referer is not None
                and (parsed_referer.scheme, parsed_referer.netloc) == (expected_origin.scheme, expected_origin.netloc)
            ), None)
            assert attributed_document is not None and attributed_document in observed_foreground_documents, (
                f"{mode}: favicon request lacks attribution to an observed allowed foreground document: {request}"
            )
            favicon_counts[attributed_document] = favicon_counts.get(attributed_document, 0) + 1
            assert favicon_counts[attributed_document] <= 1, (
                f"{mode}: foreground document exceeded its one-favicon request budget: {attributed_document}"
            )

        unexpected_requests = [
            request for request in request_records
            if not request["path"].startswith("/imports/foreground/") and request["path"] != "/favicon.ico"
        ]
        assert not unexpected_requests, f"{mode}: unexpected loopback requests during bookmark imports: {unexpected_requests[:20]}"
        # Each foreground bulk import (the 420-leaf menu import and the 1,000-leaf import) may load at most its one leaf.
        large_foreground_hits = [request for request in foreground_hits if "/thousand/" in request["path"]]
        menu_foreground_hits = [request for request in foreground_hits if "/thousand/" not in request["path"]]
        assert len(menu_foreground_hits) <= 1, f"{mode}: foreground folder import generated more than one request: {menu_foreground_hits[:20]}"
        assert len(large_foreground_hits) <= 1, f"{mode}: 1,000-leaf foreground import generated more than one request: {large_foreground_hits[:20]}"
        assert restart_marker.is_file(), f"{mode}: first browser process did not write the stack persistence expectation"

        restart_environment = environment.copy()
        restart_environment["LADYBIRD_TAB_HARNESS_MODE"] = "stack-restart-only"
        restart_requests_before = len(server.request_snapshot())
        try:
            restarted = subprocess.run(
                [harness_binary, f"--profile-path={profile}"],
                env=restart_environment,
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
            raise AssertionError(f"{mode}: restarted BrowserWindow exceeded the unchanged {TIMEOUT_SECONDS}s limit; partial child output is shown above") from error
        if restarted.stdout:
            print(restarted.stdout, end="")
        if restarted.stderr:
            print(restarted.stderr, file=sys.stderr, end="")
        assert restarted.returncode == 0, f"{mode}: restarted BrowserWindow exited {restarted.returncode}"
        assert "PASS: selected-tab stack hierarchy, child order and keyboard-collapsed state survived a real BrowserWindow process restart." in restarted.stdout
        assert "PASS: bookmark-folder imported hierarchy, stable IDs, duplicate URLs, empty stacks, and active/selected state survived a real BrowserWindow process restart." in restarted.stdout
        assert bookmark_restart_marker.is_file(), f"{mode}: first browser process did not write the bookmark import expectation"
        expected_snapshot = json.loads(bookmark_restart_marker.read_text())
        active_id = expected_snapshot.get("active")
        active_record = next((record for record in expected_snapshot.get("tabs", []) if record.get("id") == active_id), None)
        assert active_record is not None, f"{mode}: bookmark restart expectation has no active record"
        active_url = active_record["url"]
        active_origin = urlsplit(active_url)
        restart_hits = server.request_snapshot()[restart_requests_before:]
        restart_records = [
            {"path": request_path(hit), "referer": request_referer(hit)}
            for hit in restart_hits
        ]
        loopback_documents = [request for request in restart_records if request["path"].startswith(("/tabs/", "/imports/"))]
        assert len(loopback_documents) <= 1, f"{mode}: restart loaded more than one local document: {loopback_documents[:20]}"
        for request in loopback_documents:
            parsed_request_url = urlsplit(f"{active_origin.scheme}://{active_origin.netloc}{request['path']}")
            assert parsed_request_url.path == active_origin.path, (
                f"{mode}: restart loaded a non-active tab URL (dormant/background fan-out): {request}; active={active_url}"
            )
        restart_favicons = [request for request in restart_records if request["path"] == "/favicon.ico"]
        assert len(restart_favicons) <= 1, f"{mode}: restart generated more than one favicon request: {restart_favicons[:20]}"
        for request in restart_favicons:
            assert request["referer"] == active_url, f"{mode}: restart favicon was not attributable to the restored active page: {request}"
        print(f"PASS: {mode} profile on Qt platform {qt_platform}, bookmark import topology restored, restart loopback documents={len(loopback_documents)}, foreground imports={len(foreground_hits)}, attributed favicons={sum(favicon_counts.values())}; repaint timings are not vsync FPS")


def run_stack_search_with_native_x11(harness_binary, profile, environment, server, requests_before):
    if not shutil.which("xdotool"):
        raise RuntimeError("xdotool is required inside the isolated Xvfb display")
    environment["LADYBIRD_TAB_STACK_SEARCH_NATIVE_X11"] = "1"
    process = subprocess.Popen(
        [harness_binary, f"--profile-path={profile}"],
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
    deadline = time.monotonic() + TIMEOUT_SECONDS
    reader_finished = False
    expected_phases = {
        0: ["ROOT", "SUBMENU", "DIALOG", "RESULTS"],
        1: ["ROOT", "SUBMENU", "DIALOG"],
        2: ["ROOT", "SUBMENU", "DIALOG", "RESULTS"],
        3: ["ROOT", "SUBMENU", "DIALOG", "RESULTS"],
    }
    queries = {
        0: "Search fixture",
        1: "Search fixture target beyond first 100",
        2: "Search fixture target beyond first 100",
        3: "Search fixture stale target",
    }
    phases_seen = {case_id: [] for case_id in expected_phases}
    result_targets = {}
    output_lines_for_assertions = []

    def run_xdotool(arguments):
        remaining = deadline - time.monotonic()
        if remaining <= 0:
            raise TimeoutError("isolated X11 stack-search input exceeded the existing wrapper deadline")
        return subprocess.run(["xdotool", *arguments], env=environment, check=True, timeout=remaining, capture_output=True, text=True)

    def focus_exact_window(window_id):
        run_xdotool(["windowfocus", "--sync", str(window_id)])
        focused = run_xdotool(["getwindowfocus"]).stdout.strip()
        try:
            focused_id = int(focused, 10)
        except ValueError as error:
            raise RuntimeError(f"xdotool returned an invalid focused window id: {focused!r}") from error
        if focused_id != window_id:
            raise RuntimeError(f"X11 focus did not reach the requested menu/dialog: expected={window_id} actual={focused_id}")

    def send_native_phase(fields):
        phase_name = fields[0].removeprefix("STACK_SEARCH_NATIVE_")
        if phase_name not in ("ROOT", "SUBMENU", "DIALOG", "RESULTS"):
            raise RuntimeError(f"unknown native stack-search phase: {fields[0]}")
        case_id = int(fields[1], 10)
        minimum_fields = {"ROOT": 7, "SUBMENU": 4, "DIALOG": 5, "RESULTS": 3 if case_id == 0 else 8}[phase_name]
        if len(fields) != minimum_fields:
            raise RuntimeError(f"malformed native stack-search {phase_name} request: {' '.join(fields)}")
        if case_id not in expected_phases:
            raise RuntimeError(f"unknown native stack-search case id: {case_id}")
        expected = expected_phases[case_id]
        seen = phases_seen[case_id]
        next_index = len(seen)
        if next_index >= len(expected) or expected[next_index] != phase_name:
            raise RuntimeError(f"unexpected native stack-search phase for case {case_id}: got={phase_name} expected={expected[next_index:next_index + 1]}")

        window_id = int(fields[2], 10)
        if window_id <= 0:
            raise RuntimeError(f"native stack-search request contained an invalid X11 window id: {window_id}")

        if phase_name == "ROOT":
            eligible_count = int(fields[3], 10)
            initial_index = int(fields[4], 10)
            target_index = int(fields[5], 10)
            down_count = int(fields[6], 10)
            if eligible_count <= 0 or eligible_count > 256 or target_index < 0 or target_index >= eligible_count:
                raise RuntimeError(f"native stack-search root action selection is out of bounds: count={eligible_count} target={target_index}")
            if initial_index == -1:
                expected_down_count = target_index + 1
            elif 0 <= initial_index < eligible_count:
                expected_down_count = (target_index + eligible_count - initial_index) % eligible_count
            else:
                raise RuntimeError(f"native stack-search root menu had an ineligible initial active action index: {initial_index}")
            if down_count != expected_down_count:
                raise RuntimeError(f"native stack-search root navigation count mismatch: reported={down_count} expected={expected_down_count}")
            focus_exact_window(window_id)
            if down_count:
                run_xdotool(["key", "--clearmodifiers", "--repeat", str(down_count), "Down"])
            run_xdotool(["key", "--clearmodifiers", "Right"])
            print(f"stack-search X11 root menu focused xid={window_id}, selected reported action {target_index}/{eligible_count} with Down({down_count}) then sent Right (case {case_id})", flush=True)
        elif phase_name == "SUBMENU":
            search_is_active = int(fields[3], 10)
            if search_is_active != 1:
                raise RuntimeError(f"native stack-search submenu did not report Search as the active action (case {case_id})")
            focus_exact_window(window_id)
            run_xdotool(["key", "--clearmodifiers", "Return"])
            print(f"stack-search X11 submenu focused xid={window_id}, verified Search active and sent Return (case {case_id})", flush=True)
        elif phase_name == "DIALOG":
            x, y = int(fields[3], 10), int(fields[4], 10)
            focus_exact_window(window_id)
            if case_id == 1:
                run_xdotool(["key", "--clearmodifiers", "Escape"])
                print(f"stack-search X11 dialog focused xid={window_id}, sent Escape (case {case_id})", flush=True)
            else:
                run_xdotool(["mousemove", "--sync", str(x), str(y), "click", "1"])
                run_xdotool(["type", "--clearmodifiers", "--delay", "1", queries[case_id]])
                run_xdotool(["key", "--clearmodifiers", "Return"])
                print(f"stack-search X11 dialog focused xid={window_id}, typed fixed query and sent Return (case {case_id})", flush=True)
        else:
            focus_exact_window(window_id)
            if case_id == 0:
                run_xdotool(["key", "--clearmodifiers", "Escape"])
                print(f"stack-search X11 capped-results menu focused xid={window_id}, sent Escape (case {case_id})", flush=True)
            else:
                eligible_count = int(fields[3], 10)
                initial_index = int(fields[4], 10)
                target_index = int(fields[5], 10)
                down_count = int(fields[6], 10)
                target_id = int(fields[7], 10)
                if target_id <= 0:
                    raise RuntimeError(f"result selection request had invalid target id: {target_id}")
                if eligible_count <= 0 or eligible_count > 256 or target_index < 0 or target_index >= eligible_count:
                    raise RuntimeError(f"native stack-search result action selection is out of bounds: count={eligible_count} target={target_index}")
                if initial_index == -1:
                    expected_down_count = target_index + 1
                elif 0 <= initial_index < eligible_count:
                    expected_down_count = (target_index + eligible_count - initial_index) % eligible_count
                else:
                    raise RuntimeError(f"native stack-search result menu had an ineligible initial active action index: {initial_index}")
                if down_count != expected_down_count:
                    raise RuntimeError(f"native stack-search result navigation count mismatch: reported={down_count} expected={expected_down_count}")
                result_targets[case_id] = target_id
                if down_count:
                    run_xdotool(["key", "--clearmodifiers", "--repeat", str(down_count), "Down"])
                run_xdotool(["key", "--clearmodifiers", "Return"])
                print(f"stack-search X11 results menu focused xid={window_id}, selected reported action {target_index}/{eligible_count} with Down({down_count}) then sent Return for target={target_id} (case {case_id})", flush=True)
        seen.append(phase_name)

    try:
        while process.poll() is None or not reader_finished:
            remaining = deadline - time.monotonic()
            if remaining <= 0:
                raise TimeoutError("isolated X11 stack-search exceeded the existing wrapper deadline")
            try:
                line = output_lines.get(timeout=min(0.5, remaining))
            except queue.Empty:
                continue
            if line is None:
                reader_finished = True
                continue
            print(line, end="", flush=True)
            if not line.startswith("STACK_SEARCH_NATIVE_"):
                output_lines_for_assertions.append(line)
                continue
            fields = line.split()
            send_native_phase(fields)

        if process.returncode != 0:
            raise RuntimeError(f"isolated X11 stack-search harness exited {process.returncode}")
        if phases_seen != expected_phases:
            raise RuntimeError(f"native X11 stack-search did not complete the required phase sequence: {phases_seen}")
        if set(result_targets) != {2, 3} or result_targets[2] == result_targets[3]:
            raise RuntimeError(f"native successful/stale result cases did not report distinct exact targets: {result_targets}")
        output_text = "".join(output_lines_for_assertions)
        if "native X11 menu, dialog, and result input selected the searched stack" not in output_text:
            raise RuntimeError("native X11 search result did not satisfy the BrowserWindow model assertions")
        hits = server.request_snapshot()[requests_before:]
        dormant_hits = [hit for hit in hits if request_path(hit).startswith("/tabs/")]
        if dormant_hits:
            raise RuntimeError(f"native stack search materialized dormant pages: {dormant_hits[:10]}")
        print("PASS: xdotool drove the root menu, Search submenu, query/cancel dialog, and capped/success/stale result menus through actual focused X11 windows; zero dormant requests.", flush=True)
    finally:
        if process.poll() is None:
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=5)
        if process.stdout:
            process.stdout.close()


def main():
    arguments = sys.argv[1:]
    native_mode = None
    if arguments and arguments[-1] in ("--native-x11", "--native-inner"):
        native_mode = arguments.pop()
    if len(arguments) not in (2, 3):
        raise SystemExit(f"Usage: {Path(sys.argv[0]).name} BROWSER_WINDOW_TABS_HARNESS SEED_QT_TAB_SESSION [SCREENSHOT_DIRECTORY] [--native-x11]")
    harness_binary, seed_binary = arguments[:2]
    screenshot_root = Path(arguments[2]) if len(arguments) == 3 else None
    harness_mode = os.environ.get("LADYBIRD_TAB_HARNESS_MODE")
    if harness_mode not in (None, "", "identity-menu-only", "snapshot-navigation-only", "owned-navigation-only", "private-dashboard-only", "temporary-dynamic-rules-only", "customization-menu-only", "private-google-identity-import-only", "window-transfer-only", "root-stack-transfer-restart-only", "root-stack-transfer-scale-only", "bookmark-import-scale-only", "hibernation-prepare-only", "stack-search-only", "copy-stack-urls-only", "keyboard-context-menu-only", "keyboard-reorder-only", "keyboard-reorder-restart-only", "keyboard-collapse-restart-only", "bulk-collapse-window-scope-only", "presentation-performance-only", "site-customization-only"):
        raise SystemExit("LADYBIRD_TAB_HARNESS_MODE must be unset, identity-menu-only, snapshot-navigation-only, owned-navigation-only, private-dashboard-only, customization-menu-only, private-google-identity-import-only, window-transfer-only, root-stack-transfer-restart-only, root-stack-transfer-scale-only, bookmark-import-scale-only, hibernation-prepare-only, stack-search-only, copy-stack-urls-only, keyboard-context-menu-only, keyboard-reorder-only, keyboard-reorder-restart-only, keyboard-collapse-restart-only, bulk-collapse-window-scope-only, or presentation-performance-only, or site-customization-only")
    if native_mode:
        if harness_mode != "stack-search-only":
            raise SystemExit("native stack-search input requires LADYBIRD_TAB_HARNESS_MODE=stack-search-only")
        if native_mode == "--native-x11":
            xvfb_run = os.environ.get("LADYBIRD_XVFB_RUN") or shutil.which("xvfb-run")
            if not xvfb_run or not shutil.which("xdotool"):
                print("SKIP: isolated stack-search X11 input requires xvfb-run and xdotool; ambient display was not used.")
                return
            child_environment = os.environ.copy()
            child_environment.pop("DISPLAY", None)
            child_environment.pop("WAYLAND_DISPLAY", None)
            command = [xvfb_run, "-a", "-s", "-screen 0 1280x800x24 -nolisten tcp", sys.executable, __file__, *arguments, "--native-inner"]
            completed = subprocess.run(command, env=child_environment, timeout=TIMEOUT_SECONDS)
            if completed.returncode != 0:
                raise SystemExit(completed.returncode)
            return
        if native_mode == "--native-inner":
            os.environ["LADYBIRD_TAB_STACK_SEARCH_NATIVE_X11"] = "1"
    if screenshot_root is not None:
        screenshot_root.mkdir(parents=True, exist_ok=True)
    server = DualStackBackgroundRequestServer() if harness_mode == "site-customization-only" else BackgroundRequestServer()
    threading.Thread(target=server.serve_forever, daemon=True).start()
    try:
        run_case(harness_binary, seed_binary, server, "flat", screenshot_root)
        if harness_mode not in ("identity-menu-only", "snapshot-navigation-only", "owned-navigation-only", "private-dashboard-only", "temporary-dynamic-rules-only", "customization-menu-only", "private-google-identity-import-only", "window-transfer-only", "root-stack-transfer-restart-only", "root-stack-transfer-scale-only", "bookmark-import-scale-only", "hibernation-prepare-only", "stack-search-only", "copy-stack-urls-only", "keyboard-context-menu-only", "keyboard-reorder-only", "keyboard-reorder-restart-only", "keyboard-collapse-restart-only", "bulk-collapse-window-scope-only", "site-customization-only"):
            run_case(harness_binary, seed_binary, server, "stack", screenshot_root)
    finally:
        server.shutdown()
        server.server_close()


if __name__ == "__main__":
    main()
