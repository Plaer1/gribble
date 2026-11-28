#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

"""Focused UI coverage for opt-in customization backup restoration."""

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


class FixtureHandler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        body = b"<!doctype html><meta charset=utf-8><title>backup fixture</title><body>fixture</body>"
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *_args):
        pass


def run_test(webdriver_binary):
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), FixtureHandler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    origin = f"http://127.0.0.1:{server.server_address[1]}"
    source = f"""// ==UserScript==
// @name Backup restore fixture
// @namespace webdriver-backup-restore
// @version 1.0
// @match {origin}/*
// @run-at document-start
// @grant GM.getValue
// @grant GM.setValue
// ==/UserScript==
(async () => {{
    if (location.pathname === "/verify-restored") {{
        const restored = await GM.getValue("keep", null) === "restored"
            && await GM.getValue("markup", null) === "<b>literal</b>";
        // Keep the assertion value-free: expose only whether both restored values
        // hydrated into this new document, never their contents.
        document.appendChild(document.createComment(restored ? "backup-runtime-values-restored" : "backup-runtime-values-missing"));
        return;
    }}
    if (await GM.getValue("keep", null) === null)
        await GM.setValue("keep", "before");
    document.appendChild(document.createComment("backup-values-seeded"));
}})();
"""
    style_source = """/* ==UserStyle==
@name Backup variable restore fixture
@namespace webdriver-backup-restore
@version 1.0
@preprocessor default
@var color accent "Accent" #ff0000
==/UserStyle== */
#backup-restore-probe { color: var(--accent); }
"""

    with tempfile.TemporaryDirectory(prefix="ladybird-customization-backup-restore-") as directory:
        profile = Path(directory)
        (profile / "config").mkdir()
        port = helpers["unused_port"]()
        process = subprocess.Popen([
            webdriver_binary, "--headless", "-l", "127.0.0.1", "-p", str(port), "--profile-path", str(profile),
        ])
        session = None
        try:
            helpers["wait_for_port"](port)
            session = helpers["create_session"](port)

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

            command("timeouts", {"script": 15000, "pageLoad": 15000})
            command("url", {"url": "about:customization"})
            manager_handle = request("GET", "window")

            installed = execute_async("""
                const [source, done] = arguments;
                const deadline = Date.now() + 10000;
                const wait = (test, label) => new Promise((resolve, reject) => {
                    const poll = () => test() ? resolve() : Date.now() > deadline
                        ? reject(new Error(`Timed out waiting for ${label}`)) : setTimeout(poll, 20);
                    poll();
                });
                (async () => {
                    try {
                        await wait(() => !!document.querySelector('#new-script'), 'manager');
                        document.querySelector('#tab-script').click();
                        await wait(() => document.querySelector('#tab-script').getAttribute('aria-selected') === 'true', 'script tab');
                        document.querySelector('#new-script').click();
                        const editor = document.querySelector('#source-editor');
                        editor.value = source;
                        editor.dispatchEvent(new Event('input', {bubbles: true}));
                        document.querySelector('#stage-source').click();
                        await wait(() => !document.querySelector('#review-panel').hidden, 'review');
                        document.querySelectorAll('#grant-options input').forEach(input => { input.checked = true; });
                        document.querySelector('#confirm-save').click();
                        await wait(() => [...document.querySelectorAll('#customization-list .list-row')]
                            .some(row => row.querySelector('.item-select')?.textContent.includes('Backup restore fixture')), 'saved script');
                        done({saved: true});
                    } catch (error) { done({error: String(error)}); }
                })();
            """, source)
            assert installed.get("saved") is True, installed

            page_handle = command("window/new", {"type": "tab"})["handle"]
            command("window", {"handle": page_handle})
            command("url", {"url": f"{origin}/seed"})
            seeded = execute_async("""
                const done = arguments[arguments.length - 1];
                const deadline = Date.now() + 8000;
                const poll = () => [...document.childNodes].some(node => node.nodeType === Node.COMMENT_NODE && node.data === 'backup-values-seeded')
                    ? done({seeded: true}) : Date.now() > deadline ? done({error: 'script did not seed fixture values'}) : setTimeout(poll, 25);
                poll();
            """)
            assert seeded.get("seeded") is True, seeded
            command("window", {"handle": manager_handle})

            def rows():
                return execute("return [...document.querySelectorAll('#customization-list .list-row')].map(row => ({name: row.querySelector('.item-select')?.textContent || '', id: row.dataset.installationId}))")

            script_row = next(row for row in rows() if "Backup restore fixture" in row["name"])
            installation_id = script_row["id"]
            assert installation_id

            def read_key_count(request_id):
                return execute_async("""
                    const [id, requestId, done] = arguments;
                    const onMessage = event => {
                        if (event.detail?.name !== 'customizationValueKeysListed' || event.detail.data?.requestId !== requestId) return;
                        document.removeEventListener('WebUIMessage', onMessage);
                        const data = event.detail.data;
                        done({success: data.success === true, keyCount: Array.isArray(data.keys) ? data.keys.length : null, message: data.success ? '' : (data.message || '')});
                    };
                    document.addEventListener('WebUIMessage', onMessage);
                    ladybird.sendMessage('listCustomizationValueKeys', {requestId, id, offset: 0, limit: 10});
                """, installation_id, request_id)

            def read_active(request_id, identifier):
                return execute_async("""
                    const [id, requestId, done] = arguments;
                    const onMessage = event => {
                        if (event.detail?.name !== 'customizationLoaded' || event.detail.data?.requestId !== requestId) return;
                        document.removeEventListener('WebUIMessage', onMessage);
                        const data = event.detail.data;
                        done({success: data.success === true, revision: data.revision, source: data.source || ''});
                    };
                    document.addEventListener('WebUIMessage', onMessage);
                    ladybird.sendMessage('getCustomization', {requestId, id});
                """, identifier, request_id)

            def read_style_override(request_id, identifier):
                return execute_async("""
                    const [id, requestId, done] = arguments;
                    const onMessage = event => {
                        if (event.detail?.name !== 'customizationStyleVariables' || event.detail.data?.requestId !== requestId) return;
                        document.removeEventListener('WebUIMessage', onMessage);
                        const data = event.detail.data;
                        const accent = (data.variables || []).find(variable => variable.name === 'accent');
                        done({success: data.success === true, overrideMatches: accent?.value === '#123456'});
                    };
                    document.addEventListener('WebUIMessage', onMessage);
                    ladybird.sendMessage('getCustomizationStyleVariables', {requestId, id});
                """, identifier, request_id)

            seeded_keys = read_key_count("backup-seeded-key-count")
            assert seeded_keys.get("success") is True and seeded_keys.get("keyCount") == 1, seeded_keys
            initial_active = read_active("backup-active-before-malformed", installation_id)
            assert initial_active.get("success") is True and initial_active.get("source") == source, {"success": initial_active.get("success"), "revision": initial_active.get("revision"), "sourceMatches": initial_active.get("source") == source}

            def upload_backup(filename, data, confirmations, completion_status):
                path = profile / filename
                path.write_text(json.dumps(data))
                setup = execute("""
                    const [responses] = arguments;
                    const input = document.querySelector('#source-file');
                    input.hidden = false;
                    document.querySelector('#global-status').textContent = '';
                    window.__backupConfirmations = [];
                    window.confirm = message => {
                        window.__backupConfirmations.push(message);
                        return responses[window.__backupConfirmations.length - 1] ?? true;
                    };
                    return input;
                """, confirmations)
                command(f"element/{setup['element-6066-11e4-a52e-4f735466cecf']}/value", {"text": str(path)})
                outcome = execute_async("""
                    const [expected, done] = arguments;
                    const deadline = Date.now() + 10000;
                    const poll = () => {
                        const status = document.querySelector('#global-status')?.textContent || '';
                        if (status.includes(expected)) return done({status, confirmations: window.__backupConfirmations || []});
                        if (Date.now() > deadline) return done({error: `Import status did not reach expected phase: ${status}`});
                        setTimeout(poll, 25);
                    };
                    poll();
                """, completion_status)
                assert "error" not in outcome, outcome
                return outcome

            values_before = {"keep": json.dumps("before")}
            record = {"id": installation_id, "kind": "script", "source": source, "enabled": True, "values": values_before}

            malformed = upload_backup("malformed.json", {
                "format": "ladybird-customizations", "version": 1,
                "customizations": [{**record, "source": source.replace("1.0", "2.0"), "values": {"bad": "not-json"}}],
            }, [True], "not valid serialized data")
            assert malformed.get("confirmations") == [], malformed
            assert any("Backup restore fixture" in row["name"] for row in rows()), "malformed import removed the existing installation"
            after_malformed = read_active("backup-active-after-malformed", installation_id)
            assert after_malformed.get("success") is True and after_malformed.get("revision") == initial_active.get("revision") and after_malformed.get("source") == source, {"success": after_malformed.get("success"), "beforeRevision": initial_active.get("revision"), "afterRevision": after_malformed.get("revision"), "sourceMatches": after_malformed.get("source") == source}

            declined = upload_backup("decline.json", {
                "format": "ladybird-customizations", "version": 1,
                "customizations": [{**record, "values": {"keep": json.dumps("declined"), "new-key": json.dumps("new")}}],
            }, [True, False], "Stored values were restored for 0 scripts")
            assert len(declined.get("confirmations", [])) == 2, declined
            assert "replaces every current stored value" in declined["confirmations"][1], declined
            declined_native_keys = read_key_count("backup-declined-native-key-count")

            after_decline = execute_async("""
                const [installationId, done] = arguments;
                const deadline = Date.now() + 8000;
                const waitFor = (predicate, label) => new Promise((resolve, reject) => {
                    const poll = () => predicate() ? resolve() : Date.now() > deadline
                        ? reject(new Error(`Timed out waiting for ${label}`)) : setTimeout(poll, 20);
                    poll();
                });
                (async () => {
                    try {
                        const row = [...document.querySelectorAll('#customization-list .list-row')]
                            .find(item => item.querySelector('.item-select')?.textContent.includes('Backup restore fixture'));
                        if (!row) throw new Error('script row missing after declined restore');
                        document.querySelector('#new-script').click();
                        await waitFor(() => (document.querySelector('#editor-context')?.textContent || '').includes('New source is parsed'), 'fresh editor before declined-value inspection');
                        const selected = new Promise((resolve, reject) => {
                            const timeout = setTimeout(() => reject(new Error('customization load response timed out')), 5000);
                            const onMessage = event => {
                                if (event.detail?.name !== 'customizationLoaded' || event.detail.data?.id !== installationId) return;
                                clearTimeout(timeout);
                                document.removeEventListener('WebUIMessage', onMessage);
                                resolve();
                            };
                            document.addEventListener('WebUIMessage', onMessage);
                        });
                        row.querySelector('.item-select').click();
                        await selected;
                        await waitFor(() => (document.querySelector('#editor-context')?.textContent || '').includes('Editing Backup restore fixture'), 'selection after decline');
                        const response = new Promise(resolve => {
                            const onMessage = event => {
                                if (event.detail?.name !== 'customizationValueKeysListed') return;
                                document.removeEventListener('WebUIMessage', onMessage);
                                const data = event.detail.data;
                                resolve({success: data.success === true, keyCount: Array.isArray(data.keys) ? data.keys.length : null, message: data.success ? '' : (data.message || '')});
                            };
                            document.addEventListener('WebUIMessage', onMessage);
                        });
                        document.querySelector('#load-stored-value-keys').click();
                        const reply = await response;
                        const listDeadline = Date.now() + 4000;
                        while (document.querySelectorAll('#stored-value-keys li span').length === 0 && Date.now() <= listDeadline)
                            await new Promise(resolve => setTimeout(resolve, 20));
                        if (document.querySelectorAll('#stored-value-keys li span').length === 0) {
                            return done({
                                error: 'stored keys after decline timed out',
                                responseSuccess: reply.success,
                                responseKeyCount: reply.keyCount,
                                responseMessage: reply.message,
                                uiCount: document.querySelectorAll('#stored-value-keys li span').length,
                                panelHidden: document.querySelector('#stored-values-panel')?.hidden,
                                context: document.querySelector('#editor-context')?.textContent || '',
                                status: document.querySelector('#global-status')?.textContent || '',
                            });
                        }
                        const names = [...document.querySelectorAll('#stored-value-keys li span')].map(item => item.textContent);
                        if (!names.includes('keep')) throw new Error(`kept key missing (uiCount=${names.length}; responseCount=${reply.keyCount}; responseSuccess=${reply.success}; responseError=${reply.message}; panelHidden=${document.querySelector('#stored-values-panel')?.hidden})`);
                        const valueRow = [...document.querySelectorAll('#stored-value-keys li')].find(item => item.querySelector('span')?.textContent === 'keep');
                        const revealReply = new Promise(resolve => {
                            const onMessage = event => {
                                if (event.detail?.name !== 'customizationValueRevealed') return;
                                document.removeEventListener('WebUIMessage', onMessage);
                                resolve({ success: event.detail.data?.success === true, expectedEncoding: event.detail.data?.value === '"before"' });
                            };
                            document.addEventListener('WebUIMessage', onMessage);
                        });
                        valueRow.querySelector('button').click();
                        const revealData = await revealReply;
                        await waitFor(() => !document.querySelector('#stored-value-reveal').hidden, 'kept value reveal');
                        const value = document.querySelector('#stored-value-content').textContent;
                        done({ names, unchanged: value === 'before', safeText: !document.querySelector('#stored-value-content b'), responseKeyCount: reply.keyCount, responseSuccess: reply.success, revealSuccess: revealData.success, storedJsonEncodingValid: revealData.expectedEncoding });
                    } catch (error) { done({error: String(error)}); }
                })();
            """, installation_id)
            assert declined_native_keys.get("success") is True and declined_native_keys.get("keyCount") == 1, declined_native_keys
            assert "error" not in after_decline and after_decline.get("names") == ["keep"] and after_decline.get("unchanged") is True and after_decline.get("safeText") is True and after_decline.get("revealSuccess") is True and after_decline.get("storedJsonEncodingValid") is True, after_decline

            accepted_source = source.replace("@version 1.0", "@version 1.1")
            accepted = upload_backup("accept.json", {
                "format": "ladybird-customizations", "version": 1,
                "customizations": [{**record, "source": accepted_source, "values": {"keep": json.dumps("restored"), "markup": json.dumps("<b>literal</b>")}}],
            }, [True, True], "Stored values were restored for 1 script")
            assert len(accepted.get("confirmations", [])) == 2, accepted
            accepted_active = read_active("backup-active-after-accepted-restore", installation_id)
            assert accepted_active.get("success") is True and accepted_active.get("source") == accepted_source and accepted_active.get("revision", 0) > initial_active.get("revision", 0), {"success": accepted_active.get("success"), "revisionAdvanced": accepted_active.get("revision", 0) > initial_active.get("revision", 0), "sourceMatches": accepted_active.get("source") == accepted_source}

            # Exercise actual snapshot hydration in a fresh document after import,
            # rather than relying only on the manager's native values inspector.
            command("window", {"handle": page_handle})
            command("url", {"url": f"{origin}/verify-restored"})
            hydrated = execute_async("""
                const done = arguments[arguments.length - 1];
                const deadline = Date.now() + 8000;
                const poll = () => {
                    const markers = [...document.childNodes]
                        .filter(node => node.nodeType === Node.COMMENT_NODE)
                        .map(node => node.data);
                    if (markers.includes('backup-runtime-values-restored')) return done({hydrated: true});
                    if (markers.includes('backup-runtime-values-missing')) return done({hydrated: false});
                    if (Date.now() > deadline) return done({error: 'new document did not report restored-value hydration'});
                    setTimeout(poll, 20);
                };
                poll();
            """)
            assert hydrated.get("hydrated") is True, hydrated
            command("window", {"handle": manager_handle})

            inspected = execute_async("""
                const [installationId, done] = arguments;
                const deadline = Date.now() + 8000;
                const waitFor = (predicate, label) => new Promise((resolve, reject) => {
                    const poll = () => predicate() ? resolve() : Date.now() > deadline
                        ? reject(new Error(`Timed out waiting for ${label}`)) : setTimeout(poll, 20);
                    poll();
                });
                (async () => {
                    try {
                    const row = [...document.querySelectorAll('#customization-list .list-row')]
                        .find(item => item.querySelector('.item-select')?.textContent.includes('Backup restore fixture'));
                    if (!row) throw new Error('script row missing after restore');
                    document.querySelector('#new-script').click();
                    await waitFor(() => (document.querySelector('#editor-context')?.textContent || '').includes('New source is parsed'), 'fresh editor before restored-value inspection');
                    const selected = new Promise((resolve, reject) => {
                        const timeout = setTimeout(() => reject(new Error('customization load response timed out')), 5000);
                        const onMessage = event => {
                            if (event.detail?.name !== 'customizationLoaded' || event.detail.data?.id !== installationId) return;
                            clearTimeout(timeout);
                            document.removeEventListener('WebUIMessage', onMessage);
                            resolve();
                        };
                        document.addEventListener('WebUIMessage', onMessage);
                    });
                    row.querySelector('.item-select').click();
                    await selected;
                    await waitFor(() => (document.querySelector('#editor-context')?.textContent || '').includes('Editing Backup restore fixture'), 'script selection');
                    await waitFor(() => !document.querySelector('#stored-values-panel').hidden, 'value panel');
                    document.querySelector('#load-stored-value-keys').click();
                    await waitFor(() => [...document.querySelectorAll('#stored-value-keys li span')].some(item => item.textContent === 'markup'), 'restored key set');
                    const keys = [...document.querySelectorAll('#stored-value-keys li span')].map(item => item.textContent);
                    const reveal = [...document.querySelectorAll('#stored-value-keys li')].find(item => item.querySelector('span')?.textContent === 'markup');
                    const revealReply = new Promise(resolve => {
                        const onMessage = event => {
                            if (event.detail?.name !== 'customizationValueRevealed') return;
                            document.removeEventListener('WebUIMessage', onMessage);
                            resolve({ success: event.detail.data?.success === true, expectedEncoding: event.detail.data?.value === '"<b>literal</b>"' });
                        };
                        document.addEventListener('WebUIMessage', onMessage);
                    });
                    reveal.querySelector('button').click();
                    const revealData = await revealReply;
                    await waitFor(() => !document.querySelector('#stored-value-reveal').hidden, 'restored value reveal');
                    const value = document.querySelector('#stored-value-content').textContent;
                    done({keys, restoredValue: value === '<b>literal</b>', safeText: !document.querySelector('#stored-value-content b'), revealSuccess: revealData.success, storedJsonEncodingValid: revealData.expectedEncoding});
                    } catch (error) { done({error: String(error)}); }
                })();
            """, installation_id)
            assert inspected.get("keys") == ["keep", "markup"], inspected
            assert inspected.get("restoredValue") is True and inspected.get("safeText") is True and inspected.get("revealSuccess") is True and inspected.get("storedJsonEncodingValid") is True, inspected

            bad_style = upload_backup("invalid-style.json", {
                "format": "ladybird-customizations", "version": 1,
                "customizations": [{
                    "kind": "style", "source": style_source, "enabled": False,
                    "variables": json.dumps({"accent": "url(https://example.invalid/image.png)"}),
                }],
            }, [True], "Style variable backup was rejected before staging")
            assert bad_style.get("confirmations") == [], bad_style
            style_tab = execute_async("""
                const done = arguments[arguments.length - 1];
                const tab = document.querySelector('#tab-style');
                tab.click();
                const deadline = Date.now() + 5000;
                const poll = () => tab.getAttribute('aria-selected') === 'true'
                    ? done({selected: true}) : Date.now() > deadline ? done({error: 'style filter did not load'}) : setTimeout(poll, 20);
                poll();
            """)
            assert style_tab.get("selected") is True, style_tab
            assert not any("Backup variable restore fixture" in row["name"] for row in rows())

            good_style = upload_backup("valid-style.json", {
                "format": "ladybird-customizations", "version": 1,
                "customizations": [{
                    "kind": "style", "source": style_source, "enabled": False,
                    "variables": json.dumps({"accent": "#123456"}),
                }],
            }, [True], "Style variable overrides were saved for 1 style")
            assert len(good_style.get("confirmations", [])) == 1, good_style
            style_rows = execute_async("""
                const done = arguments[arguments.length - 1];
                const deadline = Date.now() + 5000;
                const poll = () => {
                    const result = [...document.querySelectorAll('#customization-list .list-row')].map(row => ({
                        name: row.querySelector('.item-select')?.textContent || '',
                        id: row.dataset.installationId,
                    }));
                    if (result.some(row => row.name.includes('Backup variable restore fixture')))
                        return done({rows: result});
                    if (Date.now() > deadline) return done({error: 'imported style row did not appear in style filter'});
                    setTimeout(poll, 20);
                };
                poll();
            """)
            assert "error" not in style_rows, style_rows
            style_row = next(row for row in style_rows["rows"] if "Backup variable restore fixture" in row["name"])
            style_values = read_style_override("backup-restored-style-variable", style_row["id"])
            assert style_values.get("success") is True and style_values.get("overrideMatches") is True, style_values
            print("PASS: backup value restore decline/opt-in, fresh-document GM value hydration, malformed-value preflight, safe reveal, and style-variable validation/save")
        finally:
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
            server.shutdown()
            server.server_close()


def main():
    parser = argparse.ArgumentParser(description="Run focused customization backup restore coverage")
    parser.add_argument("webdriver", type=Path, help="Path to the Ladybird WebDriver executable")
    run_test(parser.parse_args().webdriver)


if __name__ == "__main__":
    main()
