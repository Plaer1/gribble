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
        (config / "Settings.json").write_text(json.dumps({
            "appearance": {"newTabBackground": {"enabled": True, "pattern": "clanker-emoji-drift"}}
        }))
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
                        {
                            "id": "fixture-stack-folder",
                            "type": "folder",
                            "title": "Dashboard fixture stack",
                            "children": [
                                {"id": "fixture-stack-child-1", "type": "bookmark", "title": "Stack child one", "url": "file:///tmp/ladybird-dashboard-stack-child-1.html"},
                                {"id": "fixture-stack-child-2", "type": "bookmark", "title": "Stack child two", "url": "file:///tmp/ladybird-dashboard-stack-child-2.html"},
                            ],
                        },
                    ],
                }
            )
        )
        bookmarks_before_independent_edit = (config / "Bookmarks.json").read_bytes()
        process, port = helpers["launch_webdriver"](webdriver_binary, "--profile-path", directory)
        session = None
        try:
            status, payload, raw = helpers["request"](
                port,
                "POST",
                "/session",
                {"capabilities": {"alwaysMatch": {"ladybird:headless": False}}},
            )
            session_value = payload.get("value")
            session = session_value.get("sessionId") if isinstance(session_value, dict) else None
            assert status == 200 and session, f"Native-window WebDriver session failed with HTTP {status}: {raw}"

            def command(path, body):
                status, payload, raw = helpers["request"](port, "POST", f"/session/{session}/{path}", body)
                assert status == 200, f"WebDriver {path} failed with HTTP {status}: {raw}"
                return payload["value"]

            def script(source, *args):
                return command("execute/sync", {"script": source, "args": list(args)})

            def click_selector(selector):
                status, payload, raw = helpers["request"](
                    port,
                    "POST",
                    f"/session/{session}/element",
                    {"using": "css selector", "value": selector},
                )
                assert status == 200, f"Could not find native dashboard control {selector}: {raw}"
                element_id = payload["value"]["element-6066-11e4-a52e-4f735466cecf"]
                status, payload, raw = helpers["request"](
                    port,
                    "POST",
                    f"/session/{session}/element/{element_id}/click",
                    {},
                )
                assert status == 200, f"Could not click native dashboard control {selector}: {raw}"
                return payload["value"]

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
            backdrop = wait_for("""
                document.documentElement.hasAttribute('data-ladybird-window-emoji-backdrop')
                && getComputedStyle(document.documentElement).backgroundColor === 'rgba(0, 0, 0, 0)'
                && getComputedStyle(document.body).backgroundColor === 'rgba(0, 0, 0, 0)'
                && !document.querySelector('#ladybird-browser-background-host, .dashboard-effect-canvas')
            """)
            assert backdrop.get("result"), f"Dashboard created its own backdrop or hid the window scene: {backdrop}"
            stack_scope = wait_for("""
                (() => {
                const stacks = document.querySelector('[data-widget="stacks"] .widget-content')?.textContent || '';
                const resources = document.querySelector('[data-widget="resources"] .widget-content')?.textContent || '';
                const blocking = document.querySelector('[data-widget="blocking"] .widget-content')?.textContent || '';
                return stacks.includes('No stacks in this window.')
                    && resources.includes('Whole-browser process usage')
                    && resources.includes('every 5 seconds while this dashboard is visible')
                    && resources.includes('Logical tabs')
                    && blocking.includes('Enabled subscriptions');
                })()
            """)
            assert stack_scope.get("result"), f"Native window-backed dashboard statistics did not arrive: {stack_scope}"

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
            assert initial["favoriteSummary"] == "0 favorites", initial
            assert initial["favorites"] == [], initial
            independent = script("""
                document.querySelector('#dashboard-customize').open = true;
                document.querySelector('#favorites-customize').open = true;
                document.querySelector('#favorite-title').value = 'Independent fixture';
                document.querySelector('#favorite-url').value = 'https://independent.example.test/';
                document.querySelector('#favorite-editor-form').requestSubmit();
                return true;
            """)
            assert independent, "Could not add independent favorite"
            independent_saved = wait_for("document.querySelector('#favorites-summary')?.textContent === '1 favorite'")
            assert independent_saved.get("result"), f"Independent favorite did not render: {independent_saved}"
            independent_state = script("return JSON.parse(document.querySelector('#favorites-strip a')?.href ? JSON.stringify({href: document.querySelector('#favorites-strip a').href, source: document.querySelector('#favorites-source').value}) : '{}')")
            assert independent_state == {"href": "https://independent.example.test/", "source": "favorites"}, independent_state
            script("""
                document.querySelector('#favorite-manage-list li button').click();
                document.querySelector('#favorite-title').value = 'Edited independent fixture';
                document.querySelector('#favorite-url').value = 'https://edited.example.test/';
                document.querySelector('#favorite-editor-form').requestSubmit();
            """)
            edited = wait_for("document.querySelector('#favorites-strip a')?.href === 'https://edited.example.test/' && document.querySelector('#favorites-strip a')?.title === 'Edited independent fixture'")
            assert edited.get("result"), f"Independent favorite edit did not apply: {edited}"
            script("""
                document.querySelector('#favorite-title').value = 'Second independent';
                document.querySelector('#favorite-url').value = 'about:blank';
                document.querySelector('#favorite-editor-form').requestSubmit();
            """)
            second_added = wait_for("document.querySelectorAll('#favorite-manage-list li').length === 2 && [...document.querySelectorAll('#favorites-strip a')].some(link => link.href === 'about:blank')")
            assert second_added.get("result"), f"Second independent favorite did not render in the strip and editor: {second_added}"
            reordered = script("""
                const rows = [...document.querySelectorAll('#favorite-manage-list li')];
                rows[1].querySelectorAll('button')[1].click();
                return [...document.querySelectorAll('#favorite-manage-list li')].map(row => row.textContent.includes('Second independent'));
            """)
            assert reordered == [True, False], f"Independent favorites did not reorder: {reordered}"
            script("""
                const row = [...document.querySelectorAll('#favorite-manage-list li')].find(row => row.textContent.includes('Second independent'));
                if (!row) throw new Error('Reordered favorite row was not found');
                const remove = [...row.querySelectorAll('button')].find(button => button.textContent.trim() === 'Remove');
                if (!remove) throw new Error('Remove action was not found on the selected favorite');
                remove.click();
            """)
            one_left = wait_for("document.querySelectorAll('#favorite-manage-list li').length === 1")
            assert one_left.get("result"), f"Independent favorite removal did not apply: {one_left}"
            saved_independent = wait_for("document.querySelector('#dashboard-status')?.textContent === 'Saved'")
            assert saved_independent.get("result"), f"Independent favorites were not saved: {saved_independent}"
            assert (config / "Bookmarks.json").read_bytes() == bookmarks_before_independent_edit, "Independent favorites changed the shared bookmarks file"
            source_switch = script("document.querySelector('#favorites-source').value = 'bookmarks'; document.querySelector('#favorites-source').dispatchEvent(new Event('change', {bubbles:true})); return true;")
            assert source_switch, "Could not select bookmarks source"
            bookmark_root = wait_for("document.querySelector('#favorites-summary')?.textContent === '5 favorites from bookmarks'")
            assert bookmark_root.get("result"), f"Bookmark source did not load: {bookmark_root}"
            assert {"resources", "clock", "notes", "blocking", "stacks"}.issubset(initial["visibleWidgets"]), initial
            assert initial["notes"] == "", initial

            # Select a real bookmark folder and open it through the native dashboard action.
            # This proves the WebUI page has the exact BrowserWindow owner required for stack
            # summaries; the imported file URLs remain dormant and never issue network requests.
            folder_selection = script("""
                const folder = document.querySelector('#favorites-folder');
                folder.value = 'fixture-stack-folder';
                folder.dispatchEvent(new Event('change', {bubbles: true}));
                return {
                    selected: folder.value,
                    stackEnabled: !document.querySelector('#open-favorites-folder-background').disabled,
                };
            """)
            assert folder_selection["selected"] == "fixture-stack-folder", folder_selection
            assert folder_selection["stackEnabled"], folder_selection
            folder_favorites = wait_for("""
                (() => {
                const links = [...document.querySelectorAll('#favorites-strip a')];
                return links.length === 2 && links.map(link => link.title).join('|') === 'Stack child one|Stack child two';
                })()
            """)
            assert folder_favorites.get("result"), f"Folder selection did not update native bookmark favorites: {folder_favorites}"
            click_selector("#open-favorites-folder-background")
            folder_opened = wait_for("document.querySelector('#favorite-folder-action-status')?.textContent === 'Bookmark folder opened as a stack.'")
            assert folder_opened.get("result"), f"Native dashboard did not create a background folder stack: {folder_opened}"
            stack_summary = wait_for("""
                (() => {
                const item = [...document.querySelectorAll('[data-widget="stacks"] .stack-summary-list li')]
                    .find(row => row.querySelector('strong')?.textContent === 'Dashboard fixture stack');
                return item && item.textContent.includes('2 direct items') && item.textContent.includes('2 descendants');
                })()
            """)
            assert stack_summary.get("result"), f"NewTabPage did not report the native bookmark stack and children: {stack_summary}"
            folder_stats = script("""
                const entries = [...document.querySelectorAll('[data-widget="resources"] .stat-list dt')];
                const value = label => entries.find(entry => entry.textContent === label)?.nextElementSibling.textContent;
                const stackContent = document.querySelector('[data-widget="stacks"] .widget-content')?.textContent || '';
                return {stackCount: value('Stacks'), logicalTabs: value('Logical tabs'), stackContent};
            """)
            assert folder_stats["stackCount"] == "1" and int(folder_stats["logicalTabs"]) >= 3, folder_stats
            assert "Dashboard fixture stack" in folder_stats["stackContent"], folder_stats
            script("""
                const folder = document.querySelector('#favorites-folder');
                folder.value = '';
                folder.dispatchEvent(new Event('change', {bubbles: true}));
            """)
            root_favorites = wait_for("document.querySelector('#favorites-summary')?.textContent === '5 favorites from bookmarks'")
            assert root_favorites.get("result"), f"Root favorites did not return after the native stack action: {root_favorites}"

            reachability = script("""
                const strip = document.querySelector('#favorites-strip');
                const links = [...strip.querySelectorAll('a')];
                const bounds = strip.getBoundingClientRect();
                strip.scrollLeft = 0;
                const first = links[0].getBoundingClientRect();
                const firstReachableAtStart = first.left >= bounds.left - 1 && first.right <= bounds.right + 1;
                strip.scrollLeft = strip.scrollWidth;
                const last = links.at(-1).getBoundingClientRect();
                const maxScrollLeft = strip.scrollWidth - strip.clientWidth;
                const result = {
                    viewportWidth: innerWidth,
                    pageWidth: document.documentElement.clientWidth,
                    scrollWidth: strip.scrollWidth,
                    clientWidth: strip.clientWidth,
                    maxScrollLeft,
                    flexWrap: getComputedStyle(strip).flexWrap,
                    firstReachableAtStart,
                    lastReachableAtEnd: last.left >= bounds.left - 1 && last.right <= bounds.right + 1,
                    stripWithinViewport: bounds.left >= 0 && bounds.right <= innerWidth + 1,
                    count: links.length,
                };
                strip.scrollLeft = 0;
                return result;
            """)
            assert reachability["count"] == 5, reachability
            assert reachability["pageWidth"] <= reachability["viewportWidth"] + 1, reachability
            assert reachability["stripWithinViewport"], reachability
            assert reachability["flexWrap"] == "nowrap", reachability
            assert reachability["firstReachableAtStart"], reachability
            # This fixture deliberately uses five long bookmark titles, so the compact strip must
            # clip to its viewport and expose the final item through horizontal scrolling.
            assert reachability["maxScrollLeft"] > 0, reachability
            assert reachability["lastReachableAtEnd"], reachability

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
                links[0].focus();
                result.focusedFirst = document.activeElement === links[0];
                return result;
            """)
            assert end_positions["maxScrollLeft"] > 0 and end_positions["scrollLeftAtEnd"] > 0, end_positions
            assert end_positions["firstAtStartVisible"] and end_positions["lastAtEndVisible"], end_positions
            assert end_positions["count"] == 5, end_positions
            assert end_positions["focusedFirst"], end_positions
            for _ in range(4):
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
                document.querySelector('#dashboard-customize').open = true;
                document.querySelector('.widget-visibility-settings').open = true;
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

            # Turning off only the resource widget must leave stack/blocking updates usable
            # without requesting process snapshots; turning it back on opts into sampling.
            script("""
                window.__dashboardStatsPollCount = 0;
                window.__dashboardStatsRequestPayloads = [];
                window.__dashboardLatestStats = null;
                window.__dashboardSaveAckCount = 0;
                const nativeSendMessage = ladybird.sendMessage.bind(ladybird);
                ladybird.sendMessage = function(name, data) {
                    if (name === 'getDashboardStats') {
                        window.__dashboardStatsPollCount++;
                        window.__dashboardStatsRequestPayloads.push({
                            includeResourceStats: data?.includeResourceStats,
                            includeStackSummaries: data?.includeStackSummaries,
                        });
                    }
                    return nativeSendMessage(name, data);
                };
                document.addEventListener('WebUIMessage', event => {
                    if (event.detail?.name === 'dashboardStats') window.__dashboardLatestStats = event.detail.data;
                });
                document.addEventListener('WebUIMessage', event => {
                    if (event.detail?.name === 'dashboardSaved') window.__dashboardSaveAckCount++;
                });
            """)
            save_acks_before_resource_toggle = script("return window.__dashboardSaveAckCount")
            script("document.querySelector('#dashboard-customize').open = true; document.querySelector('.widget-visibility-settings').open = true;")
            resource_mode = script("""
                const checkboxFor = name => [...document.querySelectorAll('#widget-visibility label')]
                    .find(label => label.textContent.includes(name))?.querySelector('input');
                for (const name of ['Content blocking', 'Open stacks']) {
                    const checkbox = checkboxFor(name);
                    if (checkbox && !checkbox.checked) checkbox.click();
                }
                const resources = checkboxFor('Browser resources');
                if (!resources?.checked) throw new Error('Resource widget was not enabled for the opt-out check');
                resources.click();
                return true;
            """)
            assert resource_mode, "Could not turn off the resource widget through its visible control"
            no_resource_request = wait_for("window.__dashboardStatsRequestPayloads.some(request => request.includeResourceStats === false)")
            assert no_resource_request.get("result"), f"Stats request did not omit process snapshots while resources were off: {no_resource_request}"
            unavailable_without_resources = wait_for("window.__dashboardLatestStats?.processStatsAvailable === false && window.__dashboardLatestStats.cpuPercent === null && window.__dashboardLatestStats.memoryBytes === null")
            assert unavailable_without_resources.get("result"), f"Stats response did not report omitted process metrics as unavailable: {unavailable_without_resources}"
            resource_reenabled = script("""
                const checkbox = [...document.querySelectorAll('#widget-visibility label')]
                    .find(label => label.textContent.includes('Browser resources'))?.querySelector('input');
                if (!checkbox || checkbox.checked) throw new Error('Resource widget did not remain off after the opt-out check');
                checkbox.click();
                return true;
            """)
            assert resource_reenabled, "Could not restore the resource widget through its visible control"
            resource_request = wait_for("window.__dashboardStatsRequestPayloads.some(request => request.includeResourceStats === true)")
            assert resource_request.get("result"), f"Stats request did not opt into process snapshots when resources were enabled: {resource_request}"
            save_ack = wait_for("window.__dashboardSaveAckCount > arguments[0]", save_acks_before_resource_toggle)
            assert save_ack.get("result"), f"Resource visibility change was not persisted: {save_ack}"
            interval_check = script("""
                const delays = [];
                const originalSetInterval = window.setInterval;
                window.setInterval = function(callback, delay, ...args) {
                    delays.push(Number(delay));
                    return originalSetInterval.call(window, callback, delay, ...args);
                };
                try { document.dispatchEvent(new Event("visibilitychange")); } finally { window.setInterval = originalSetInterval; }
                return delays;
            """)
            assert 5000 in interval_check, f"Resource/stat polling did not use the visible five-second cadence: {interval_check}"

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
                    simulatedElapsed += 13000;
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
            hidden_check = command("execute/async", {"script": "const done = arguments[arguments.length - 1]; setTimeout(() => done(window.__dashboardStatsPollCount), 5250);", "args": []})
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
            widget_hidden_check = command("execute/async", {"script": "const done = arguments[arguments.length - 1]; setTimeout(() => done(window.__dashboardStatsPollCount), 5250);", "args": []})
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
    parser = argparse.ArgumentParser(description="Exercise New Tab dashboard persistence in a fresh native-window Ladybird profile")
    parser.add_argument("webdriver_binary")
    parser.add_argument("--screenshot", type=Path, help="Optional PNG output path for the populated resources trend")
    args = parser.parse_args()
    run_test(args.webdriver_binary, args.screenshot)


if __name__ == "__main__":
    main()
