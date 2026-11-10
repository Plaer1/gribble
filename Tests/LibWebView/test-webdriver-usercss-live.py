#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

"""Verify real manager mutations update already-open UserCSS documents."""

import argparse
import http.server
import runpy
import subprocess
import tempfile
import threading
import time
from pathlib import Path
from typing import cast

helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-delete-session.py")))


class FixtureServer(http.server.ThreadingHTTPServer):
    def __init__(self):
        super().__init__(("127.0.0.1", 0), FixtureHandler)
        self.counts = {}
        self.lock = threading.Lock()

    def note(self, path):
        with self.lock:
            self.counts[path] = self.counts.get(path, 0) + 1

    def count(self, path):
        with self.lock:
            return self.counts.get(path, 0)


class FixtureHandler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        server = cast(FixtureServer, self.server)
        path = self.path.split("?", 1)[0]
        server.note(path)
        if path == "/child":
            body = b"""<!doctype html><meta charset=utf-8><title>live UserCSS child</title>
<style>#probe { color: rgb(255, 165, 0); }</style>
<div id=probe>child probe</div><div class=live-blocker-sentinel>blocker sentinel</div>"""
        else:
            body = b"""<!doctype html><meta charset=utf-8><title>live UserCSS target</title>
<style>
#probe { color: rgb(255, 165, 0); animation: live-pulse 1s infinite alternate; }
@keyframes live-pulse { to { opacity: 0.7; } }
</style>
<div id=probe>top probe</div><div class=live-blocker-sentinel>blocker sentinel</div><iframe id=child src=/child></iframe>
<script>
window.__liveDocumentToken = `${Date.now()}-${Math.random()}`;
window.__liveProbe = document.querySelector('#probe');
window.__mutationTicks = 0;
setInterval(() => {
  document.documentElement.dataset.tick = String(++window.__mutationTicks);
}, 20);
</script>"""
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *_args):
        pass


def style_source(origin, name, namespace, version, color, preprocessor="default"):
    metadata = f"""/* ==UserStyle==
@name {name}
@namespace {namespace}
@version {version}
"""
    if preprocessor == "less":
        metadata += f"@preprocessor less\n@var color tone \"Tone\" {color}\n"
        body = f'@-moz-document url-prefix("{origin}/") {{\n#probe {{ color: @tone !important; }}\n}}\n'
    else:
        metadata += f"@var color accent \"Accent\" {color}\n"
        body = f'@-moz-document url-prefix("{origin}/") {{\n#probe {{ color: var(--accent) !important; }}\n}}\n'
    return metadata + "==/UserStyle== */\n" + body


def run_test(webdriver_binary):
    server = FixtureServer()
    threading.Thread(target=server.serve_forever, daemon=True).start()
    origin = f"http://127.0.0.1:{server.server_address[1]}"
    page_url = origin + "/target"
    child_url = origin + "/child"
    style_a = style_source(origin, "Live plain style", "webdriver-live-usercss", "1.0", "#0000ff")
    style_b = style_source(origin, "Live Less style", "webdriver-live-usercss", "1.0", "#ff0000", "less")
    style_b_updated = style_source(origin, "Live Less style", "webdriver-live-usercss", "1.1", "#00ff00", "less")
    style_b_invalid = style_b_updated.replace("@version 1.1", "@version 1.2").replace("color: @tone", "color: @missing")
    blocker_rule = "##.live-blocker-sentinel"

    def start_webdriver(profile):
        port = helpers["unused_port"]()
        process = subprocess.Popen([
            webdriver_binary, "--headless", "-l", "127.0.0.1", "-p", str(port), "--profile-path", str(profile),
        ])
        helpers["wait_for_port"](port)
        return process, port, helpers["create_session"](port)

    def close_webdriver(process, port, session):
        if session is not None:
            try:
                helpers["request"](port, "DELETE", f"/session/{session}")
            except OSError:
                pass
        process.terminate()
        try:
            process.wait(timeout=5)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait()

    with tempfile.TemporaryDirectory(prefix="ladybird-usercss-live-") as directory:
        profile = Path(directory)
        (profile / "config").mkdir()
        process, port, session = start_webdriver(profile)
        try:
            def request(method, path, body=None):
                status, payload, raw = helpers["request"](port, method, f"/session/{session}/{path}", body)
                assert status == 200, f"WebDriver {method} {path} failed with HTTP {status}: {raw}"
                return payload["value"]

            def command(path, body=None):
                return request("POST", path, body or {})

            def execute(script, *args):
                return command("execute/sync", {"script": script, "args": list(args)})

            def execute_async(script, *args):
                return command("execute/async", {"script": script, "args": list(args)})

            def wait_manager_ready():
                command("url", {"url": "about:customization"})
                result = execute_async("""
                    const done = arguments[arguments.length - 1];
                    const deadline = Date.now() + 10000;
                    const poll = () => document.querySelector('#new-style')
                        ? done({ready: true}) : Date.now() >= deadline
                            ? done({error: 'manager did not load'}) : setTimeout(poll, 20);
                    poll();
                """)
                assert result.get("ready") is True, result

            def set_blocker_filter():
                settings_handle = command("window/new", {"type": "tab"})["handle"]
                switch_to(settings_handle)
                command("url", {"url": "about:blocking"})
                result = execute_async("""
                    const [filters, done] = arguments;
                    const deadline = Date.now() + 15000;
                    let finished = false;
                    let pollTimer = null;
                    let readyTimer = null;
                    let enableRequested = false;
                    const finish = value => {
                        if (finished) return;
                        finished = true;
                        if (pollTimer) clearTimeout(pollTimer);
                        if (readyTimer) clearTimeout(readyTimer);
                        document.removeEventListener('WebUIMessage', receive);
                        done(value);
                    };
                    const receive = event => {
                        if (event.detail?.name !== 'loadSettings') return;
                        const settings = event.detail.data;
                        // SettingsUI also broadcasts partial top-level deltas for individual
                        // controls. Only evaluate subscription state from its full snapshot.
                        if (!Object.hasOwn(settings, 'firstRunComplete')) return;
                        if (settings.contentBlockers?.customFilters !== filters) return;
                        if (!Array.isArray(settings.contentBlockerLists))
                            return finish({error: 'full settings snapshot omitted catalog subscription state'});
                        const enabledCatalogs = settings.contentBlockerLists
                            .filter(list => list.enabled === true)
                            .map(list => list.identifier)
                            .filter(identifier => typeof identifier === 'string');
                        if (enabledCatalogs.length)
                            return finish({error: 'fixture profile has enabled catalog subscriptions', enabledCatalogs});
                        if (settings.contentBlockers?.proceduralCosmeticsStatus === 'unavailable')
                            return finish({error: 'cosmetic filter snapshot was unavailable'});
                        if (settings.contentBlockers?.enabled === true
                            && settings.contentBlockers?.proceduralCosmeticsStatus === 'available')
                            return finish({saved: true});
                        if (settings.contentBlockers?.enabled !== true && !enableRequested) {
                            const toggle = document.querySelector('#enable-content-blocking');
                            if (!toggle) return finish({error: 'content-blocking enable control did not load'});
                            enableRequested = true;
                            toggle.checked = true;
                            toggle.dispatchEvent(new Event('change', {bubbles: true}));
                        }
                    };
                    const ready = () => {
                        if (finished) return;
                        const editor = document.querySelector('#custom-content-blocker-filters');
                        if (!editor) {
                            if (Date.now() >= deadline) return finish({error: 'settings filter editor did not load'});
                            readyTimer = setTimeout(ready, 20);
                            return;
                        }
                        editor.value = filters;
                        editor.dispatchEvent(new Event('input', {bubbles: true}));
                        document.addEventListener('WebUIMessage', receive);
                        document.querySelector('#save-custom-content-blocker-filters').click();
                        const poll = () => {
                            if (finished) return;
                            if (Date.now() >= deadline) return finish({error: 'settings did not acknowledge the cosmetic filter'});
                            ladybird.sendMessage('loadCurrentSettings');
                            pollTimer = setTimeout(poll, 100);
                        };
                        poll();
                    };
                    ready();
                """, blocker_rule)
                assert result.get("saved") is True, result
                return settings_handle

            def select_style(name):
                result = execute_async("""
                    const [name, done] = arguments;
                    const deadline = Date.now() + 10000;
                    const poll = () => {
                        const tab = document.querySelector('#tab-style');
                        if (!tab) return Date.now() >= deadline ? done({error: 'style filter missing'}) : setTimeout(poll, 20);
                        if (tab.getAttribute('aria-selected') !== 'true') tab.click();
                        const row = [...document.querySelectorAll('#customization-list .list-row')]
                            .find(item => item.querySelector('.item-select')?.textContent.includes(name));
                        if (!row) return Date.now() >= deadline ? done({error: `style row missing: ${name}`}) : setTimeout(poll, 20);
                        const status = document.querySelector('#global-status');
                        status.textContent = '__selecting_live_fixture__';
                        status.dataset.error = 'false';
                        row.querySelector('.item-select').click();
                        const loaded = () => {
                            if (status.dataset.error === 'true') return done({error: status.textContent});
                            if (document.querySelector('#editor-context')?.textContent.includes(`Editing ${name}`)
                                && status.textContent.startsWith(`Loaded ${name}.`)) return done({selected: true});
                            if (Date.now() >= deadline) return done({error: `style selection timed out: ${status.textContent}`});
                            setTimeout(loaded, 20);
                        };
                        loaded();
                    };
                    poll();
                """, name)
                assert result.get("selected") is True, result

            def install_style(source, name):
                result = execute_async("""
                    const [source, name, done] = arguments;
                    const deadline = Date.now() + 15000;
                    const wait = predicate => new Promise((resolve, reject) => {
                        const poll = () => predicate() ? resolve() : Date.now() >= deadline
                            ? reject(new Error('timed out waiting for manager state')) : setTimeout(poll, 20);
                        poll();
                    });
                    (async () => {
                        try {
                            const tab = document.querySelector('#tab-style');
                            if (tab.getAttribute('aria-selected') !== 'true') tab.click();
                            await wait(() => tab.getAttribute('aria-selected') === 'true');
                            document.querySelector('#new-style').click();
                            await wait(() => document.querySelector('#source-editor') && document.querySelector('#editor-context').textContent.includes('New source'));
                            const editor = document.querySelector('#source-editor');
                            editor.value = source;
                            editor.dispatchEvent(new Event('input', {bubbles: true}));
                            document.querySelector('#stage-source').click();
                            await wait(() => !document.querySelector('#review-panel').hidden && !document.querySelector('#confirm-save').disabled);
                            document.querySelector('#confirm-save').click();
                            await wait(() => document.querySelector('#review-panel').hidden
                                && [...document.querySelectorAll('#customization-list .list-row')]
                                    .some(row => row.querySelector('.item-select')?.textContent.includes(name)));
                            done({saved: true});
                        } catch (error) { done({error: String(error)}); }
                    })();
                """, source, name)
                assert result.get("saved") is True, result

            def ensure_style_order(first_name, second_name):
                result = execute_async("""
                    const [firstName, secondName, done] = arguments;
                    const deadline = Date.now() + 12000;
                    const rows = () => [...document.querySelectorAll('#customization-list .list-row')];
                    const namedIndex = name => rows().findIndex(row => row.querySelector('.item-select')?.textContent.includes(name));
                    const readOrder = () => rows().map(row => row.querySelector('.item-select')?.textContent || '');
                    const waitForRows = () => {
                        const first = namedIndex(firstName);
                        const second = namedIndex(secondName);
                        if (first >= 0 && second >= 0) return {first, second};
                        if (Date.now() >= deadline) return null;
                        return false;
                    };
                    const poll = () => {
                        const positions = waitForRows();
                        if (!positions) return Date.now() >= deadline
                            ? done({error: 'style rows did not appear', order: readOrder()}) : setTimeout(poll, 20);
                        if (positions.first < positions.second) return done({ordered: true, order: readOrder(), moved: false});
                        const firstRow = rows()[positions.first];
                        const earlier = firstRow.querySelector('.order-button[aria-label^="Move earlier"]');
                        if (!earlier) return done({error: 'style earlier-order control missing', order: readOrder()});
                        earlier.click();
                        const reordered = () => {
                            const status = document.querySelector('#global-status');
                            if (status.dataset.error === 'true') return done({error: status.textContent, order: readOrder()});
                            const first = namedIndex(firstName);
                            const second = namedIndex(secondName);
                            if (status.textContent.startsWith('Order saved.') && first >= 0 && first < second)
                                return done({ordered: true, order: readOrder(), moved: true});
                            if (Date.now() >= deadline) return done({error: `could not establish explicit style order: ${status.textContent}`, order: readOrder()});
                            setTimeout(reordered, 20);
                        };
                        reordered();
                    };
                    poll();
                """, first_name, second_name)
                assert result.get("ordered") is True, result

            def mutate_style(name, source):
                select_style(name)
                result = execute_async("""
                    const [source, done] = arguments;
                    const deadline = Date.now() + 15000;
                    const editor = document.querySelector('#source-editor');
                    editor.value = source;
                    editor.dispatchEvent(new Event('input', {bubbles: true}));
                    document.querySelector('#stage-source').click();
                    const review = () => {
                        if (!document.querySelector('#review-panel').hidden) {
                            document.querySelector('#confirm-save').click();
                            const saved = () => {
                                const status = document.querySelector('#global-status');
                                if (status.dataset.error === 'true') return done({error: status.textContent});
                                if (document.querySelector('#review-panel').hidden) return done({saved: true, status: status.textContent});
                                if (Date.now() >= deadline) return done({error: `save timed out: ${status.textContent}`});
                                setTimeout(saved, 20);
                            };
                            saved();
                            return;
                        }
                        if (Date.now() >= deadline) return done({error: 'source review did not appear'});
                        setTimeout(review, 20);
                    };
                    review();
                """, source)
                assert result.get("saved") is True, result

            def reject_style_update(name, source):
                select_style(name)
                result = execute_async("""
                    const [source, done] = arguments;
                    const deadline = Date.now() + 15000;
                    const editor = document.querySelector('#source-editor');
                    editor.value = source;
                    editor.dispatchEvent(new Event('input', {bubbles: true}));
                    document.querySelector('#stage-source').click();
                    const review = () => {
                        if (!document.querySelector('#review-panel').hidden) {
                            document.querySelector('#confirm-save').click();
                            const failed = () => {
                                const status = document.querySelector('#global-status');
                                if (status.dataset.error === 'true') return done({rejected: true, status: status.textContent});
                                if (Date.now() >= deadline) return done({error: `invalid style was not rejected: ${status.textContent}`});
                                setTimeout(failed, 20);
                            };
                            failed();
                            return;
                        }
                        if (Date.now() >= deadline) return done({error: 'invalid source review did not appear'});
                        setTimeout(review, 20);
                    };
                    review();
                """, source)
                assert result.get("rejected") is True, result
                select_style(name)
                assert execute("return document.querySelector('#source-editor').value") == style_b_updated, "failed Less update replaced the last-good source"

            def set_variable(style_name, variable_name, value):
                select_style(style_name)
                result = execute_async("""
                    const [variableName, value, done] = arguments;
                    const input = [...document.querySelectorAll('#variables-form [data-variable-name]')]
                        .find(candidate => candidate.dataset.variableName === variableName);
                    if (!input) return done({error: `variable control missing: ${variableName}`});
                    input.value = value;
                    input.dispatchEvent(new Event('input', {bubbles: true}));
                    const status = document.querySelector('#global-status');
                    status.textContent = '__waiting_for_variable_commit__';
                    status.dataset.error = 'false';
                    document.querySelector('#save-variables').click();
                    const deadline = Date.now() + 12000;
                    const poll = () => {
                        if (status.dataset.error === 'true') return done({error: status.textContent});
                        if (status.textContent.startsWith('Variable values saved.')
                            || status.textContent.startsWith('Variable values and compiled output were saved atomically.'))
                            return done({saved: true, status: status.textContent});
                        if (Date.now() >= deadline) return done({error: `variable save timed out: ${status.textContent}`});
                        setTimeout(poll, 20);
                    };
                    poll();
                """, variable_name, value)
                assert result.get("saved") is True, result

            def wait_effect(color, expected_token):
                result = execute_async("""
                    const [color, expectedToken, done] = arguments;
                    const probe = window.__liveProbe;
                    const deadline = Date.now() + 10000;
                    const poll = () => {
                        const actual = getComputedStyle(probe).color;
                        const frameDocument = document.querySelector('#child')?.contentDocument;
                        const frame = frameDocument?.querySelector('#probe');
                        const frameColor = frame ? getComputedStyle(frame).color : null;
                        const blockerDisplay = getComputedStyle(document.querySelector('.live-blocker-sentinel')).display;
                        const frameBlockerDisplay = frameDocument ? getComputedStyle(frameDocument.querySelector('.live-blocker-sentinel')).display : null;
                        const ticks = window.__mutationTicks;
                        if (actual === color && frameColor === color && window.__liveDocumentToken === expectedToken
                            && blockerDisplay === 'none' && frameBlockerDisplay === 'none'
                            && document.querySelector('#probe') === probe && ticks >= 2 && probe.getAnimations().length > 0)
                            return done({color: actual, frameColor, blockerDisplay, frameBlockerDisplay, ticks, animations: probe.getAnimations().length, sameDocument: true});
                        if (Date.now() >= deadline) return done({error: 'live style effect not observed', actual, frameColor, blockerDisplay, frameBlockerDisplay, ticks});
                        setTimeout(poll, 20);
                    };
                    poll();
                """, color, expected_token)
                assert result.get("sameDocument") is True, result

            def switch_to(handle):
                command("window", {"handle": handle})

            command("timeouts", {"script": 20000, "pageLoad": 15000})
            wait_manager_ready()
            handles = request("GET", "window/handles")
            manager_handle = handles[0]
            install_style(style_a, "Live plain style")
            install_style(style_b, "Live Less style")
            # New installs share order 0 and UUID tie-breaking is intentionally not assumed.
            # Establish B as the final stylesheet through the real row order control.
            ensure_style_order("Live plain style", "Live Less style")
            settings_handle = set_blocker_filter()

            page_handle = command("window/new", {"type": "tab"})["handle"]
            switch_to(page_handle)
            command("url", {"url": page_url})
            switch_to(page_handle)
            loaded = execute_async("""
                const done = arguments[arguments.length - 1];
                const deadline = Date.now() + 10000;
                const poll = () => {
                    const frameDocument = document.querySelector('#child')?.contentDocument;
                    const frameReady = frameDocument?.querySelector('#probe');
                    const blockerHidden = getComputedStyle(document.querySelector('.live-blocker-sentinel')).display === 'none';
                    const frameBlockerHidden = frameDocument && getComputedStyle(frameDocument.querySelector('.live-blocker-sentinel')).display === 'none';
                    if (frameReady && blockerHidden && frameBlockerHidden) return done({ready: true});
                    if (Date.now() >= deadline) return done({error: 'target frame/cosmetic blocker did not load', frameReady: !!frameReady, blockerHidden});
                    setTimeout(poll, 20);
                };
                poll();
            """)
            assert loaded.get("ready") is True, loaded
            target_count = server.count("/target")
            child_count = server.count("/child")
            assert target_count == 1 and child_count == 1, {"target": target_count, "child": child_count}
            initial_target_count = target_count
            initial_child_count = child_count
            document_token = execute("return window.__liveDocumentToken")
            assert isinstance(document_token, str) and document_token, document_token

            wait_effect("rgb(255, 0, 0)", document_token)

            # A source edit on another tab must replace the active sheet in this same document.
            switch_to(manager_handle)
            mutate_style("Live Less style", style_b_updated)
            switch_to(page_handle)
            wait_effect("rgb(0, 255, 0)", document_token)

            # A failed compile must not replace the active source or the visible last-good sheet.
            switch_to(manager_handle)
            reject_style_update("Live Less style", style_b_invalid)
            switch_to(page_handle)
            wait_effect("rgb(0, 255, 0)", document_token)

            # Disable the compiled style, then change the plain style's typed variable while it
            # is visible. Re-enabling exercises both saved metadata and the compiled Less path.
            switch_to(manager_handle)
            select_style("Live Less style")
            enabled_result = execute_async("""
                const done = arguments[arguments.length - 1];
                const checkbox = document.querySelector('#enabled-toggle');
                checkbox.click();
                const deadline = Date.now() + 10000;
                const poll = () => {
                    const status = document.querySelector('#global-status');
                    if (status.dataset.error === 'true') return done({error: status.textContent});
                    if (status.textContent.includes('Enablement saved')) return done({changed: !checkbox.checked, status: status.textContent});
                    if (Date.now() >= deadline) return done({error: `disable timed out: ${status.textContent}`});
                    setTimeout(poll, 20);
                };
                poll();
            """)
            assert enabled_result.get("changed") is True, enabled_result
            switch_to(page_handle)
            wait_effect("rgb(0, 0, 255)", document_token)

            switch_to(manager_handle)
            set_variable("Live plain style", "accent", "#ffff00")
            switch_to(page_handle)
            wait_effect("rgb(255, 255, 0)", document_token)

            switch_to(manager_handle)
            select_style("Live Less style")
            enabled_result = execute_async("""
                const done = arguments[arguments.length - 1];
                const checkbox = document.querySelector('#enabled-toggle');
                checkbox.click();
                const deadline = Date.now() + 10000;
                const poll = () => {
                    const status = document.querySelector('#global-status');
                    if (status.dataset.error === 'true') return done({error: status.textContent});
                    if (status.textContent.includes('Enablement saved')) return done({changed: checkbox.checked, status: status.textContent});
                    if (Date.now() >= deadline) return done({error: `enable timed out: ${status.textContent}`});
                    setTimeout(poll, 20);
                };
                poll();
            """)
            assert enabled_result.get("changed") is True, enabled_result
            switch_to(page_handle)
            wait_effect("rgb(0, 255, 0)", document_token)

            switch_to(manager_handle)
            set_variable("Live Less style", "tone", "#800080")
            switch_to(page_handle)
            wait_effect("rgb(128, 0, 128)", document_token)

            switch_to(manager_handle)
            select_style("Live plain style")
            move_result = execute_async("""
                const done = arguments[arguments.length - 1];
                const button = [...document.querySelectorAll('#customization-list .list-row')]
                    .find(row => row.querySelector('.item-select')?.textContent.includes('Live plain style'))
                    ?.querySelector('.order-button[aria-label^="Move later"]');
                if (!button) return done({error: 'style order control missing'});
                button.click();
                const deadline = Date.now() + 10000;
                const poll = () => {
                    const status = document.querySelector('#global-status');
                    if (status.dataset.error === 'true') return done({error: status.textContent});
                    if (status.textContent.startsWith('Order saved.')) return done({moved: true, status: status.textContent});
                    if (Date.now() >= deadline) return done({error: `reorder timed out: ${status.textContent}`});
                    setTimeout(poll, 20);
                };
                poll();
            """)
            assert move_result.get("moved") is True, move_result
            switch_to(page_handle)
            wait_effect("rgb(255, 255, 0)", document_token)

            # Trigger another saved-source replacement, then navigate the target immediately
            # after the manager reports success. The new document must use the latest snapshot.
            style_a_updated = style_source(origin, "Live plain style", "webdriver-live-usercss", "1.1", "#00ffff")
            style_a_updated = style_a_updated.replace("var(--accent)", "#00ffff")
            switch_to(manager_handle)
            mutate_style("Live plain style", style_a_updated)
            switch_to(page_handle)
            command("url", {"url": page_url + "?after-style-update"})
            new_document = execute_async("""
                const done = arguments[arguments.length - 1];
                const deadline = Date.now() + 10000;
                const poll = () => {
                    const frameDocument = document.querySelector('#child')?.contentDocument;
                    const frameReady = frameDocument?.querySelector('#probe');
                    if (frameReady) return done({token: window.__liveDocumentToken});
                    if (Date.now() >= deadline) return done({error: 'updated target frame did not load'});
                    setTimeout(poll, 20);
                };
                poll();
            """)
            assert "error" not in new_document and new_document.get("token") != document_token, new_document
            document_token = new_document["token"]
            wait_effect("rgb(0, 255, 255)", document_token)
            target_count = server.count("/target")
            child_count = server.count("/child")
            assert target_count == initial_target_count + 1 and child_count == initial_child_count + 1, {
                "target": target_count, "child": child_count,
            }

            # Removing each installation must remove only its owned sheet and preserve the author DOM.
            switch_to(manager_handle)
            select_style("Live plain style")
            remove_result = execute_async("""
                const [name, done] = arguments;
                window.prompt = () => name;
                document.querySelector('#remove-source').click();
                const deadline = Date.now() + 12000;
                const poll = () => {
                    const rowExists = [...document.querySelectorAll('#customization-list .list-row')]
                        .some(row => row.querySelector('.item-select')?.textContent.includes(name));
                    if (!rowExists) return done({removed: true});
                    if (Date.now() >= deadline) return done({error: 'remove did not update list'});
                    setTimeout(poll, 20);
                };
                poll();
            """, "Live plain style")
            assert remove_result.get("removed") is True, remove_result
            switch_to(page_handle)
            wait_effect("rgb(128, 0, 128)", document_token)

            switch_to(manager_handle)
            select_style("Live Less style")
            remove_result = execute_async("""
                const [name, done] = arguments;
                window.prompt = () => name;
                document.querySelector('#remove-source').click();
                const deadline = Date.now() + 12000;
                const poll = () => {
                    const rowExists = [...document.querySelectorAll('#customization-list .list-row')]
                        .some(row => row.querySelector('.item-select')?.textContent.includes(name));
                    if (!rowExists) return done({removed: true});
                    if (Date.now() >= deadline) return done({error: 'remove did not update list'});
                    setTimeout(poll, 20);
                };
                poll();
            """, "Live Less style")
            assert remove_result.get("removed") is True, remove_result
            switch_to(page_handle)
            neutral = execute_async("""
                const done = arguments[arguments.length - 1];
                const deadline = Date.now() + 10000;
                const probe = window.__liveProbe;
                const token = window.__liveDocumentToken;
                const poll = () => {
                    const color = getComputedStyle(probe).color;
                    const frameDocument = document.querySelector('#child')?.contentDocument;
                    const frame = frameDocument?.querySelector('#probe');
                    const frameColor = frame ? getComputedStyle(frame).color : null;
                    const blockerDisplay = getComputedStyle(document.querySelector('.live-blocker-sentinel')).display;
                    const frameBlockerDisplay = frameDocument ? getComputedStyle(frameDocument.querySelector('.live-blocker-sentinel')).display : null;
                    if (color === 'rgb(255, 165, 0)' && frameColor === color && probe === document.querySelector('#probe')
                        && blockerDisplay === 'none' && frameBlockerDisplay === 'none'
                        && token === window.__liveDocumentToken && window.__mutationTicks >= 2)
                        return done({neutral: true, color, frameColor, blockerDisplay, frameBlockerDisplay, ticks: window.__mutationTicks});
                    if (Date.now() >= deadline) return done({error: 'owned sheets were not fully removed', color, frameColor, blockerDisplay, frameBlockerDisplay});
                    setTimeout(poll, 20);
                };
                poll();
            """)
            assert neutral.get("neutral") is True, neutral
            assert server.count("/target") == target_count and server.count("/child") == child_count, "live style edits navigated or reloaded a document"
            print("PASS: real manager UserCSS edits, variables, enablement, ordering and removal update the same top-level/child documents without reload; blocker and author styles, DOM, animation and mutation remain intact")
        finally:
            close_webdriver(process, port, session)
            server.shutdown()
            server.server_close()


def main():
    parser = argparse.ArgumentParser(description="Run same-document UserCSS live replacement coverage")
    parser.add_argument("webdriver", type=Path, help="Path to the Ladybird WebDriver executable")
    run_test(str(parser.parse_args().webdriver))


if __name__ == "__main__":
    main()
