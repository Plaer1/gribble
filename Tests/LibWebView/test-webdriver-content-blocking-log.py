#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

import argparse
import http.server
import json
import runpy
import subprocess
import tempfile
import threading
import time
from pathlib import Path

helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-delete-session.py")))


def run_test(webdriver_binary):
    server_hits = []

    class Handler(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            if self.path == "/page":
                body = b"<!doctype html><meta charset=utf-8><title>Request log fixture</title>"
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            server_hits.append(self.path)
            body = b"network response"
            self.send_response(200)
            self.send_header("Content-Type", "text/plain")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, format, *args):
            pass

    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    base_url = f"http://127.0.0.1:{server.server_port}"
    filter_rule = "||127.0.0.1^$xmlhttprequest"

    with tempfile.TemporaryDirectory(prefix="ladybird-content-blocking-log-") as directory:
        config = Path(directory) / "config"
        config.mkdir()
        (config / "Settings.json").write_text(
            json.dumps({"contentBlockers": {"enabled": True, "builtInLists": {"easyList": False}, "dynamicRules": "# retained by log action\n"}})
        )
        port = helpers["unused_port"]()
        process = subprocess.Popen([webdriver_binary, "--headless", "-l", "127.0.0.1", "-p", str(port), "--profile-path", directory])
        session = None
        try:
            helpers["wait_for_port"](port)
            session = helpers["create_session"](port)

            def command(path, body):
                status, payload, raw = helpers["request"](port, "POST", f"/session/{session}/{path}", body)
                assert status == 200, f"WebDriver {path} failed with HTTP {status}: {raw}"
                return payload["value"]

            def switch_to(handle):
                command("window", {"handle": handle})

            status, payload, raw = helpers["request"](port, "GET", f"/session/{session}/window")
            assert status == 200, raw
            settings_window = payload["value"]

            next_request_id = 1

            def next_id():
                nonlocal next_request_id
                value = next_request_id
                next_request_id += 1
                return value

            def set_filters(filters=filter_rule, overflow_exception_count=None):
                return command("execute/async", {
                    "script": """
                    const [filters, overflowExceptionCount, done] = arguments;
                    const source = overflowExceptionCount === null
                        ? filters
                        : [filters, Array(overflowExceptionCount).fill('example.com#@?#.unmatched:has-text(x)').join('\\n')].join('\\n');
                    const receive = event => {
                        if (event.detail.name !== 'loadSettings') return;
                        if (event.detail.data.contentBlockers?.customFilters !== source) return;
                        document.removeEventListener('WebUIMessage', receive);
                        done(true);
                    };
                    document.addEventListener('WebUIMessage', receive);
                    ladybird.sendMessage('setCustomContentBlockerFilters', source);
                    ladybird.sendMessage('loadCurrentSettings');
                    """,
                    "args": [filters, overflow_exception_count],
                })

            def refresh_settings():
                return command("execute/async", {
                    "script": """
                    const done = arguments[0];
                    const receive = event => {
                        if (event.detail.name !== 'loadSettings') return;
                        document.removeEventListener('WebUIMessage', receive);
                        done(event.detail.data.contentBlockers.proceduralCosmeticsStatus);
                    };
                    document.addEventListener('WebUIMessage', receive);
                    ladybird.sendMessage('loadCurrentSettings');
                    """,
                    "args": [],
                })

            def set_logging(enabled):
                result = command("execute/async", {
                    "script": """
                    const [enabled, done] = arguments;
                    const receive = event => {
                        if (event.detail.name !== 'contentBlockingLogResult') return;
                        if (event.detail.data.enabled !== enabled) return;
                        document.removeEventListener('WebUIMessage', receive);
                        done(event.detail.data);
                    };
                    document.addEventListener('WebUIMessage', receive);
                    const checkbox = document.querySelector('#content-blocking-log-enabled');
                    if (checkbox.checked !== enabled) {
                        checkbox.checked = enabled;
                        checkbox.dispatchEvent(new Event('change', {bubbles: true}));
                    } else {
                        document.removeEventListener('WebUIMessage', receive);
                        done({success: true, enabled});
                    }
                    """,
                    "args": [enabled],
                })
                assert result.get("success") is True, result
                assert result.get("enabled") is enabled, result
                return result

            def clear_log():
                result = command("execute/async", {
                    "script": """
                    const done = arguments[0];
                    const receive = event => {
                        if (event.detail.name !== 'contentBlockingLogResult') return;
                        if (event.detail.data.message !== 'Request log cleared.') return;
                        document.removeEventListener('WebUIMessage', receive);
                        done(event.detail.data);
                    };
                    document.addEventListener('WebUIMessage', receive);
                    document.querySelector('#clear-content-blocking-log').click();
                    """,
                    "args": [],
                })
                assert result.get("success") is True, result
                return result

            def load_log():
                request_id = next_id()
                result = command("execute/async", {
                    "script": """
                    const [requestId, done] = arguments;
                    const receive = event => {
                        if (event.detail.name !== 'contentBlockingLogPage') return;
                        if (event.detail.data.requestId !== requestId) return;
                        document.removeEventListener('WebUIMessage', receive);
                        done(event.detail.data);
                    };
                    document.addEventListener('WebUIMessage', receive);
                    ladybird.sendMessage('loadContentBlockingLog', {requestId, cursor: null, limit: 100});
                    """,
                    "args": [request_id],
                })
                assert result.get("success") is True, result
                return result

            def blocked_fetch(token):
                return command("execute/async", {
                    "script": """
                    const token = arguments[0];
                    const done = arguments[1];
                    fetch(`/blocked?token=${encodeURIComponent(token)}`)
                        .then(() => done({rejected: false}))
                        .catch(() => done({rejected: true}));
                    """,
                    "args": [token],
                })

            def dashboard_blocking_stats():
                return command("execute/async", {
                    "script": """
                    const done = arguments[0];
                    let completed = false;
                    const finish = data => {
                        if (completed) return;
                        completed = true;
                        clearTimeout(timeout);
                        document.removeEventListener('WebUIMessage', receive);
                        done(data);
                    };
                    const timeout = setTimeout(() => finish(null), 5000);
                    const receive = event => {
                        if (event.detail.name === 'dashboardStats') finish(event.detail.data);
                    };
                    document.addEventListener('WebUIMessage', receive);
                    ladybird.sendMessage('getDashboardStats', {includeStackSummaries: false});
                    """,
                    "args": [],
                })

            def wait_for_reported_blocking_count(count, expected_epoch=None):
                deadline = time.monotonic() + 10
                latest = None
                while time.monotonic() < deadline:
                    latest = dashboard_blocking_stats()
                    if latest is not None:
                        reported = latest.get("reportedBlockedDecisionCount")
                        epoch = latest.get("blockingStatisticsEpoch")
                        if reported is not None and int(reported) >= count and (expected_epoch is None or epoch == expected_epoch):
                            return latest
                    time.sleep(0.1)
                raise AssertionError(f"Timed out waiting for reported blocked count {count} in epoch {expected_epoch}: {latest}")

            def settle_capture_policy():
                command("execute/async", {"script": "setTimeout(arguments[0], 100)", "args": []})

            def wait_for_blocked_entry(token):
                deadline = time.monotonic() + 10
                matched_entry = None
                while time.monotonic() < deadline:
                    page = load_log()
                    matched_entry = next((entry for entry in page.get("entries", [])
                        if entry.get("action") == "Block" and entry.get("destination") == f"{base_url}/blocked"), None)
                    if matched_entry is not None:
                        assert token not in json.dumps(matched_entry), matched_entry
                        break
                    time.sleep(0.1)
                if matched_entry is None:
                    raise AssertionError(f"Timed out waiting for the blocked request log row for {token!r}")

                # Use the page's actual refresh handler so its correlated request ID
                # is active when the WebUI response updates the rendered rows.
                command("execute/sync", {
                    "script": "document.querySelector('#refresh-content-blocking-log').click()",
                    "args": [],
                })
                rendered = ""
                while time.monotonic() < deadline:
                    rendered = command("execute/sync", {
                        "script": "return document.querySelector('#content-blocking-log-entries').textContent",
                        "args": [],
                    })
                    if "Block" in rendered and f"{base_url}/blocked" in rendered:
                        return page
                    time.sleep(0.1)
                raise AssertionError(f"Captured row did not render in Settings UI for {token!r}: {rendered!r}")

            def wait_for_policy_current():
                deadline = time.monotonic() + 10
                latest = None
                while time.monotonic() < deadline:
                    latest = load_log()
                    if latest.get("policySyncState") == "current":
                        return latest
                    time.sleep(0.1)
                raise AssertionError(f"Content-blocker policy did not become current: {latest}")

            def preview_log_rule(entry_handle, action, lifetime="permanent"):
                return command("execute/async", {
                    "script": """
                    const [entryHandle, action, lifetime, done] = arguments;
                    const row = [...document.querySelectorAll('.content-blocking-log-entry')]
                        .find(candidate => candidate.dataset.actionHandle === entryHandle);
                    if (!row) return done({success: false, message: 'row not found'});
                    let completed = false;
                    const finish = value => {
                        if (completed) return;
                        completed = true;
                        clearTimeout(timeout);
                        document.removeEventListener('WebUIMessage', receive);
                        done(value);
                    };
                    const timeout = setTimeout(() => finish({
                        success: false,
                        timeout: true,
                        status: row.querySelector('[role="status"]')?.textContent ?? '',
                        buttonDisabled: row.querySelector('button')?.disabled ?? null,
                    }), 3000);
                    const selects = row.querySelectorAll('select');
                    selects[0].value = action;
                    selects[1].value = lifetime;
                    // The page generates its own correlation ID for the real click. This fixture is
                    // sequential, so capture that action's next matching response by message name.
                    const receive = event => {
                        if (event.detail.name !== 'dynamicRuleFromLogPreview') return;
                        finish(event.detail.data);
                    };
                    document.addEventListener('WebUIMessage', receive);
                    [...row.querySelectorAll('button')].find(button => button.textContent === 'Create rule…').click();
                    """,
                    "args": [entry_handle, action, lifetime],
                })

            def apply_log_rule(entry_handle, action, lifetime="permanent"):
                return command("execute/async", {
                    "script": """
                    const [entryHandle, action, lifetime, done] = arguments;
                    const row = [...document.querySelectorAll('.content-blocking-log-entry')]
                        .find(candidate => candidate.dataset.actionHandle === entryHandle);
                    if (!row) return done({success: false, message: 'row not found'});
                    let completed = false;
                    const finish = value => {
                        if (completed) return;
                        completed = true;
                        clearTimeout(timeout);
                        document.removeEventListener('WebUIMessage', receive);
                        done(value);
                    };
                    const timeout = setTimeout(() => finish({
                        success: false,
                        timeout: true,
                        status: row.querySelector('[role="status"]')?.textContent ?? '',
                    }), 3000);
                    const receive = event => {
                        if (event.detail.name !== 'dynamicRuleFromLogResult') return;
                        document.removeEventListener('WebUIMessage', receive);
                        finish(event.detail.data);
                    };
                    document.addEventListener('WebUIMessage', receive);
                    const selects = row.querySelectorAll('select');
                    selects[0].value = action;
                    selects[1].value = lifetime;
                    [...row.querySelectorAll('button')].find(button => button.textContent === `${lifetime === 'temporary' ? 'Apply session' : 'Save profile'} ${action.toUpperCase()} rule`).click();
                    """,
                    "args": [entry_handle, action, lifetime],
                })

            def revert_temporary_rule(temporary_handle):
                return command("execute/async", {
                    "script": """
                    const [handle, done] = arguments;
                    const row = [...document.querySelectorAll('#temporary-dynamic-content-blocking-rules .content-blocking-log-entry')]
                        .find(candidate => candidate.dataset.temporaryHandle === handle);
                    if (!row) return done({success: false, message: 'temporary rule row not found'});
                    const receive = event => {
                        if (event.detail.name !== 'temporaryDynamicRuleResult') return;
                        document.removeEventListener('WebUIMessage', receive);
                        done(event.detail.data);
                    };
                    document.addEventListener('WebUIMessage', receive);
                    row.querySelector('button').click();
                    """,
                    "args": [temporary_handle],
                })

            def wait_for_log_action(action, required_path):
                deadline = time.monotonic() + 10
                while time.monotonic() < deadline:
                    page = load_log()
                    found = next((entry for entry in reversed(page.get("entries", []))
                        if entry.get("action") == action and entry.get("destination", "").endswith(required_path)), None)
                    if found is not None:
                        command("execute/sync", {
                            "script": "document.querySelector('#refresh-content-blocking-log').click()",
                            "args": [],
                        })
                        return found
                    time.sleep(0.1)
                raise AssertionError(f"Timed out waiting for {action} log row for {required_path}")

            command("timeouts", {"script": 15000})
            command("url", {"url": "about:settings#blocking"})
            set_filters()
            set_logging(False)
            settle_capture_policy()

            page_window = command("window/new", {"type": "tab"})["handle"]
            switch_to(page_window)
            command("url", {"url": f"{base_url}/page"})

            dashboard_window = command("window/new", {"type": "tab"})["handle"]
            switch_to(dashboard_window)
            command("url", {"url": "about:newtab"})
            dashboard_ready = command("execute/async", {
                "script": """
                const done = arguments[0];
                const deadline = Date.now() + 5000;
                const check = () => {
                    if (document.querySelector('[data-widget=\"blocking\"]')) return done(true);
                    if (Date.now() >= deadline) return done(false);
                    setTimeout(check, 25);
                };
                check();
                """,
                "args": [],
            })
            assert dashboard_ready is True, dashboard_ready
            initial_blocking_stats = dashboard_blocking_stats()
            assert initial_blocking_stats is not None and initial_blocking_stats.get("reportedBlockedDecisionCount") == "0", initial_blocking_stats
            initial_statistics_epoch = initial_blocking_stats.get("blockingStatisticsEpoch")
            assert isinstance(initial_statistics_epoch, str) and initial_statistics_epoch != "0", initial_blocking_stats

            switch_to(page_window)
            unlogged_fetch = blocked_fetch("reported-while-logging-off")
            assert unlogged_fetch.get("rejected") is True, unlogged_fetch
            assert server_hits == [], f"Blocked request unexpectedly reached server with detailed logging off: {server_hits}"
            switch_to(settings_window)
            unlogged_log = load_log()
            assert unlogged_log.get("enabled") is False and unlogged_log.get("entries") == [] and unlogged_log.get("entryCount") == 0, unlogged_log
            switch_to(dashboard_window)
            first_reported_block = wait_for_reported_blocking_count(1, initial_statistics_epoch)
            assert first_reported_block.get("reportedBlockedDecisionCount") == "1", first_reported_block
            blocking_widget_text = command("execute/sync", {
                "script": "return document.querySelector('[data-widget=\"blocking\"] .widget-content').textContent",
                "args": [],
            })
            assert "Reported blocked decisions" in blocking_widget_text and "This session since reset" in blocking_widget_text, blocking_widget_text

            # Logging toggles do not reset or double-count the independent reported total.
            switch_to(settings_window)
            set_logging(True)
            settle_capture_policy()
            switch_to(dashboard_window)
            after_logging_enabled = dashboard_blocking_stats()
            assert after_logging_enabled.get("reportedBlockedDecisionCount") == "1" and after_logging_enabled.get("blockingStatisticsEpoch") == initial_statistics_epoch, after_logging_enabled
            switch_to(settings_window)
            set_logging(False)
            settle_capture_policy()
            switch_to(dashboard_window)
            after_logging_disabled = dashboard_blocking_stats()
            assert after_logging_disabled.get("reportedBlockedDecisionCount") == "1" and after_logging_disabled.get("blockingStatisticsEpoch") == initial_statistics_epoch, after_logging_disabled

            # Explicit log clear advances the independent statistics epoch and zeroes its total.
            switch_to(settings_window)
            clear_log()
            settle_capture_policy()
            switch_to(dashboard_window)
            deadline = time.monotonic() + 10
            cleared_stats = None
            while time.monotonic() < deadline:
                cleared_stats = dashboard_blocking_stats()
                if cleared_stats is not None and cleared_stats.get("blockingStatisticsEpoch") != initial_statistics_epoch:
                    break
                time.sleep(0.1)
            assert cleared_stats is not None and cleared_stats.get("reportedBlockedDecisionCount") == "0", cleared_stats
            cleared_epoch = cleared_stats.get("blockingStatisticsEpoch")
            assert isinstance(cleared_epoch, str) and cleared_epoch != initial_statistics_epoch, cleared_stats

            switch_to(page_window)
            post_clear_fetch = blocked_fetch("reported-after-clear")
            assert post_clear_fetch.get("rejected") is True, post_clear_fetch
            assert server_hits == [], f"Blocked request unexpectedly reached server after clear: {server_hits}"
            switch_to(dashboard_window)
            post_clear_report = wait_for_reported_blocking_count(1, cleared_epoch)
            assert post_clear_report.get("reportedBlockedDecisionCount") == "1", post_clear_report
            switch_to(settings_window)
            post_clear_log = load_log()
            assert post_clear_log.get("enabled") is False and post_clear_log.get("entries") == [] and post_clear_log.get("entryCount") == 0, post_clear_log
            set_logging(True)
            settle_capture_policy()

            switch_to(page_window)
            first_fetch = blocked_fetch("secret-query-value")
            assert first_fetch.get("rejected") is True, first_fetch
            assert server_hits == [], f"Blocking filter did not stop network request: {server_hits}"
            switch_to(settings_window)
            log_page = wait_for_blocked_entry("secret-query-value")
            assert log_page.get("enabled") is True, log_page
            assert log_page.get("policySyncState") == "current", log_page
            assert log_page.get("entryCount", 0) >= 1, log_page
            entry = next(entry for entry in log_page["entries"] if entry["action"] == "Block" and entry["destination"] == f"{base_url}/blocked")
            assert "secret-query-value" not in json.dumps(entry), entry
            assert "token" not in entry["destination"], entry
            # adblock-rust formats this as zero-based source index and line, followed by the original raw filter line.
            # This fixture installs its sole custom-filter source at index 0, line 0.
            assert entry.get("filter") == f"0:0: {filter_rule}", f"Static matched-filter attribution was not retained: {entry}"
            # blocking.js is an ES module, so its status formatter is intentionally not
            # exposed as a window global. Exercise the public rendered status instead.
            visible_status = command("execute/sync", {"script": "return document.querySelector('#content-blocking-log-status').textContent", "args": []})
            assert visible_status == "Recording is on for this browsing session.", visible_status
            first_action_state = command("execute/sync", {
                "script": "const button = document.querySelector('.content-blocking-log-entry button'); return button ? {disabled: button.disabled, label: button.textContent} : null",
                "args": [],
            })
            assert first_action_state == {"disabled": False, "label": "Create rule…"}, first_action_state
            assert refresh_settings() == "available"
            procedural_status = command("execute/sync", {"script": "return document.querySelector('#content-blocking-procedural-status').textContent", "args": []})
            assert procedural_status == "Procedural cosmetic filtering is available for the acknowledged combined rules.", procedural_status

            first_entry = next(entry for entry in log_page["entries"] if entry["action"] == "Block" and entry["destination"] == f"{base_url}/blocked")
            assert isinstance(first_entry.get("actionHandle"), str), first_entry
            assert first_entry["actionHandle"].count(":") == 3, first_entry
            preview = preview_log_rule(first_entry["actionHandle"], "allow")
            assert preview.get("success") is True, preview
            assert preview.get("sourceHost") == "127.0.0.1" and preview.get("destinationHost") == "127.0.0.1", preview
            preview_text = command("execute/sync", {
                "script": "return document.querySelector('.content-blocking-log-rule-review').textContent",
                "args": [],
            })
            assert "subdomains" in preview_text and "any port" in preview_text and "any resource type" in preview_text, preview_text
            assert "normal and private windows" in preview_text, preview_text
            applied_allow = apply_log_rule(first_entry["actionHandle"], "allow")
            assert applied_allow.get("success") is True, applied_allow
            assert "# retained by log action" in applied_allow.get("rules", ""), applied_allow
            assert "127.0.0.1 127.0.0.1 * allow" in applied_allow.get("rules", ""), applied_allow
            assert applied_allow.get("policySyncState") in ("current", "updating"), applied_allow
            wait_for_policy_current()

            switch_to(page_window)
            allowed_fetch = blocked_fetch("after-log-allow")
            assert allowed_fetch.get("rejected") is False, allowed_fetch
            assert server_hits == ["/blocked?token=after-log-allow"], server_hits

            switch_to(settings_window)
            noop_preview = preview_log_rule(first_entry["actionHandle"], "noop")
            assert noop_preview.get("success") is True, noop_preview
            applied_noop = apply_log_rule(first_entry["actionHandle"], "noop")
            assert applied_noop.get("success") is True, applied_noop
            assert "127.0.0.1 127.0.0.1 * noop" in applied_noop.get("rules", ""), applied_noop
            wait_for_policy_current()

            switch_to(page_window)
            noop_fetch = blocked_fetch("after-log-noop")
            assert noop_fetch.get("rejected") is True, noop_fetch
            assert server_hits == ["/blocked?token=after-log-allow"], server_hits

            switch_to(settings_window)
            set_filters("@@||127.0.0.1^$xmlhttprequest")
            wait_for_policy_current()
            switch_to(page_window)
            exception_fetch = blocked_fetch("after-log-block")
            assert exception_fetch.get("rejected") is False, exception_fetch
            switch_to(settings_window)
            exception_entry = wait_for_log_action("Allow", "/blocked")
            block_preview = preview_log_rule(exception_entry["actionHandle"], "block")
            assert block_preview.get("success") is True, block_preview
            applied_block = apply_log_rule(exception_entry["actionHandle"], "block")
            assert applied_block.get("success") is True, applied_block
            assert "127.0.0.1 127.0.0.1 * block" in applied_block.get("rules", ""), applied_block
            wait_for_policy_current()
            switch_to(page_window)
            blocked_by_dynamic = blocked_fetch("after-log-blocked")
            assert blocked_by_dynamic.get("rejected") is True, blocked_by_dynamic
            assert server_hits == ["/blocked?token=after-log-allow", "/blocked?token=after-log-block"], server_hits

            stale_handle = exception_entry["actionHandle"]
            switch_to(settings_window)
            rules_before_stale_action = command("execute/sync", {"script": "return document.querySelector('#dynamic-content-blocking-rules').value", "args": []})
            clear_log()
            stale_request_id = next_id()
            stale_result = command("execute/async", {
                "script": """
                const [entryHandle, requestId, done] = arguments;
                const receive = event => {
                    if (event.detail.name !== 'dynamicRuleFromLogResult') return;
                    if (event.detail.data.requestId !== requestId) return;
                    document.removeEventListener('WebUIMessage', receive);
                    done(event.detail.data);
                };
                document.addEventListener('WebUIMessage', receive);
                ladybird.sendMessage('createDynamicRuleFromContentBlockingLog', {requestId, entryHandle, action: 'allow'});
                """,
                "args": [stale_handle, stale_request_id],
            })
            assert stale_result.get("success") is False, stale_result
            rules_after_stale_action = command("execute/sync", {"script": "return document.querySelector('#dynamic-content-blocking-rules').value", "args": []})
            assert rules_after_stale_action == rules_before_stale_action, stale_result

            clear_log()
            settle_capture_policy()
            empty_page = load_log()
            assert empty_page.get("entries") == [] and empty_page.get("entryCount") == 0, empty_page
            assert empty_page.get("enabled") is True, empty_page

            switch_to(page_window)
            hits_before_second_fetch = list(server_hits)
            second_fetch = blocked_fetch("second-secret")
            assert second_fetch.get("rejected") is True, second_fetch
            assert server_hits == hits_before_second_fetch, f"Blocked request unexpectedly reached server: {server_hits}"
            switch_to(settings_window)
            wait_for_blocked_entry("second-secret")
            second_page = load_log()
            assert second_page.get("entryCount", 0) >= 1, second_page
            second_entry = next(entry for entry in reversed(second_page["entries"]) if entry["action"] == "Block")
            temp_preview = preview_log_rule(second_entry["actionHandle"], "allow", "temporary")
            assert temp_preview.get("success") is True, temp_preview
            temp_preview_text = command("execute/sync", {"script": "return document.querySelector('.content-blocking-log-rule-review').textContent", "args": []})
            assert "current browsing session" in temp_preview_text and "disappears when that session ends" in temp_preview_text, temp_preview_text
            applied_temp = apply_log_rule(second_entry["actionHandle"], "allow", "temporary")
            assert applied_temp.get("success") is True and applied_temp.get("lifetime") == "temporary", applied_temp
            assert "rules" not in applied_temp and applied_temp.get("temporaryRules"), applied_temp
            wait_for_policy_current()
            switch_to(page_window)
            temp_allowed = blocked_fetch("temporary-allow")
            assert temp_allowed.get("rejected") is False, temp_allowed
            switch_to(settings_window)
            reverted_temp = revert_temporary_rule(applied_temp["temporaryHandle"])
            assert reverted_temp.get("success") is True and reverted_temp.get("temporaryRules") == [], reverted_temp
            wait_for_policy_current()
            switch_to(page_window)
            temp_reverted_block = blocked_fetch("temporary-reverted")
            assert temp_reverted_block.get("rejected") is True, temp_reverted_block
            switch_to(settings_window)

            # Force the bounded combined procedural exception cap after the ordinary network assertions.
            # The UI must report the parser outcome separately from per-list/update status.
            set_filters(overflow_exception_count=4097)
            deadline = time.monotonic() + 10
            latest_log = None
            while time.monotonic() < deadline:
                latest_log = load_log()
                if latest_log.get("policySyncState") == "current":
                    break
                time.sleep(0.1)
            assert latest_log and latest_log.get("policySyncState") == "current", latest_log

            assert refresh_settings() == "unavailable"
            procedural_status = command("execute/sync", {"script": "return document.querySelector('#content-blocking-procedural-status').textContent", "args": []})
            assert procedural_status == "Procedural cosmetic filtering is unavailable for the acknowledged combined rules because a safety limit was exceeded. Standard CSS and network filtering remain active.", procedural_status

            set_logging(False)
            # The policy update is sent to the WebContent page asynchronously; allow it to arrive before navigation.
            switch_to(page_window)
            command("execute/async", {"script": "setTimeout(arguments[0], 100)", "args": []})
            hits_before_logging_disabled_fetch = list(server_hits)
            still_blocked_fetch = command("execute/async", {
                "script": """
                const done = arguments[0];
                fetch('/blocked?token=after-disable')
                    .then(() => done({rejected: false}))
                    .catch(() => done({rejected: true}));
                """,
                "args": [],
            })
            assert still_blocked_fetch.get("rejected") is True, still_blocked_fetch
            assert server_hits == hits_before_logging_disabled_fetch, f"Disabling logging changed filtering behavior: {server_hits}"
            switch_to(settings_window)
            off_page = load_log()
            assert off_page.get("enabled") is False, off_page
            assert "policySyncState" not in off_page, off_page
            assert off_page.get("entries") == [] and off_page.get("entryCount") == 0, off_page

            # Seed one live temporary exception immediately before process restart;
            # it must affect this session but must not appear in persisted profile rules.
            set_logging(True)
            switch_to(page_window)
            seed_for_restart = blocked_fetch("temporary-session-only-seed")
            assert seed_for_restart.get("rejected") is True, seed_for_restart
            switch_to(settings_window)
            pre_restart_page = wait_for_blocked_entry("temporary-session-only-seed")
            assert pre_restart_page.get("enabled") is True, pre_restart_page
            restart_entry = next(entry for entry in reversed(pre_restart_page["entries"]) if entry["action"] == "Block")
            temp_restart_preview = preview_log_rule(restart_entry["actionHandle"], "allow", "temporary")
            assert temp_restart_preview.get("success") is True, temp_restart_preview
            temp_before_restart = apply_log_rule(restart_entry["actionHandle"], "allow", "temporary")
            assert temp_before_restart.get("success") is True, temp_before_restart
            wait_for_policy_current()
            switch_to(page_window)
            temp_before_restart_fetch = blocked_fetch("temporary-before-restart")
            assert temp_before_restart_fetch.get("rejected") is False, temp_before_restart_fetch

            # Reopen the same isolated temporary profile and verify that the saved rule
            # survives process restart and still blocks the matching request.
            status, payload, raw = helpers["request"](port, "DELETE", f"/session/{session}")
            assert status == 200 and payload == {"value": None}, f"Delete Session failed: {raw}"
            session = None
            process.terminate()
            process.wait(timeout=10)
            process = subprocess.Popen([webdriver_binary, "--headless", "-l", "127.0.0.1", "-p", str(port), "--profile-path", directory])
            helpers["wait_for_port"](port)
            session = helpers["create_session"](port)

            status, payload, raw = helpers["request"](port, "GET", f"/session/{session}/window")
            assert status == 200, raw
            settings_window = payload["value"]
            command("url", {"url": "about:settings#blocking"})
            restarted_log = load_log()
            assert restarted_log.get("temporaryDynamicRules") == [], restarted_log
            persisted_rules = command("execute/async", {
                "script": """
                    const done = arguments[0];
                    const receive = event => {
                        if (event.detail.name !== 'loadSettings' || !event.detail.data.contentBlockers) return;
                        document.removeEventListener('WebUIMessage', receive);
                        done(event.detail.data.contentBlockers.dynamicRules ?? '');
                    };
                    document.addEventListener('WebUIMessage', receive);
                    ladybird.sendMessage('loadCurrentSettings');
                """,
                "args": [],
            })
            assert "# retained by log action" in persisted_rules, persisted_rules
            assert "127.0.0.1 127.0.0.1 * allow" in persisted_rules, persisted_rules
            assert "127.0.0.1 127.0.0.1 * noop" in persisted_rules, persisted_rules
            assert "127.0.0.1 127.0.0.1 * block" in persisted_rules, persisted_rules

            restarted_page_window = command("window/new", {"type": "tab"})["handle"]
            switch_to(restarted_page_window)
            command("url", {"url": f"{base_url}/page"})
            settle_capture_policy()
            hits_before_restarted_block = list(server_hits)
            restarted_fetch = blocked_fetch("after-restart")
            assert restarted_fetch.get("rejected") is True, restarted_fetch
            assert server_hits == hits_before_restarted_block, f"Persisted block rule did not survive restart: {server_hits}"

            # WebDriver's standard new-window endpoint creates only ordinary contexts.
            # This fixture has no browser-chrome private-window action, so an actual
            # private-session WebUI rejection remains outside its coverage.
            switch_to(settings_window)
        finally:
            if session is not None:
                helpers["request"](port, "DELETE", f"/session/{session}")
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
            server.shutdown()
            server.server_close()
        if process.returncode not in (0, -15):
            raise RuntimeError(f"WebDriver exited with status {process.returncode}")


def main():
    parser = argparse.ArgumentParser(description="Verify opt-in, redacted content-blocking request logging")
    parser.add_argument("webdriver_binary")
    args = parser.parse_args()
    run_test(args.webdriver_binary)


if __name__ == "__main__":
    main()
