#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

"""End-to-end Less UserCSS compilation through the real customization manager."""

import argparse
import http.server
import json
import runpy
import subprocess
import tempfile
import threading
from pathlib import Path

helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-delete-session.py")))


class FixtureHandler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        body = b"""<!doctype html><meta charset=utf-8><title>less fixture</title>
            <div id=less-probe><div class=child>probe</div></div>"""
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
    positive_url = f"{origin}/positive"
    negative_url = f"{origin}/negative"
    outside_url = f"{origin}/outside"

    def less_source(version="1.0", accent="#ff0000"):
        body = """@-moz-document url-prefix(\"__POSITIVE__\") {
  #less-probe {
    color: @accent;
    .child { width: (@spacing * 1px); }
  }
}
@-moz-document url-prefix(\"__NEGATIVE__\") {
  #less-probe { color: #123456; }
}
"""
        return f"""/* ==UserStyle==
@name Less manager integration fixture
@namespace webdriver-less-integration
@version {version}
@preprocessor less
@match {origin}/*
@var color accent \"Accent\" {accent}
@var number spacing \"Spacing\" 2
==/UserStyle== */
""" + body.replace("__POSITIVE__", positive_url).replace("__NEGATIVE__", negative_url)

    good_source = less_source()
    enabled_source = less_source(version="1.1", accent="#0000ff")
    invalid_source = less_source(version="1.2").replace("color: @accent;", "color: @missing;")

    def start_webdriver(profile):
        port = helpers["unused_port"]()
        process = subprocess.Popen([
            webdriver_binary,
            "--headless",
            "-l", "127.0.0.1",
            "-p", str(port),
            "--profile-path", str(profile),
        ])
        helpers["wait_for_port"](port)
        session = helpers["create_session"](port)
        return process, port, session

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

    with tempfile.TemporaryDirectory(prefix="ladybird-customization-less-") as directory:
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

            def wait_status(needle, timeout=12000):
                return execute_async("""
                    const [needle, timeoutMs, done] = arguments;
                    const deadline = Date.now() + timeoutMs;
                    const poll = () => {
                    const statusElement = document.querySelector('#global-status');
                    const status = statusElement?.textContent || '';
                    if (statusElement?.dataset.error === 'true')
                        return done({error: `operation failed before ${needle}: ${status}`});
                        if (status.includes(needle)) return done({status});
                        if (Date.now() >= deadline) return done({error: `status did not include ${needle}: ${status}`});
                        setTimeout(poll, 20);
                    };
                    poll();
                """, needle, timeout)

            def manager_tab():
                command("url", {"url": "about:customization"})
                ready = execute_async("""
                    const done = arguments[arguments.length - 1];
                    const deadline = Date.now() + 10000;
                    const poll = () => document.querySelector('#new-style')
                        ? done({ready: true}) : Date.now() >= deadline
                            ? done({error: 'manager UI did not load'}) : setTimeout(poll, 20);
                    poll();
                """)
                assert ready.get("ready") is True, ready

            def install_style(source, expected_name):
                result = execute_async("""
                    const [source, expectedName, done] = arguments;
                    const deadline = Date.now() + 12000;
                    const waitFor = (predicate, label) => new Promise((resolve, reject) => {
                        const poll = () => predicate() ? resolve() : Date.now() >= deadline
                            ? reject(new Error(`Timed out waiting for ${label}`)) : setTimeout(poll, 20);
                        poll();
                    });
                    (async () => {
                        try {
                            const tab = document.querySelector('#tab-style');
                            tab.click();
                            await waitFor(() => tab.getAttribute('aria-selected') === 'true', 'styles filter');
                            document.querySelector('#new-style').click();
                            await waitFor(() => document.querySelector('#editor-context').textContent.includes('New source is parsed'), 'new style editor');
                            const editor = document.querySelector('#source-editor');
                            editor.value = source;
                            editor.dispatchEvent(new Event('input', {bubbles: true}));
                            document.querySelector('#stage-source').click();
                            await waitFor(() => !document.querySelector('#review-panel').hidden
                                && !document.querySelector('#confirm-save').disabled, 'reviewed Less style');
                            document.querySelector('#confirm-save').click();
                            const statusElement = document.querySelector('#global-status');
                            const statusBefore = statusElement.textContent;
                            const promoted = await new Promise((resolve, reject) => {
                                const poll = () => {
                                    const status = statusElement.textContent || '';
                                    if (statusElement.dataset.error === 'true')
                                        return reject(new Error(`Promotion failed: ${status}`));
                                    const row = [...document.querySelectorAll('#customization-list .list-row')]
                                        .find(item => item.querySelector('.item-select')?.textContent.includes(expectedName));
                                    if (document.querySelector('#review-panel').hidden && row)
                                        return resolve({rowId: row.dataset.installationId || ''});
                                    if (Date.now() >= deadline) {
                                        const rows = [...document.querySelectorAll('#customization-list .list-row')]
                                            .map(item => item.querySelector('.item-select')?.textContent || '');
                                        return reject(new Error(JSON.stringify({
                                            phase: 'promotion-result', statusBefore, status, reviewHidden: document.querySelector('#review-panel').hidden,
                                            confirmDisabled: document.querySelector('#confirm-save').disabled, rows,
                                        })));
                                    }
                                    setTimeout(poll, 20);
                                };
                                poll();
                            });
                            done({saved: true, rowId: promoted.rowId});
                        } catch (error) { done({error: String(error)}); }
                    })();
                """, source, expected_name)
                assert result.get("saved") is True, result
                return result

            def select_style(name):
                result = execute_async("""
                    const [name, done] = arguments;
                    const deadline = Date.now() + 8000;
                    const state = () => ({
                        status: document.querySelector('#global-status')?.textContent || '',
                        filterSelected: document.querySelector('#tab-style')?.getAttribute('aria-selected') || '',
                        rows: [...document.querySelectorAll('#customization-list .list-row')]
                            .map(item => item.querySelector('.item-select')?.textContent || ''),
                        editorContext: document.querySelector('#editor-context')?.textContent || '',
                    });
                    const waitFor = (predicate, label) => new Promise((resolve, reject) => {
                        const poll = () => {
                            const value = predicate();
                            if (value) return resolve(value);
                            if (Date.now() >= deadline)
                                return reject(new Error(`Timed out waiting for ${label}: ${JSON.stringify(state())}`));
                            setTimeout(poll, 20);
                        };
                        poll();
                    });
                    (async () => {
                      try {
                        const tab = await waitFor(() => document.querySelector('#tab-style'), 'style tab');
                        if (tab.getAttribute('aria-selected') !== 'true')
                            tab.click();
                        await waitFor(() => tab.getAttribute('aria-selected') === 'true', 'styles filter selection');
                        const status = document.querySelector('#global-status');
                        status.textContent = '__waiting_for_style_selection__';
                        status.dataset.error = 'false';
                        let row = null;
                        await waitFor(() => {
                            row = [...document.querySelectorAll('#customization-list .list-row')]
                                .find(item => item.querySelector('.item-select')?.textContent.includes(name));
                            return row;
                        }, `style row ${name}`);
                        row.querySelector('.item-select').click();
                        await waitFor(() => document.querySelector('#editor-context')?.textContent.includes(`Editing ${name}`)
                            && status.textContent.startsWith(`Loaded ${name}.`), `loaded style ${name}`);
                        done({selected: true});
                      } catch (error) {
                        done({error: String(error)});
                      }
                    })();
                """, name)
                assert result.get("selected") is True, result

            def read_active(request_id):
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
                """, installation_id, request_id)

            def visit(url, expected_color, expect_width):
                command("url", {"url": url})
                observed = execute_async("""
                    const [expectedColor, expectWidth, done] = arguments;
                    const deadline = Date.now() + 10000;
                    const poll = () => {
                        const probe = document.querySelector('#less-probe');
                        if (probe) {
                            probe.getBoundingClientRect();
                            const color = getComputedStyle(probe).color;
                            const width = getComputedStyle(document.querySelector('#less-probe .child')).width;
                            if (color === expectedColor && (!expectWidth || width === '2px'))
                                return done({color, width});
                        }
                        if (Date.now() >= deadline)
                            return done({error: 'compiled style did not reach expected computed values', color: document.querySelector('#less-probe') ? getComputedStyle(document.querySelector('#less-probe')).color : null});
                        setTimeout(poll, 25);
                    };
                    poll();
                """, expected_color, expect_width)
                assert "error" not in observed, observed

            command("timeouts", {"script": 15000, "pageLoad": 15000})
            manager_tab()
            install_style(good_source, "Less manager integration fixture")

            # Source remains the exact editable metadata+Less text; compilation is derived only.
            select_style("Less manager integration fixture")
            source_roundtrip = execute("return document.querySelector('#source-editor').value")
            assert source_roundtrip == good_source, "manager replaced the original Less source with compiled CSS"
            row = execute("return [...document.querySelectorAll('#customization-list .list-row')].find(item => item.querySelector('.item-select')?.textContent.includes('Less manager integration fixture'))?.dataset.installationId")
            installation_id = row
            assert installation_id, "saved style did not expose its installation identity"
            active = read_active("less-active-source-after-install")
            assert active.get("success") and active.get("source") == good_source, {"success": active.get("success"), "sourceMatches": active.get("source") == good_source}

            visit(positive_url, "rgb(255, 0, 0)", True)
            visit(negative_url, "rgb(18, 52, 86)", False)
            visit(outside_url, "rgb(0, 0, 0)", False)

            # Change an approved typed metadata variable; the helper recompiles and the next
            # matching document receives the new artifact. Existing documents are reload-only.
            command("url", {"url": "about:customization"})
            select_style("Less manager integration fixture")
            variable_save = execute_async("""
                const done = arguments[arguments.length - 1];
                const deadline = Date.now() + 10000;
                const poll = () => {
                    const input = document.querySelector('#variables-form [data-variable-name="accent"]');
                    if (!input) return Date.now() >= deadline ? done({error: 'accent control did not load'}) : setTimeout(poll, 20);
                    input.value = '#0000ff';
                    input.dispatchEvent(new Event('input', {bubbles: true}));
                    document.querySelector('#save-variables').click();
                    const check = () => {
                        const status = document.querySelector('#global-status')?.textContent || '';
                        if (status.includes('Variable values saved') || status.includes('compiled'))
                            return done({saved: document.querySelector('#global-status').dataset.error !== 'true', status});
                        if (Date.now() >= deadline) return done({error: `variable compile did not finish: ${status}`});
                        setTimeout(check, 20);
                    };
                    check();
                };
                poll();
            """)
            assert variable_save.get("saved") is True, variable_save

            # Explicit recompile is tied to the selected saved revision and leaves source intact.
            recompiled = execute_async("""
                const done = arguments[arguments.length - 1];
                const button = document.querySelector('#recompile-less');
                if (!button || button.hidden) return done({error: 'Less recompile action was not available'});
                button.click();
                const deadline = Date.now() + 10000;
                const poll = () => {
                    const statusElement = document.querySelector('#global-status');
                    const status = statusElement?.textContent || '';
                    if (statusElement?.dataset.error === 'true') return done({error: status});
                    if (status.includes('Compiled output was refreshed for this saved revision')) return done({ok: true, status});
                    if (Date.now() >= deadline) return done({error: `recompile did not finish: ${status}`});
                    setTimeout(poll, 20);
                };
                poll();
            """)
            assert recompiled.get("ok") is True, recompiled
            assert execute("return document.querySelector('#source-editor').value") == good_source

            visit(positive_url, "rgb(0, 0, 255)", True)

            # A canceled candidate does not change active source; an invalid Less candidate
            # fails compilation and preserves the last-good source and generated stylesheet.
            command("url", {"url": "about:customization"})
            select_style("Less manager integration fixture")
            cancelled = execute_async("""
                const done = arguments[arguments.length - 1];
                const editor = document.querySelector('#source-editor');
                const original = editor.value;
                editor.value = original.replace('@version 1.0', '@version 1.05');
                editor.dispatchEvent(new Event('input', {bubbles: true}));
                document.querySelector('#stage-source').click();
                const deadline = Date.now() + 8000;
                const poll = () => {
                    const review = document.querySelector('#review-panel');
                    if (review && !review.hidden) {
                        document.querySelector('#cancel-review').click();
                        return done({cancelled: true, editorPreserved: editor.value.includes('@version 1.05')});
                    }
                    if (Date.now() >= deadline) return done({error: 'review did not appear'});
                    setTimeout(poll, 20);
                };
                poll();
            """)
            assert cancelled.get("cancelled") and cancelled.get("editorPreserved"), cancelled
            command("url", {"url": "about:customization"})
            select_style("Less manager integration fixture")
            editor_changed = execute_async("""
                const [invalidSource, done] = arguments;
                const editor = document.querySelector('#source-editor');
                editor.value = invalidSource;
                editor.dispatchEvent(new Event('input', {bubbles: true}));
                document.querySelector('#stage-source').click();
                const deadline = Date.now() + 8000;
                const poll = () => {
                    const review = document.querySelector('#review-panel');
                    if (review && !review.hidden) {
                        document.querySelector('#confirm-save').click();
                        const check = () => {
                            const status = document.querySelector('#global-status')?.textContent || '';
                            if (document.querySelector('#global-status').dataset.error === 'true')
                                return done({rejected: true, status});
                            if (Date.now() >= deadline) return done({error: `invalid compile did not fail: ${status}`});
                            setTimeout(check, 20);
                        };
                        check();
                        return;
                    }
                    if (Date.now() >= deadline) return done({error: 'invalid candidate review did not appear'});
                    setTimeout(poll, 20);
                };
                poll();
            """, invalid_source)
            assert editor_changed.get("rejected") is True, editor_changed
            failed_active = read_active("less-active-after-invalid-candidate")
            assert failed_active.get("success") and failed_active.get("source") == good_source, {"success": failed_active.get("success"), "sourceMatches": failed_active.get("source") == good_source}
            visit(positive_url, "rgb(0, 0, 255)", True)

            # Import a Less backup with both a changed source version and typed variable
            # override. This path must promote the source and compiled variable artifact
            # together; the UI asks for the ordinary import confirmation only.
            manager_tab()
            select_style("Less manager integration fixture")
            imported_source = less_source(version="1.1", accent="#00ff00")
            backup_path = profile / "less-backup.json"
            backup_path.write_text(json.dumps({
                "format": "ladybird-customizations",
                "version": 1,
                "customizations": [{
                    "id": installation_id,
                    "kind": "style",
                    "source": imported_source,
                    "enabled": True,
                    "variables": json.dumps({"accent": "#00ff00", "spacing": "2"}),
                }],
            }))
            import_setup = execute("""
                const input = document.querySelector('#source-file');
                input.hidden = false;
                document.querySelector('#global-status').textContent = '';
                document.querySelector('#global-status').dataset.error = 'false';
                window.confirm = () => true;
                return input;
            """)
            command(f"element/{import_setup['element-6066-11e4-a52e-4f735466cecf']}/value", {"text": str(backup_path)})
            imported = wait_status("Imported 1 customization")
            assert "error" not in imported, imported
            select_style("Less manager integration fixture")
            imported_readback = read_active("less-active-after-import")
            assert imported_readback.get("success") and imported_readback.get("source") == imported_source, {"success": imported_readback.get("success"), "sourceMatches": imported_readback.get("source") == imported_source}
            imported_variable = execute_async("""
                const done = arguments[arguments.length - 1];
                const deadline = Date.now() + 8000;
                const poll = () => {
                    const input = document.querySelector('#variables-form [data-variable-name="accent"]');
                    if (input) return done({value: input.value});
                    if (Date.now() >= deadline) return done({error: 'imported variable control did not load'});
                    setTimeout(poll, 20);
                };
                poll();
            """)
            assert imported_variable.get("value") == "#00ff00", imported_variable
            visit(positive_url, "rgb(0, 255, 0)", True)

            # Rollback recompiles the previous raw revision with the current validated
            # override, then the same-profile restart below exercises artifact hydration.
            command("url", {"url": "about:customization"})
            select_style("Less manager integration fixture")
            rollback = execute_async("""
                const [expectedSource, done] = arguments;
                const editor = document.querySelector('#source-editor');
                if (editor.value === expectedSource) return done({error: 'fixture began on the rollback target already'});
                const deadline = Date.now() + 12000;
                window.confirm = () => true;
                document.querySelector('#global-status').textContent = '__waiting_for_rollback__';
                document.querySelector('#global-status').dataset.error = 'false';
                document.querySelector('#rollback-source').click();
                const poll = () => {
                    if (document.querySelector('#global-status')?.dataset.error === 'true')
                        return done({error: document.querySelector('#global-status').textContent});
                    if (editor.value === expectedSource)
                        return done({restored: true});
                    if (Date.now() >= deadline)
                        return done({error: `rollback did not reload the exact target source; status=${document.querySelector('#global-status')?.textContent || ''}`});
                    setTimeout(poll, 20);
                };
                poll();
            """, good_source)
            assert rollback.get("restored") is True, rollback
            rolled_back = read_active("less-active-after-rollback")
            assert rolled_back.get("success") and rolled_back.get("source") == good_source, {"success": rolled_back.get("success"), "sourceMatches": rolled_back.get("source") == good_source}
            visit(positive_url, "rgb(0, 255, 0)", True)

            # The same temporary profile is reopened to prove the stored artifact is reused.
            close_webdriver(process, port, session)
            process = None
            session = None
            process, port, session = start_webdriver(profile)
            command("timeouts", {"script": 12000, "pageLoad": 12000})
            manager_tab()
            select_style("Less manager integration fixture")
            assert execute("return document.querySelector('#source-editor').value") == good_source
            visit(positive_url, "rgb(0, 255, 0)", True)
            visit(negative_url, "rgb(18, 52, 86)", False)
            visit(outside_url, "rgb(0, 0, 0)", False)
            print("PASS: real manager Less install, original source preservation, generated sections, typed variable recompilation, explicit recompile, invalid-update last-good preservation, atomic Less backup source/variable restore, compiled rollback, and same-profile restart")
        finally:
            if process is not None:
                close_webdriver(process, port, session)
            server.shutdown()
            server.server_close()


def main():
    parser = argparse.ArgumentParser(description="Run the real customization manager Less integration test")
    parser.add_argument("webdriver", type=Path, help="Path to the Ladybird WebDriver executable")
    run_test(str(parser.parse_args().webdriver))


if __name__ == "__main__":
    main()
