#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

import argparse
import http.server
import json
import os
import runpy
import subprocess
import tempfile
import threading
import time

from pathlib import Path

helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-delete-session.py")))


def run_test(webdriver_binary):
    release_download = threading.Event()
    list_hits = []

    class Handler(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            if self.path == "/list":
                list_hits.append(self.path)
                release_download.wait(30)
                body = b"! Test filter list\n"
                content_type = "text/plain"
            else:
                body = b"<!doctype html><title>ordinary document</title><p>ordinary document</p>"
                content_type = "text/html; charset=utf-8"
            self.send_response(200)
            self.send_header("Content-Type", content_type)
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, format, *args):
            pass

    server = helpers["LocalHTTPServer"](("127.0.0.1", 0), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()

    with tempfile.TemporaryDirectory() as directory:
        config = Path(directory) / "config"
        config.mkdir()
        (config / "Settings.json").write_text(
            json.dumps(
                {
                    "contentBlockers": {
                        "enabled": True,
                    },
                    "backgroundNetworking": {
                        "features": {"contentBlockerSubscriptionUpdates": False},
                    },
                }
            )
        )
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
                assert status == 200, raw
                return payload["value"]

            def script(source, *args):
                return command("execute/sync", {"script": source, "args": list(args)})

            def change(name, data):
                return command(
                    "execute/async",
                    {
                        "script": """
                        const [name, data, done] = arguments;
                        document.addEventListener('WebUIMessage', function listener(event) {
                            if (event.detail.name !== 'loadSettings') return;
                            document.removeEventListener('WebUIMessage', listener);
                            done(event.detail.data);
                        });
                        ladybird.sendMessage(name, data);
                    """,
                        "args": [name, data],
                    },
                )

            command("url", {"url": "about:settings#advanced"})
            command(
                "execute/async",
                {
                    "script": """
                    const done = arguments[0];
                    function ready() { return document.querySelector('#config-list input[type=number]'); }
                    if (ready()) return done();
                    const observer = new MutationObserver(() => {
                        if (!ready()) return;
                        observer.disconnect();
                        done();
                    });
                    observer.observe(document.documentElement, {childList: true, subtree: true});
                """,
                    "args": [],
                },
            )
            script("""
                window.draftInput = document.querySelector('#config-list input[type=number]');
                draftInput.value = '999';
                draftInput.focus();
                document.querySelector('#dns-server').value = 'unfinished.example';
            """)

            changes = change("setAppearance", {"showBookmarksBar": "onNewTabPage"})
            assert set(changes) == {"appearance"}, changes
            assert changes["appearance"]["showBookmarksBar"] == "onNewTabPage"
            assert script("return document.querySelector('#show-bookmarks-bar').value;") == "onNewTabPage"
            saved_appearance = json.loads((config / "Settings.json").read_text())["appearance"]
            assert saved_appearance["showBookmarksBar"] == "onNewTabPage"
            assert script("""
                return draftInput === document.getElementById(draftInput.id)
                    && draftInput === document.activeElement && draftInput.value === '999'
                    && document.querySelector('#dns-server').value === 'unfinished.example';
            """), "An unrelated update replaced an unfinished edit"

            assert script("""
                return [...document.querySelectorAll('#horizontal-tab-min-width-preset option')].map(option => option.label);
            """) == ["Small", "Medium", "Large"], "Unexpected minimum tab width presets"
            assert script("return document.querySelector('#horizontal-tab-min-width-preset').value;") == "small"
            for preset in ("medium", "large", "small"):
                saved_preset = script(
                    """
                    const saved = new Promise(resolve => {
                        document.addEventListener('WebUIMessage', function onSettings({ detail }) {
                            if (detail.name !== 'loadSettings' || !detail.data.tabs) return;
                            document.removeEventListener('WebUIMessage', onSettings);
                            resolve(detail.data.tabs.horizontalTabSize);
                        });
                    });
                    const select = document.querySelector('#horizontal-tab-min-width-preset');
                    select.value = arguments[0];
                    select.dispatchEvent(new Event('change'));
                    return saved;
                """,
                    preset,
                )
                assert saved_preset == preset
                assert json.loads((config / "Settings.json").read_text())["tabs"]["horizontalTabSize"] == preset

            assert script("return document.querySelector('#vsync').checked && document.querySelector('#fps-cap').disabled")
            changes = change("setAppearance", {"fpsCap": 30, "vsync": False})
            assert changes["appearance"]["fpsCap"] == 30 and not changes["appearance"]["vsync"]
            assert script("return document.querySelector('#fps-cap').value === '30' && !document.querySelector('#fps-cap').disabled")
            assert json.loads((config / "Settings.json").read_text())["appearance"]["fpsCap"] == 30
            assert change("setAppearance", {"fpsCap": 1001})["appearance"]["fpsCap"] == 0
            change("setAppearance", {"fpsCap": 0, "vsync": True})

            # Software painting must not offer hardware modes, even after
            # restoring preferences from another computer.
            assert script("""
                return ['video-upscaling', 'canvas-upscaling'].every(id =>
                    Array.from(document.getElementById(id).options).every(o => o.value === '0' || o.disabled));
            """)
            changes = change("setAppearance", {"videoUpscaling": 6, "canvasUpscaling": 7, "videoFrameGeneration": True})
            assert changes["appearance"]["canvasUpscaling"] == 0
            assert script("return document.getElementById('video-upscaling').value") == "0"
            assert script("return document.getElementById('video-frame-generation').value") == "1"
            change("setAppearance", {"videoUpscaling": 0, "videoFrameGeneration": False})

            enabled_list_ids = script("""
                const lists = '#content-blocker-lists, #language-content-blocker-lists';
                return Array.from(document.querySelectorAll(lists)).flatMap(container =>
                    Array.from(container.querySelectorAll('input:checked'), input =>
                        input.id.slice('content-blocker-list-'.length)));
            """)
            for identifier in enabled_list_ids:
                change("setContentBlockerListEnabled", {"identifier": identifier, "enabled": False})
            assert script("""
                return !document.querySelector('#content-blocker-lists input:checked, #language-content-blocker-lists input:checked');
            """), "Fixture must disable the current catalog before testing an empty update"

            # No enabled lists means no download starts, and no loadSettings message is needed.
            no_list_update_state = command(
                "execute/async",
                {
                    "script": """
                    const done = arguments[0];
                    const button = document.querySelector('#update-content-blocker-lists');
                    button.click();
                    setTimeout(() => done({
                        disabled: button.disabled,
                        textContent: button.textContent,
                        innerText: button.innerText,
                        enabledListCount: document.querySelectorAll('#content-blocker-lists input[type=checkbox]:checked, #language-content-blocker-lists input[type=checkbox]:checked').length,
                    }), 100);
                """,
                    "args": [],
                },
            )
            assert not no_list_update_state["disabled"] and no_list_update_state["textContent"] == "Update enabled lists", f"An update with no eligible lists left the button waiting for a notification: {no_list_update_state}"

            variable = script("""
                const input = document.querySelector('#config-list input[type=checkbox]');
                return {name: input.id, value: !input.checked};
            """)
            changes = change("setConfigVariable", variable)
            assert set(changes) == {"configVariables", "configVariableDefinitions"}, changes
            assert script("return draftInput === document.getElementById(draftInput.id) && draftInput.value === '999';")

            # A false boolean must update its own section without clearing any other controls.
            assert change("setGlobalPrivacyControl", True) == {"globalPrivacyControl": True}
            assert change("setGlobalPrivacyControl", False) == {"globalPrivacyControl": False}
            assert script("return !document.querySelector('#global-privacy-control-toggle').checked;")

            engine = {"name": "Test custom engine", "url": "https://example.com/search?q=%s"}
            changes = change("addCustomSearchEngine", engine)
            assert set(changes) == {"searchEngine"}, changes
            added_engine = next((row for row in changes["searchEngine"]["custom"] if row.get("name") == engine["name"]), None)
            assert added_engine is not None, changes["searchEngine"].get("custom")
            assert added_engine["name"] == engine["name"] and added_engine["url"] == engine["url"], added_engine
            engine_id = added_engine.get("id")
            assert isinstance(engine_id, str) and engine_id, added_engine
            changes = change("removeCustomSearchEngine", {"id": engine_id})
            assert set(changes) == {"searchEngine"}, changes
            assert not any(row.get("id") == engine_id for row in changes["searchEngine"].get("custom", [])), changes["searchEngine"].get("custom")

            # Subscription progress polling only runs while the blocking panel is visible.
            script("document.querySelector('#tab-button-blocking').click();")
            changes = change("addCustomContentBlockerSubscription", f"http://127.0.0.1:{server.server_port}/list")
            assert set(changes) == {
                "contentBlockers",
                "contentBlockerLists",
                "contentBlockerListUpdateInProgress",
            }, changes
            assert changes["contentBlockerListUpdateInProgress"] is True
            assert script("return document.querySelector('#update-content-blocker-lists').disabled;")
            script("""
                window.finalSettingsChanges = new Promise(resolve => {
                    document.addEventListener('WebUIMessage', function listener(event) {
                        if (event.detail.name !== 'loadSettings') return;
                        if (event.detail.data.contentBlockerListUpdateInProgress !== false) return;
                        document.removeEventListener('WebUIMessage', listener);
                        resolve(event.detail.data);
                    });
                });
            """)
            release_download.set()
            final_changes = command(
                "execute/async",
                {"script": "window.finalSettingsChanges.then(arguments[0]);", "args": []},
            )
            required_changes = {"contentBlockerLists", "contentBlockerListUpdateInProgress"}
            allowed_changes = required_changes | {"contentBlockers"}
            assert required_changes.issubset(final_changes), final_changes
            assert set(final_changes).issubset(allowed_changes), final_changes
            assert any(item["lastUpdatedAt"] is not None for item in final_changes["contentBlockerLists"])
            assert script("return draftInput === document.getElementById(draftInput.id) && draftInput.value === '999';")

            # The only enabled subscription is the loopback fixture. Re-enabling
            # automatic updates skips a fresh list but recovers from clock skew.
            assert list_hits == ["/list"]
            change("setFilterListUpdatesEnabled", True)
            change("setFilterListUpdatesEnabled", False)
            assert list_hits == ["/list"]
            cache, = (Path(directory) / "data" / "ContentBlocking" / "Lists").glob("*.txt")
            future = time.time() + 2 * 86400
            os.utime(cache, (future, future))
            command("execute/async", {
                "script": """
                    const done = arguments[0];
                    document.addEventListener('WebUIMessage', function listener(event) {
                        if (event.detail.name !== 'loadSettings' || event.detail.data.contentBlockerListUpdateInProgress !== false) return;
                        document.removeEventListener('WebUIMessage', listener);
                        done();
                    });
                    ladybird.sendMessage('setFilterListUpdatesEnabled', true);
                """,
                "args": [],
            })
            assert list_hits == ["/list", "/list"]
            assert cache.stat().st_mtime < future
            change("setFilterListUpdatesEnabled", False)

            command("url", {"url": "about:welcome"})
            command(
                "execute/async",
                {
                    "script": """
                    const done = arguments[0];
                    const options = document.querySelector('#setup-options');
                    if (!options.disabled) return done();
                    const observer = new MutationObserver(() => {
                        if (options.disabled) return;
                        observer.disconnect();
                        done();
                    });
                    observer.observe(options, {attributes: true, attributeFilter: ['disabled']});
                """,
                    "args": [],
                },
            )
            changes = change("setSearchEngineSettings", {"engine": "Google", "suggestions": True})
            assert set(changes) == {"searchEngine"}, changes
            assert script("""
                return document.querySelector('input[name="search-engine"]:checked')?.value === 'Google'
                    && !document.querySelector('#start-browsing').disabled;
            """), "The welcome page did not apply a partial search setting"
            changes = change("setContentBlockerEnabled", False)
            assert set(changes) == {"contentBlockers"}, changes
            assert script("return !document.querySelector('#enable-content-blocking').checked;")

            # Seed this section explicitly because earlier fixture steps and the profile's
            # current Appearance state are unrelated to the tuned defaults under test.
            seeded_background = change("setAppearance", {"newTabBackground": {
                "baseColor": "",
                "enabled": False,
                "pattern": "clanker-emoji-drift",
                "color": "",
                "intensity": 0.65,
                "size": 2.3,
            }})
            seeded = seeded_background.get("appearance", {}).get("newTabBackground", {})
            assert seeded.get("pattern") == "clanker-emoji-drift" and seeded.get("enabled") is False, seeded_background
            assert abs(float(seeded.get("intensity", -1)) - 0.65) < 1e-9 and abs(float(seeded.get("size", -1)) - 2.3) < 1e-9, seeded_background

            # The Open Clank family follows the interface scheme on browser-owned pages,
            # independently of the website color-scheme preference.
            command("url", {"url": "about:settings#appearance"})
            settings_ready = command(
                "execute/async",
                {
                    "script": r"""
                    const done = arguments[0];
                    let latestAppearance;
                    const controls = () => ({
                        pattern: document.querySelector('#new-tab-background-pattern'),
                        enabled: document.querySelector('#new-tab-background-enabled'),
                        intensity: document.querySelector('#new-tab-background-intensity'),
                        size: document.querySelector('#new-tab-background-size'),
                        advanced: document.querySelector('#new-tab-background-advanced-controls'),
                    });
                    const sample = () => {
                        const current = controls();
                        return {
                            backend: latestAppearance?.newTabBackground && {
                                pattern: latestAppearance.newTabBackground.pattern,
                                enabled: latestAppearance.newTabBackground.enabled,
                                intensity: latestAppearance.newTabBackground.intensity,
                                size: latestAppearance.newTabBackground.size,
                            },
                            controls: {
                                pattern: current.pattern?.value,
                                enabled: current.enabled?.checked,
                                intensity: current.intensity?.value,
                                size: current.size?.value,
                                advancedOpen: current.advanced?.open,
                            },
                        };
                    };
                    const renderedSeededValues = () => {
                        const state = sample().controls;
                        return state.pattern === 'clanker-emoji-drift'
                            && state.enabled === false
                            && Number(state.intensity) === 100
                            && Number(state.size) === 100
                            && state.advancedOpen === true;
                    };
                    const backendSeededValues = () => {
                        const background = latestAppearance?.newTabBackground;
                        return background?.pattern === 'clanker-emoji-drift'
                            && background.enabled === false
                            && Math.abs(background.intensity - 0.65) < 1e-9
                            && Math.abs(background.size - 2.3) < 1e-9;
                    };
                    const finish = source => {
                        clearTimeout(timeout);
                        document.removeEventListener('WebUIMessage', listener);
                        done({ ready: true, source });
                    };
                    const listener = event => {
                        if (event.detail.name !== 'loadSettings') return;
                        latestAppearance = event.detail.data.appearance;
                        if (backendSeededValues() && renderedSeededValues()) finish('loadSettings');
                    };
                    const timeout = setTimeout(() => {
                        document.removeEventListener('WebUIMessage', listener);
                        done({ ready: false, state: sample() });
                    }, 10000);
                    document.addEventListener('WebUIMessage', listener);
                    // The preceding native setAppearance acknowledgement proved the seed was saved.
                    // If hydration beat this script, the fully matching rendered state is sufficient.
                    if (renderedSeededValues()) finish('rendered-seed');
                    """,
                    "args": [],
                },
            )
            assert settings_ready.get("ready") is True, settings_ready
            background_controls = command(
                "execute/async",
                {
                    "script": r"""
                    const done = arguments[0];
                    let lastObservedBackground = null;
                    const near = (actual, expected) => Number.isFinite(Number(actual)) && Math.abs(Number(actual) - expected) < 1e-9;
                    const waitForAppearance = (predicate, expected = 'Appearance controls') => new Promise((resolve, reject) => {
                        const timeout = setTimeout(() => {
                            document.removeEventListener('WebUIMessage', listener);
                            reject(new Error(`Timed out waiting for ${expected} to save; last background=${JSON.stringify(lastObservedBackground)}`));
                        }, 8000);
                        const listener = event => {
                            if (event.detail.name !== 'loadSettings') return;
                            const appearance = event.detail.data.appearance;
                            if (appearance?.newTabBackground)
                                lastObservedBackground = appearance.newTabBackground;
                            if (!appearance || !predicate(appearance)) return;
                            clearTimeout(timeout);
                            document.removeEventListener('WebUIMessage', listener);
                            resolve(appearance);
                        };
                        document.addEventListener('WebUIMessage', listener);
                    });
                    const changeAndWait = async (element, value, predicate) => {
                        if (!element?.isConnected) throw new Error('Refusing to dispatch a change on a detached settings control');
                        const expected = `${element.id || element.name || element.type}=${value}`;
                        const saved = waitForAppearance(predicate, expected);
                        if (element.type === 'checkbox') element.checked = value;
                        else element.value = value;
                        element.dispatchEvent(new Event('change', { bubbles: true }));
                        return saved;
                    };
                    (async () => {
                        const pattern = document.querySelector('#new-tab-background-pattern');
                        const enabled = document.querySelector('#new-tab-background-enabled');
                        let intensityGain = document.querySelector('#new-tab-background-intensity');
                        let sizeGain = document.querySelector('#new-tab-background-size');
                        if (pattern.value !== 'clanker-emoji-drift' || enabled.checked || Number(intensityGain.value) !== 100 || Number(sizeGain.value) !== 100)
                            throw new Error(`Tuned defaults are not presented correctly: ${JSON.stringify({ pattern: pattern.value, enabled: enabled.checked, intensity: intensityGain.value, size: sizeGain.value })}`);
                        const disclosure = document.querySelector('#new-tab-background-advanced-controls');
                        if (!disclosure.open) throw new Error('Live Emoji Drift defaults open the advanced controls');
                        for (const [key, expected] of Object.entries({ driftSpeed: 5, totalQuantity: 115, rotationSpeed: 5 })) {
                            const input = document.querySelector(`input#background-control-clanker-emoji-drift-${key}`);
                            const range = document.querySelector(`input#background-control-clanker-emoji-drift-${key}-range`);
                            if (!input || Number(input.value) !== expected || !range || Number(range.value) !== expected)
                                throw new Error(`Emoji Drift ${key} should default to ${expected}`);
                        }
                        await changeAndWait(intensityGain, intensityGain.min, appearance => appearance.newTabBackground?.intensity === 0);
                        intensityGain = document.querySelector('#new-tab-background-intensity');
                        await changeAndWait(intensityGain, '100', appearance => near(appearance.newTabBackground?.intensity, 0.65));
                        sizeGain = document.querySelector('#new-tab-background-size');
                        await changeAndWait(sizeGain, sizeGain.min, appearance => near(appearance.newTabBackground?.size, 0.25));
                        sizeGain = document.querySelector('#new-tab-background-size');
                        await changeAndWait(sizeGain, '100', appearance => near(appearance.newTabBackground?.size, 2.3));
                        await changeAndWait(pattern, 'clanker-matrix-rain', appearance => appearance.newTabBackground?.pattern === 'clanker-matrix-rain');
                        if (!disclosure.open) throw new Error('Live Matrix Rain defaults open the advanced controls');
                        let disclosureOpened;
                        const offStep = document.querySelector('input#background-control-clanker-matrix-rain-splashColorVariance');
                        if (!offStep) throw new Error('Matrix Rain splash color variance input did not render');
                        await changeAndWait(offStep, '0.31', appearance => near(appearance.newTabBackground?.controls?.['clanker-matrix-rain']?.splashColorVariance, 0.31));
                        const restoreOffStep = document.querySelector('input#background-control-clanker-matrix-rain-splashColorVariance');
                        await changeAndWait(restoreOffStep, '0.32', appearance => appearance.newTabBackground?.controls?.['clanker-matrix-rain']?.splashColorVariance === 0.32);
                        await changeAndWait(pattern, 'clanker-gem-drift', appearance => appearance.newTabBackground?.pattern === 'clanker-gem-drift');
                        disclosureOpened = waitForAppearance(appearance => appearance.newTabBackground?.controls?.['clanker-gem-drift']?.advancedSettings === true);
                        disclosure.querySelector('summary').click();
                        await disclosureOpened;
                        const gemSpeed = document.querySelector('input#background-control-clanker-gem-drift-driftSpeed');
                        await changeAndWait(gemSpeed, '275', appearance => appearance.newTabBackground?.controls?.['clanker-gem-drift']?.driftSpeed === 275);
                        const legacySize = document.querySelector('input#background-control-clanker-gem-drift-gemSizeVariation');
                        const sizeFloor = document.querySelector('input#background-control-clanker-gem-drift-gemSizeFloor');
                        const sizeCeiling = document.querySelector('input#background-control-clanker-gem-drift-gemSizeCeiling');
                        if (legacySize || !sizeFloor || !sizeCeiling || !near(sizeFloor.value, 44.44444444444444) || !near(sizeCeiling.value, 155.55555555555556))
                            throw new Error('Canonical particle bounds did not replace the visible legacy variation control');
                        await changeAndWait(sizeFloor, '0', appearance => appearance.newTabBackground?.controls?.['clanker-gem-drift']?.gemSizeFloor === 0);
                        const ceilingRangeAtZeroFloor = document.querySelector('input#background-control-clanker-gem-drift-gemSizeCeiling-range');
                        const ceilingNumberAtZeroFloor = document.querySelector('input#background-control-clanker-gem-drift-gemSizeCeiling');
                        if (ceilingRangeAtZeroFloor?.min !== '0' || ceilingNumberAtZeroFloor?.min !== '0')
                            throw new Error(`Ceiling minimum did not follow committed zero floor: ${JSON.stringify({ rangeMin: ceilingRangeAtZeroFloor?.min, numberMin: ceilingNumberAtZeroFloor?.min })}`);
                        const ceilingToTwenty = document.querySelector('input#background-control-clanker-gem-drift-gemSizeCeiling');
                        await changeAndWait(ceilingToTwenty, '20', appearance => appearance.newTabBackground?.controls?.['clanker-gem-drift']?.gemSizeFloor === 0 && appearance.newTabBackground?.controls?.['clanker-gem-drift']?.gemSizeCeiling === 20);
                        const floorRangeAfterCeiling = document.querySelector('input#background-control-clanker-gem-drift-gemSizeFloor-range');
                        const floorNumberAfterCeiling = document.querySelector('input#background-control-clanker-gem-drift-gemSizeFloor');
                        if (floorRangeAfterCeiling?.max !== '20' || floorNumberAfterCeiling?.max !== '20')
                            throw new Error(`Floor maximum did not follow committed ceiling 20: ${JSON.stringify({ rangeMax: floorRangeAfterCeiling?.max, numberMax: floorNumberAfterCeiling?.max })}`);
                        const restoreCeiling = document.querySelector('input#background-control-clanker-gem-drift-gemSizeCeiling');
                        await changeAndWait(restoreCeiling, '155.55555555555556', appearance => near(appearance.newTabBackground?.controls?.['clanker-gem-drift']?.gemSizeCeiling, 155.55555555555556));
                        const restoreFloor = document.querySelector('input#background-control-clanker-gem-drift-gemSizeFloor');
                        await changeAndWait(restoreFloor, '40', appearance => appearance.newTabBackground?.controls?.['clanker-gem-drift']?.gemSizeFloor === 40);
                        await changeAndWait(pattern, 'clanker-matrix-rain', appearance => appearance.newTabBackground?.pattern === 'clanker-matrix-rain');
                        const retainedValue = document.querySelector('#background-control-clanker-matrix-rain-splashColorVariance')?.value;
                        if (retainedValue !== '0.32') throw new Error(`Off-step setting was not retained across pattern switch: ${retainedValue}`);
                        const reset = waitForAppearance(appearance => appearance.newTabBackground?.controls?.['clanker-matrix-rain'] === undefined && appearance.newTabBackground?.controls?.['clanker-gem-drift']?.driftSpeed === 275 && appearance.newTabBackground?.controls?.['clanker-gem-drift']?.gemSizeFloor === 40);
                        document.querySelector('#new-tab-background-reset-controls').click();
                        const afterReset = await reset;
                        await changeAndWait(pattern, 'clanker-kene-weave', appearance => appearance.newTabBackground?.pattern === 'clanker-kene-weave');
                        if (!disclosure.open) throw new Error('Live Kene Weave defaults open the advanced controls');
                        const keneSpeedGain = document.querySelector('input#background-control-clanker-kene-weave-snakeSpeed');
                        const keneSpeedRange = document.querySelector('input#background-control-clanker-kene-weave-snakeSpeed-range');
                        if (!keneSpeedGain || Number(keneSpeedGain.value) !== 100 || !keneSpeedRange || Number(keneSpeedRange.value) !== 100)
                            throw new Error('Kene speed number and slider should display 100% for tuned raw speed35');
                        await changeAndWait(keneSpeedGain, '200', appearance => appearance.newTabBackground?.controls?.['clanker-kene-weave']?.snakeSpeed === 200);
                        let currentKeneSpeedGain = document.querySelector('input#background-control-clanker-kene-weave-snakeSpeed');
                        await changeAndWait(currentKeneSpeedGain, '100', appearance => appearance.newTabBackground?.controls?.['clanker-kene-weave']?.snakeSpeed === 100);
                        const variationToggle = document.querySelector('input[data-background-control-pattern="clanker-kene-weave"][data-background-control-key="snakeSpeedVariationToggle"]');
                        if (!variationToggle?.isConnected || variationToggle.checked !== true) throw new Error('Snake speed variation should remain enabled by its tuned default');
                        const variation = document.querySelector('input#background-control-clanker-kene-weave-snakeSpeedVariation');
                        if (!variation) throw new Error('Conditional snake speed variation input did not render');
                        await changeAndWait(variation, '45', appearance => appearance.newTabBackground?.controls?.['clanker-kene-weave']?.snakeSpeedVariation === 45);
                        const hideDependent = waitForAppearance(appearance => appearance.newTabBackground?.controls?.['clanker-kene-weave']?.snakeSpeedVariationToggle === false && appearance.newTabBackground?.controls?.['clanker-kene-weave']?.snakeSpeedVariation === 45);
                        const currentVariationToggle = document.querySelector('input[data-background-control-pattern="clanker-kene-weave"][data-background-control-key="snakeSpeedVariationToggle"]');
                        if (!currentVariationToggle?.isConnected || currentVariationToggle.checked !== true) throw new Error('Conditional toggle was not present in the current rendered control list');
                        currentVariationToggle.checked = false;
                        currentVariationToggle.dispatchEvent(new Event('change', { bubbles: true }));
                        const afterConditionalHide = await hideDependent;
                        const conditionalInputHidden = document.querySelector('#background-control-clanker-kene-weave-snakeSpeedVariation') === null;
                        await changeAndWait(pattern, 'clanker-starfield', appearance => appearance.newTabBackground?.pattern === 'clanker-starfield');
                        const headStyle = document.querySelector('#background-control-clanker-starfield-headStyle');
                        await changeAndWait(headStyle, 'ascii', appearance => appearance.newTabBackground?.controls?.['clanker-starfield']?.headStyle === 'ascii');
                        const density = document.querySelector('#background-control-clanker-starfield-density');
                        await changeAndWait(density, '6', appearance => appearance.newTabBackground?.controls?.['clanker-starfield']?.density === 6);
                        await changeAndWait(pattern, 'clanker-kene-weave', appearance => appearance.newTabBackground?.pattern === 'clanker-kene-weave');
                        await changeAndWait(pattern, 'clanker-starfield', appearance => appearance.newTabBackground?.pattern === 'clanker-starfield');
                        if (document.querySelector('#background-control-clanker-starfield-headStyle')?.value !== 'ascii'
                            || Number(document.querySelector('#background-control-clanker-starfield-density')?.value) !== 6)
                            throw new Error('Starfield controls were lost on switching backgrounds');
                        const resetStarfield = waitForAppearance(appearance => appearance.newTabBackground?.controls?.['clanker-starfield'] === undefined);
                        document.querySelector('#new-tab-background-reset-controls').click();
                        await resetStarfield;
                        if (document.querySelector('#background-control-clanker-starfield-headStyle')?.value !== 'point'
                            || Number(document.querySelector('#background-control-clanker-starfield-density')?.value) !== 2)
                            throw new Error('Starfield controls did not reset to defaults');
                        done({
                            pattern: afterConditionalHide.newTabBackground.pattern,
                            matrixControlsRemoved: afterReset.newTabBackground.controls?.['clanker-matrix-rain'] === undefined,
                            gemDriftSpeed: afterReset.newTabBackground.controls?.['clanker-gem-drift']?.driftSpeed,
                            gemDriftSizeFloor: afterReset.newTabBackground.controls?.['clanker-gem-drift']?.gemSizeFloor,
                            retainedConditionalValue: afterConditionalHide.newTabBackground.controls?.['clanker-kene-weave']?.snakeSpeedVariation,
                            conditionalInputHidden,
                        });
                    })().catch(error => done({ error: String(error), stack: error.stack }));
                    """,
                    "args": [],
                },
            )
            assert background_controls == {"pattern": "clanker-kene-weave", "matrixControlsRemoved": True, "gemDriftSpeed": 275, "gemDriftSizeFloor": 40, "retainedConditionalValue": 45, "conditionalInputHidden": True}, background_controls

            # Enabling the new-tab-only restriction from Never must persist an effective bar mode in one save.
            change("setAppearance", {"showBookmarksBar": "never", "bookmarksBarOnlyOnNewTab": False})
            bookmark_bar_update = command(
                "execute/async",
                {
                    "script": """
                    const done = arguments[0];
                    const listener = event => {
                        if (event.detail.name !== 'loadSettings') return;
                        const appearance = event.detail.data.appearance;
                        if (!appearance || appearance.showBookmarksBar !== 'always' || !appearance.bookmarksBarOnlyOnNewTab) return;
                        document.removeEventListener('WebUIMessage', listener);
                        done(appearance);
                    };
                    document.addEventListener('WebUIMessage', listener);
                    const toggle = document.querySelector('#bookmarks-bar-only-on-new-tab');
                    toggle.checked = true;
                    toggle.dispatchEvent(new Event('change', {bubbles: true}));
                    """,
                    "args": [],
                },
            )
            assert bookmark_bar_update.get("showBookmarksBar") == "always" and bookmark_bar_update.get("bookmarksBarOnlyOnNewTab") is True, bookmark_bar_update
            saved_bookmark_appearance = json.loads((Path(directory) / "config" / "Settings.json").read_text()).get("appearance", {})
            assert saved_bookmark_appearance.get("showBookmarksBar") == "always" and saved_bookmark_appearance.get("bookmarksBarOnlyOnNewTab") is True, saved_bookmark_appearance
            change("setAppearance", {"showBookmarksBar": "never", "bookmarksBarOnlyOnNewTab": False})

            changes = change("setAppearance", {"colorTheme": "open-clank", "interfaceTheme": "light", "websiteColorScheme": "dark"})
            assert changes.get("appearance", {}).get("colorTheme") == "open-clank", changes
            command("url", {"url": "about:newtab"})

            def wait_for_browser_theme(expected_page, expected_dark):
                return command(
                    "execute/async",
                    {
                        "script": "const [expectedPage, expectedDark, done] = arguments; const start = Date.now(); function check() { const actual = getComputedStyle(document.documentElement).getPropertyValue('--page').trim(); const dark = matchMedia('(prefers-color-scheme: dark)').matches; if (actual === expectedPage && dark === expectedDark) return done({page: actual, dark}); if (Date.now() - start > 5000) return done({page: actual, dark}); setTimeout(check, 25); } check();",
                        "args": [expected_page, expected_dark],
                    },
                )

            light_theme = wait_for_browser_theme("#F3EEDB", False)
            assert light_theme == {"page": "#F3EEDB", "dark": False}, light_theme

            command("url", {"url": "about:settings#appearance"})
            changes = change("setAppearance", {"colorTheme": "open-clank", "interfaceTheme": "dark", "websiteColorScheme": "light"})
            assert changes.get("appearance", {}).get("colorTheme") == "open-clank", changes
            command("url", {"url": "about:newtab"})
            dark_theme = wait_for_browser_theme("#191A1E", True)
            assert dark_theme == {"page": "#191A1E", "dark": True}, dark_theme

            command("url", {"url": f"http://127.0.0.1:{server.server_port}/theme.html"})
            ordinary_document = script('return {themeStyleCount: document.querySelectorAll(\'style[id^="__ladybird_browser_ui_"]\').length, pageVariable: getComputedStyle(document.documentElement).getPropertyValue("--page").trim()};')
            assert ordinary_document == {"themeStyleCount": 0, "pageVariable": ""}, ordinary_document
            print("PASS: settings changes contain only changed fields, preserve edits, and track downloads")
        finally:
            release_download.set()
            if session is not None:
                helpers["request"](port, "DELETE", f"/session/{session}")
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
            server.shutdown()


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("webdriver_binary")
    run_test(parser.parse_args().webdriver_binary)
