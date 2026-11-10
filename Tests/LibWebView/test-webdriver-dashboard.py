#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

import argparse
import base64
import json
import re
import runpy
import subprocess
import tempfile
from pathlib import Path

helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-delete-session.py")))


def run_test(webdriver_binary, screenshot_path=None):
    with tempfile.TemporaryDirectory(prefix="ladybird-dashboard-") as directory:
        config = Path(directory) / "config"
        config.mkdir()
        (config / "Bookmarks.json").write_text(
            json.dumps(
                {
                    "version": 1,
                    "items": [
                        *[
                            {"id": f"fixture-safe-{index}", "type": "bookmark", "title": f"Dashboard fixture site {index}", "url": f"https://example{index}.test/"}
                            for index in range(1, 6)
                        ],
                        {"id": "fixture-unsafe", "type": "bookmark", "title": "Unsafe fixture site", "url": "javascript:alert(1)"},
                    ],
                }
            )
        )
        port = helpers["unused_port"]()
        process = subprocess.Popen(
            [webdriver_binary, "--headless", "-l", "127.0.0.1", "-p", str(port), "--profile-path", directory]
        )
        session = None
        try:
            helpers["wait_for_port"](port)
            session = helpers["create_session"](port)

            def command(path, body):
                status, payload, raw = helpers["request"](port, "POST", f"/session/{session}/{path}", body)
                assert status == 200, f"WebDriver {path} failed with HTTP {status}: {raw}"
                return payload["value"]

            def script(source, *args):
                return command("execute/sync", {"script": source, "args": list(args)})

            def wait_for(source, *args):
                return command(
                    "execute/async",
                    {
                        "script": """
                        const [predicate, values, done] = arguments;
                        const started = Date.now();
                        const poll = () => {
                            let result;
                            try { result = (new Function(...values.map((_, i) => `arg${i}`), `return (${predicate})`))(...values); }
                            catch (error) { return done({error: String(error)}); }
                            if (result) return done({result});
                            if (Date.now() - started > 15000) return done({timeout: true, href: location.href, title: document.title});
                            setTimeout(poll, 50);
                        };
                        poll();
                        """,
                        "args": [source, list(args)],
                    },
                )

            command("timeouts", {"script": 20000})
            command("window/rect", {"width": 1400, "height": 900})
            command("url", {"url": "about:newtab"})
            ready = wait_for("document.querySelector('#favorites-strip') && document.querySelector('#widget-grid textarea[aria-label=\"Dashboard notes\"]')")
            assert ready.get("result"), f"New Tab dashboard did not become ready: {ready}"
            stack_scope = wait_for("document.querySelector('[data-widget=\"stacks\"] .widget-content')?.textContent.includes('Stack summaries are unavailable for this tab.')")
            # The standalone WebDriver view has no BrowserWindow logical-tab binding;
            # stack data must remain unavailable rather than inventing an empty window.
            assert stack_scope.get("result"), f"Open stacks did not report the unbound WebDriver view: {stack_scope}"

            initial = script("""
                return {
                    title: document.querySelector('h1')?.textContent.trim(),
                    favoriteSummary: document.querySelector('#favorites-summary')?.textContent,
                    favorites: [...document.querySelectorAll('#favorites-strip a')].map(link => ({
                        title: link.querySelector('span:not(.favorite-icon)')?.textContent,
                        href: link.href,
                    })),
                    visibleWidgets: [...document.querySelectorAll('#widget-grid [data-widget]')].map(node => node.dataset.widget),
                    notes: document.querySelector('#widget-grid textarea[aria-label="Dashboard notes"]')?.value,
                };
            """)
            assert initial["title"] == "New tab", initial
            assert "5 saved sites" in initial["favoriteSummary"], initial
            assert initial["favorites"] == [
                {"title": f"Dashboard fixture site {index}", "href": f"https://example{index}.test/"}
                for index in range(1, 6)
            ], initial
            assert {"resources", "clock", "notes", "blocking", "stacks"}.issubset(initial["visibleWidgets"]), initial
            assert initial["notes"] == "", initial

            centered = script("""
                const strip = document.querySelector('#favorites-strip');
                const links = [...strip.querySelectorAll('a')];
                const bounds = strip.getBoundingClientRect();
                const first = links[0].getBoundingClientRect();
                const last = links.at(-1).getBoundingClientRect();
                return {
                    viewportWidth: innerWidth,
                    scrollWidth: strip.scrollWidth,
                    clientWidth: strip.clientWidth,
                    flexWrap: getComputedStyle(strip).flexWrap,
                    firstLeft: first.left,
                    lastRight: last.right,
                    stripLeft: bounds.left,
                    stripRight: bounds.right,
                    groupCenter: (first.left + last.right) / 2,
                    stripCenter: (bounds.left + bounds.right) / 2,
                };
            """)
            assert centered["scrollWidth"] <= centered["clientWidth"] + 1, centered
            assert abs(centered["groupCenter"] - centered["stripCenter"]) <= 2, centered
            assert centered["flexWrap"] == "nowrap", centered

            # Narrowing the real viewport keeps the same favorites in one row and makes both ends
            # reachable through horizontal scrolling instead of adding more grid rows.
            command("window/rect", {"width": 600, "height": 700})
            narrow = wait_for("innerWidth < 700 && document.querySelector('#favorites-strip').scrollWidth > document.querySelector('#favorites-strip').clientWidth")
            assert narrow.get("result"), f"Favorites did not become horizontally scrollable at narrow width: {narrow}"
            end_positions = script("""
                const strip = document.querySelector('#favorites-strip');
                const links = [...strip.querySelectorAll('a')];
                strip.scrollLeft = 0;
                const firstAtStart = links[0].getBoundingClientRect();
                strip.scrollLeft = strip.scrollWidth;
                const lastAtEnd = links.at(-1).getBoundingClientRect();
                const bounds = strip.getBoundingClientRect();
                const result = {
                    scrollLeftAtEnd: strip.scrollLeft,
                    maxScrollLeft: strip.scrollWidth - strip.clientWidth,
                    firstAtStartVisible: firstAtStart.left >= bounds.left - 1,
                    lastAtEndVisible: lastAtEnd.right <= bounds.right + 1,
                    count: links.length,
                };
                strip.scrollLeft = 0;
                document.querySelector('#favorites-folder').focus();
                return result;
            """)
            assert end_positions["maxScrollLeft"] > 0 and end_positions["scrollLeftAtEnd"] > 0, end_positions
            assert end_positions["firstAtStartVisible"] and end_positions["lastAtEndVisible"], end_positions
            assert end_positions["count"] == 5, end_positions
            for _ in range(5):
                command("actions", {"actions": [{"type": "key", "id": "favorites-keyboard", "actions": [
                    {"type": "keyDown", "value": "\ue004"}, {"type": "keyUp", "value": "\ue004"},
                ]}]})
            keyboard_focus = script("""
                const strip = document.querySelector('#favorites-strip');
                const links = [...strip.querySelectorAll('a')];
                return {
                    focusedLast: document.activeElement === links.at(-1),
                    focusVisible: document.activeElement.matches(':focus-visible'),
                    outlineStyle: getComputedStyle(document.activeElement).outlineStyle,
                    scrollLeft: strip.scrollLeft,
                    maxScrollLeft: strip.scrollWidth - strip.clientWidth,
                };
            """)
            assert keyboard_focus["focusedLast"] and keyboard_focus["focusVisible"], keyboard_focus
            assert keyboard_focus["outlineStyle"] != "none", keyboard_focus
            assert keyboard_focus["scrollLeft"] > 0 and keyboard_focus["maxScrollLeft"] > 0, keyboard_focus
            command("window/rect", {"width": 1400, "height": 900})

            script("""
                const notes = document.querySelector('#widget-grid textarea[aria-label="Dashboard notes"]');
                notes.value = 'Dashboard persistence fixture';
                notes.dispatchEvent(new Event('input', {bubbles: true}));
                const stacks = [...document.querySelectorAll('#widget-visibility label')]
                    .find(label => label.textContent.includes('Open stacks'))?.querySelector('input');
                stacks.checked = false;
                stacks.dispatchEvent(new Event('change', {bubbles: true}));
            """)
            saved = wait_for("document.querySelector('#dashboard-status')?.textContent === 'Saved'")
            assert saved.get("result"), f"Dashboard changes were not acknowledged: {saved}"
            persisted = script("""
                return {
                    notes: document.querySelector('#widget-grid textarea[aria-label="Dashboard notes"]')?.value,
                    stacksVisible: Boolean(document.querySelector('#widget-grid [data-widget="stacks"]')),
                    favoriteSummary: document.querySelector('#favorites-summary')?.textContent,
                };
            """)
            assert persisted["notes"] == "Dashboard persistence fixture", persisted
            assert not persisted["stacksVisible"], persisted

            command("url", {"url": "about:blank"})
            command("url", {"url": "about:newtab"})
            restored = wait_for("document.querySelector('#widget-grid textarea[aria-label=\"Dashboard notes\"]')?.value === 'Dashboard persistence fixture'")
            assert restored.get("result"), f"Saved dashboard state did not reload: {restored}"
            assert script("return !document.querySelector('#widget-grid [data-widget=\"stacks\"]')"), "Widget visibility did not persist"

            script("window.confirm = () => true; document.querySelector('#reset-dashboard').click();")
            reset = wait_for("document.querySelector('#dashboard-status')?.textContent === 'Default dashboard restored'")
            assert reset.get("result"), f"Dashboard reset was not acknowledged: {reset}"
            reset_state = script("""
                return {
                    notes: document.querySelector('#widget-grid textarea[aria-label="Dashboard notes"]')?.value,
                    stacksVisible: Boolean(document.querySelector('#widget-grid [data-widget="stacks"]')),
                    summary: document.querySelector('#favorites-summary')?.textContent,
                };
            """)
            assert reset_state["notes"] == "" and reset_state["stacksVisible"], reset_state

            command("url", {"url": "about:blank"})
            command("url", {"url": "about:newtab"})
            reset_persisted = wait_for("document.querySelector('#widget-grid textarea[aria-label=\"Dashboard notes\"]')?.value === ''")
            assert reset_persisted.get("result"), f"Reset state did not persist: {reset_persisted}"
            assert script("return Boolean(document.querySelector('#widget-grid [data-widget=\"stacks\"]'))"), "Default widgets did not persist after reset"

            # Keep two pages loaded at one store revision, then let the first
            # commit before the stale second page edits. Its draft must remain
            # visible, while the shared store keeps the first page's value.
            _, current_window, _ = helpers["request"](port, "GET", f"/session/{session}/window")
            first_handle = current_window["value"]
            second_handle = command("window/new", {"type": "tab"})["handle"]
            command("window", {"handle": second_handle})
            command("url", {"url": "about:newtab"})
            second_ready = wait_for("document.querySelector('#widget-grid textarea[aria-label=\"Dashboard notes\"]')")
            assert second_ready.get("result"), f"Second dashboard page did not load: {second_ready}"

            command("window", {"handle": first_handle})
            script("""
                const notes = document.querySelector('#widget-grid textarea[aria-label="Dashboard notes"]');
                notes.value = 'First dashboard page wins';
                notes.dispatchEvent(new Event('input', {bubbles: true}));
            """)
            first_saved = wait_for("document.querySelector('#dashboard-status')?.textContent === 'Saved'")
            assert first_saved.get("result"), f"First dashboard page did not save: {first_saved}"

            command("window", {"handle": second_handle})
            script("""
                const notes = document.querySelector('#widget-grid textarea[aria-label="Dashboard notes"]');
                notes.value = 'Stale dashboard page draft';
                notes.dispatchEvent(new Event('input', {bubbles: true}));
            """)
            conflict = wait_for("document.querySelector('#dashboard-status')?.textContent.includes('changed in another tab')")
            assert conflict.get("result"), f"Stale dashboard page did not get a visible conflict: {conflict}"
            assert script("return document.querySelector('#widget-grid textarea[aria-label=\"Dashboard notes\"]')?.value") == "Stale dashboard page draft", "Conflict discarded the stale page's draft"

            command("window", {"handle": first_handle})
            command("url", {"url": "about:blank"})
            command("url", {"url": "about:newtab"})
            winner_loaded = wait_for("document.querySelector('#widget-grid textarea[aria-label=\"Dashboard notes\"]')?.value === 'First dashboard page wins'")
            assert winner_loaded.get("result"), f"Stale page overwrote the first dashboard save: {winner_loaded}"

            # Exercise the resources sparkline with native-shaped dashboardStats messages. The page
            # must retain only the newest 120 samples, display unavailable values honestly, and stop
            # sampling when its page or all stats-consuming widgets are hidden.
            native_samples = wait_for("Number(document.querySelector('[data-widget=\"resources\"] [data-resource-sample-count]')?.dataset.resourceSampleCount) > 0")
            assert native_samples.get("result"), f"Native resource samples did not reach the dashboard: {native_samples}"
            native_trend = script("""
                const trend = document.querySelector('[data-widget="resources"] [data-resource-sample-count]');
                return {
                    count: Number(trend.dataset.resourceSampleCount),
                    cpu: trend.querySelector('.resource-trend-metric')?.textContent,
                    memory: trend.querySelectorAll('.resource-trend-metric')[1]?.textContent,
                    plottedPoints: trend.querySelectorAll('svg.resource-sparkline circle, svg.resource-sparkline polyline').length,
                };
            """)
            assert native_trend["count"] > 0 and native_trend["plottedPoints"] > 0, native_trend
            assert "Latest:" in native_trend["cpu"] and "Latest: Unavailable" not in native_trend["memory"], native_trend
            if screenshot_path is not None:
                # Make the optional visual receipt show a short real trend. This runs before
                # synthetic WebUIMessage injection below, so these retained samples came from
                # the browser's native stats polling path.
                populated_trend = wait_for("Number(document.querySelector('[data-widget=\"resources\"] [data-resource-sample-count]')?.dataset.resourceSampleCount) >= 3")
                assert populated_trend.get("result"), f"Three native resource poll samples did not reach the dashboard: {populated_trend}"
                destination = Path(screenshot_path).resolve()
                assert not destination.is_relative_to(Path(directory).resolve()), "Dashboard screenshot must be outside the temporary profile"
                script("document.querySelector('[data-widget=\"resources\"]')?.scrollIntoView({block: 'center'});")
                status, payload, raw = helpers["request"](port, "GET", f"/session/{session}/screenshot")
                assert status == 200, f"Dashboard screenshot failed with HTTP {status}: {raw}"
                png = base64.b64decode(payload["value"])
                assert png.startswith(b"\x89PNG\r\n\x1a\n"), "Dashboard screenshot is not a PNG"
                destination.write_bytes(png)
            script("""
                window.__dashboardStatsPollCount = 0;
                window.__dashboardSaveAckCount = 0;
                const nativeSendMessage = ladybird.sendMessage.bind(ladybird);
                ladybird.sendMessage = function(name, data) {
                    if (name === 'getDashboardStats') window.__dashboardStatsPollCount++;
                    return nativeSendMessage(name, data);
                };
                document.addEventListener('WebUIMessage', event => {
                    if (event.detail?.name === 'dashboardSaved') window.__dashboardSaveAckCount++;
                });
                for (let index = 0; index < 130; ++index) {
                    document.dispatchEvent(new CustomEvent('WebUIMessage', {detail: {name: 'dashboardStats', data: {
                        label: 'Whole-browser process usage (shared estimate), not per-tab memory',
                        cpuPercent: 10 + index / 10,
                        memoryBytes: (index + 1) * 1024 * 1024,
                    }}}));
                }
                const trend = document.querySelector('[data-widget="resources"] [data-resource-sample-count]');
                const metrics = [...trend.querySelectorAll('.resource-trend-metric')].map(row => row.textContent);
                window.__resourceTrendBounded = {
                    count: Number(trend.dataset.resourceSampleCount),
                    cpu: metrics[0],
                    memory: metrics[1],
                    svgCount: trend.querySelectorAll('svg.resource-sparkline').length,
                };
                document.dispatchEvent(new CustomEvent('WebUIMessage', {detail: {name: 'dashboardStats', data: {cpuPercent: null, memoryBytes: null}}}));
                window.__resourceTrendUnavailable = [...document.querySelectorAll('[data-widget="resources"] .resource-trend-metric')]
                    .map(row => row.textContent);
            """)
            trend = script("return window.__resourceTrendBounded")
            assert trend["count"] == 120 and trend["svgCount"] == 2, trend
            assert "Latest: 22.9%" in trend["cpu"], trend
            cpu_range = re.search(r"Range ([0-9.]+)% to 22\.9%", trend["cpu"])
            assert cpu_range and 10.0 <= float(cpu_range.group(1)) <= 22.9, trend
            assert "Latest: 130.0 MiB" in trend["memory"], trend
            memory_range = re.search(r"Range ([0-9.]+) MiB to 130\.0 MiB", trend["memory"])
            assert memory_range and 11.0 <= float(memory_range.group(1)) <= 130.0, trend
            unavailable = script("return window.__resourceTrendUnavailable")
            assert all("Latest: Unavailable" in value for value in unavailable), unavailable
            invalid_metrics = script("""
                document.dispatchEvent(new CustomEvent('WebUIMessage', {detail: {name: 'dashboardStats', data: {
                    cpuPercent: Number.NaN,
                    memoryBytes: -1,
                }}}));
                return {
                    summaries: [...document.querySelectorAll('[data-widget="resources"] .resource-trend-metric')].map(row => row.textContent),
                    currentCpu: [...document.querySelectorAll('[data-widget="resources"] .stat-list dt')]
                        .find(term => term.textContent === 'CPU')?.nextElementSibling.textContent,
                };
            """)
            assert all("Latest: Unavailable" in value for value in invalid_metrics["summaries"]), invalid_metrics
            assert invalid_metrics["currentCpu"] == "Unavailable", invalid_metrics

            gap_check = script("""
                const originalVisibility = document.visibilityState;
                const originalSend = ladybird.sendMessage;
                Object.defineProperty(document, 'visibilityState', {configurable: true, value: 'hidden'});
                document.dispatchEvent(new Event('visibilitychange'));
                ladybird.sendMessage = function(name, data) {
                    if (name === 'getDashboardStats') return;
                    return originalSend.call(ladybird, name, data);
                };
                Object.defineProperty(document, 'visibilityState', {configurable: true, value: 'visible'});
                document.dispatchEvent(new Event('visibilitychange'));
                let simulatedElapsed = performance.now();
                const oldOwnDescriptor = Object.getOwnPropertyDescriptor(performance, 'now');
                const deliver = (cpuPercent, memoryBytes) => document.dispatchEvent(new CustomEvent('WebUIMessage', {detail: {
                    name: 'dashboardStats', data: {cpuPercent, memoryBytes},
                }}));
                try {
                    Object.defineProperty(performance, 'now', {configurable: true, value: () => simulatedElapsed});
                    deliver(30, 140 * 1024 * 1024);
                    simulatedElapsed += 3000;
                    deliver(31, 141 * 1024 * 1024);
                } finally {
                    if (oldOwnDescriptor) Object.defineProperty(performance, 'now', oldOwnDescriptor);
                    else delete performance.now;
                    ladybird.sendMessage = originalSend;
                    Object.defineProperty(document, 'visibilityState', {configurable: true, value: originalVisibility});
                    document.dispatchEvent(new Event('visibilitychange'));
                }
                const rows = [...document.querySelectorAll('[data-widget="resources"] .resource-trend-metric')];
                return {
                    cpu: rows[0].textContent,
                    separatedPoints: rows[0].querySelectorAll('svg.resource-sparkline circle').length,
                };
            """)
            assert "gap shown without connecting the samples" in gap_check["cpu"] and gap_check["separatedPoints"] >= 2, gap_check

            visibility = script("""
                Object.defineProperty(document, 'visibilityState', {configurable: true, value: 'hidden'});
                document.dispatchEvent(new Event('visibilitychange'));
                return {
                    count: Number(document.querySelector('[data-widget="resources"] [data-resource-sample-count]').dataset.resourceSampleCount),
                    polls: window.__dashboardStatsPollCount,
                };
            """)
            assert visibility["count"] == 0, visibility
            hidden_check = command("execute/async", {"script": "const done = arguments[arguments.length - 1]; setTimeout(() => done(window.__dashboardStatsPollCount), 1250);", "args": []})
            assert hidden_check == visibility["polls"], {"hiddenBefore": visibility, "hiddenAfter": hidden_check}
            script("Object.defineProperty(document, 'visibilityState', {configurable: true, value: 'visible'}); document.dispatchEvent(new Event('visibilitychange'));")
            resumed = wait_for("window.__dashboardStatsPollCount > arguments[0]", visibility["polls"])
            assert resumed.get("result"), f"Visible resources widget did not resume polling: {resumed}"
            wait_for("Number(document.querySelector('[data-widget=\"resources\"] [data-resource-sample-count]')?.dataset.resourceSampleCount) > 0")

            saved_acks = script("return window.__dashboardSaveAckCount")
            script("""
                for (const name of ['Browser resources', 'Content blocking', 'Open stacks']) {
                    const checkbox = [...document.querySelectorAll('#widget-visibility label')]
                        .find(label => label.textContent.includes(name))?.querySelector('input');
                    if (checkbox?.checked) checkbox.click();
                }
            """)
            settings_saved = wait_for("window.__dashboardSaveAckCount > arguments[0]", saved_acks)
            assert settings_saved.get("result"), f"Hidden stats widgets were not acknowledged: {settings_saved}"
            widget_hidden_polls = script("return window.__dashboardStatsPollCount")
            widget_hidden_check = command("execute/async", {"script": "const done = arguments[arguments.length - 1]; setTimeout(() => done(window.__dashboardStatsPollCount), 1250);", "args": []})
            assert widget_hidden_check == widget_hidden_polls, {"widgetsHidden": widget_hidden_polls, "after": widget_hidden_check}

            saved_acks = script("return window.__dashboardSaveAckCount")
            script("""
                for (const name of ['Browser resources', 'Content blocking', 'Open stacks']) {
                    const checkbox = [...document.querySelectorAll('#widget-visibility label')]
                        .find(label => label.textContent.includes(name))?.querySelector('input');
                    if (checkbox && !checkbox.checked) checkbox.click();
                }
            """)
            widgets_restored = wait_for("window.__dashboardSaveAckCount > arguments[0]", saved_acks)
            assert widgets_restored.get("result"), f"Stats widgets did not restore: {widgets_restored}"

            # Simulate the public WebUI save acknowledgement at native u64 max.
            # This tests the UI's bounded increment behavior without exposing its
            # module-private helpers on window or mutating internal bindings.
            script("""
                document.dispatchEvent(new CustomEvent('WebUIMessage', {
                    detail: {name: 'dashboardSaved', data: {revision: '18446744073709551615', storeRevision: '18446744073709551615'}}
                }));
                const notes = document.querySelector('#widget-grid textarea[aria-label="Dashboard notes"]');
                notes.value = 'draft at revision limit';
                notes.dispatchEvent(new Event('input', {bubbles: true}));
            """)
            save_limit = wait_for("document.querySelector('#dashboard-status')?.textContent.includes('revision limit reached')")
            assert save_limit.get("result"), f"Save at the native revision limit was not rejected visibly: {save_limit}"
            script("window.confirm = () => true; document.querySelector('#reset-dashboard').click();")
            reset_limit = wait_for("document.querySelector('#dashboard-status')?.textContent.includes('revision limit reached')")
            assert reset_limit.get("result"), f"Reset at the native revision limit was not rejected visibly: {reset_limit}"

            status, payload, raw = helpers["request"](port, "DELETE", f"/session/{session}")
            assert status == 200 and payload == {"value": None}, f"Delete Session failed: {raw}"
            session = None
        finally:
            if session is not None:
                helpers["request"](port, "DELETE", f"/session/{session}")
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
        if process.returncode not in (0, -15):
            raise RuntimeError(f"WebDriver exited with status {process.returncode}")


def main():
    parser = argparse.ArgumentParser(description="Exercise New Tab dashboard persistence in a fresh headless Ladybird profile")
    parser.add_argument("webdriver_binary")
    parser.add_argument("--screenshot", type=Path, help="Optional PNG output path for the populated resources trend")
    args = parser.parse_args()
    run_test(args.webdriver_binary, args.screenshot)


if __name__ == "__main__":
    main()
