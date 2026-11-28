#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

"""End-to-end Stylus compilation through the real customization manager."""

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
        body = b"<!doctype html><meta charset=utf-8><title>stylus fixture</title><div id=stylus-probe><span class=child>probe</span></div>"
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

    def stylus_source(version="1.0", tone="#ff0000", gap="8"):
        body = """@-moz-document url-prefix("__POSITIVE__")
  #stylus-probe
    color: tone
    border-color: lighten(tone, 10%)
    .child
      display: block
      width: gap * 2
@-moz-document url-prefix("__NEGATIVE__")
  #stylus-probe
    color: #123456
"""
        return f"""/* ==UserStyle==
@name Stylus manager integration fixture
@namespace webdriver-stylus-integration
@version {version}
@preprocessor stylus
@match {origin}/*
@var color tone "Tone" {tone}
@var range gap "Gap" [{gap}, 1, 16, 1, "px"]
==/UserStyle== */
""" + body.replace("__POSITIVE__", positive_url).replace("__NEGATIVE__", negative_url)

    original_source = stylus_source()
    imported_source = stylus_source(version="1.1", tone="#00ff00")
    invalid_source = stylus_source(version="1.2").replace("#stylus-probe\n    color: tone", "@require 'file:///etc/passwd'\n#stylus-probe\n    color: tone", 1)

    def start_webdriver(profile):
        process, port = helpers["launch_webdriver"](webdriver_binary, "--headless", "--profile-path", str(profile))
        try:
            session = helpers["create_session"](port)
        except BaseException:
            close_webdriver(process, port, None)
            raise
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

    with tempfile.TemporaryDirectory(prefix="ladybird-customization-stylus-") as directory:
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

            def select_style():
                ready = execute_async("""
                    const done = arguments[arguments.length - 1];
                    const deadline = Date.now() + 10000;
                    const poll = () => {
                        const tab = document.querySelector('#tab-style');
                        if (tab) {
                            if (tab.getAttribute('aria-selected') !== 'true') tab.click();
                            const row = [...document.querySelectorAll('#customization-list .list-row')]
                                .find(item => item.querySelector('.item-select')?.textContent.includes('Stylus manager integration fixture'));
                            if (row) {
                                row.querySelector('.item-select').click();
                                const context = document.querySelector('#editor-context')?.textContent || '';
                                if (context.includes('Editing Stylus manager integration fixture')) return done({selected: true});
                            }
                        }
                        if (Date.now() >= deadline) return done({error: 'saved Stylus style did not load'});
                        setTimeout(poll, 20);
                    };
                    poll();
                """)
                assert ready.get("selected") is True, ready

            def wait_for_status(needle):
                result = execute_async("""
                    const [needle, done] = arguments;
                    const deadline = Date.now() + 15000;
                    const poll = () => {
                        const status = document.querySelector('#global-status');
                        if (status?.dataset.error === 'true') return done({error: status.textContent});
                        if ((status?.textContent || '').includes(needle)) return done({ok: true, status: status.textContent});
                        if (Date.now() >= deadline) return done({error: `timed out waiting for ${needle}: ${status?.textContent || ''}`});
                        setTimeout(poll, 20);
                    };
                    poll();
                """, needle)
                assert result.get("ok") is True, result

            def install(source):
                result = execute_async("""
                    const [source, done] = arguments;
                    const deadline = Date.now() + 15000;
                    const wait = (predicate, label) => new Promise((resolve, reject) => {
                        const poll = () => predicate() ? resolve() : Date.now() >= deadline
                            ? reject(new Error(`timed out waiting for ${label}`)) : setTimeout(poll, 20);
                        poll();
                    });
                    (async () => {
                        try {
                            document.querySelector('#tab-style').click();
                            await wait(() => document.querySelector('#tab-style').getAttribute('aria-selected') === 'true', 'Styles filter');
                            document.querySelector('#new-style').click();
                            await wait(() => document.querySelector('#editor-context').textContent.includes('New source is parsed'), 'new editor');
                            const editor = document.querySelector('#source-editor');
                            editor.value = source;
                            editor.dispatchEvent(new Event('input', {bubbles: true}));
                            document.querySelector('#stage-source').click();
                            await wait(() => !document.querySelector('#review-panel').hidden && !document.querySelector('#confirm-save').disabled, 'candidate review');
                            document.querySelector('#confirm-save').click();
                            await wait(() => document.querySelector('#review-panel').hidden
                                && [...document.querySelectorAll('#customization-list .list-row')].some(row => row.querySelector('.item-select')?.textContent.includes('Stylus manager integration fixture')),
                                'saved item');
                            done({saved: true});
                        } catch (error) { done({error: String(error)}); }
                    })();
                """, source)
                assert result.get("saved") is True, result

            def read_active(request_id):
                return execute_async("""
                    const [id, requestId, done] = arguments;
                    const listener = event => {
                        if (event.detail?.name !== 'customizationLoaded' || event.detail.data?.requestId !== requestId) return;
                        document.removeEventListener('WebUIMessage', listener);
                        done({success: event.detail.data.success === true, source: event.detail.data.source || '', revision: event.detail.data.revision});
                    };
                    document.addEventListener('WebUIMessage', listener);
                    ladybird.sendMessage('getCustomization', {id, requestId});
                """, installation_id, request_id)

            def visit(url, expected_color, expected_width=None, expected_border=None):
                command("url", {"url": url})
                result = execute_async("""
                    const [expectedColor, expectedWidth, expectedBorder, done] = arguments;
                    const deadline = Date.now() + 10000;
                    const poll = () => {
                        const probe = document.querySelector('#stylus-probe');
                        if (probe) {
                            probe.getBoundingClientRect();
                            const color = getComputedStyle(probe).color;
                            const border = getComputedStyle(probe).borderTopColor;
                            const width = getComputedStyle(probe.querySelector('.child')).width;
                            if (color === expectedColor && (!expectedBorder || border === expectedBorder)
                                && (!expectedWidth || width === expectedWidth)) return done({color, border, width});
                        }
                        if (Date.now() >= deadline) return done({error: 'unexpected computed style', color: probe ? getComputedStyle(probe).color : null, border: probe ? getComputedStyle(probe).borderTopColor : null, width: probe ? getComputedStyle(probe.querySelector('.child')).width : null});
                        setTimeout(poll, 25);
                    };
                    poll();
                """, expected_color, expected_width, expected_border)
                assert "error" not in result, result

            command("timeouts", {"script": 16000, "pageLoad": 16000})
            manager_tab()
            install(original_source)
            select_style()
            assert execute("return document.querySelector('#source-editor').value") == original_source, "compiled output replaced editable source"
            row = execute("return [...document.querySelectorAll('#customization-list .list-row')].find(item => item.querySelector('.item-select')?.textContent.includes('Stylus manager integration fixture'))?.dataset.installationId")
            installation_id = row
            assert installation_id, "saved Stylus installation id missing"
            active = read_active("stylus-installed-source")
            assert active.get("success") and active.get("source") == original_source

            visit(positive_url, "rgb(255, 0, 0)", "16px", "rgb(255, 26, 26)")
            visit(negative_url, "rgb(18, 52, 86)")
            visit(outside_url, "rgb(0, 0, 0)")

            # Change a typed color and numeric range, then use the explicit compile action.
            manager_tab()
            select_style()
            saved_vars = execute_async("""
                const done = arguments[arguments.length - 1];
                const deadline = Date.now() + 12000;
                const poll = () => {
                    const color = document.querySelector('#variables-form [data-variable-name="tone"]');
                    const range = document.querySelector('#variables-form [data-variable-name="gap"]');
                    if (color && range) {
                        color.value = '#0000ff';
                        range.value = '4';
                        color.dispatchEvent(new Event('input', {bubbles: true}));
                        range.dispatchEvent(new Event('input', {bubbles: true}));
                        document.querySelector('#save-variables').click();
                        const check = () => {
                            const status = document.querySelector('#global-status');
                            if (status?.dataset.error === 'true') return done({error: status.textContent});
                            if ((status?.textContent || '').includes('saved atomically')) return done({saved: true});
                            if (Date.now() >= deadline) return done({error: `variable update timed out: ${status?.textContent || ''}`});
                            setTimeout(check, 20);
                        };
                        check();
                        return;
                    }
                    if (Date.now() >= deadline) return done({error: 'typed controls did not appear'});
                    setTimeout(poll, 20);
                };
                poll();
            """)
            assert saved_vars.get("saved") is True, saved_vars
            recompiled = execute_async("""
                const done = arguments[arguments.length - 1];
                const button = document.querySelector('#recompile-less');
                if (!button || button.hidden) return done({error: 'explicit compile action missing for Stylus'});
                button.click();
                const deadline = Date.now() + 12000;
                const poll = () => {
                    const status = document.querySelector('#global-status');
                    if (status?.dataset.error === 'true') return done({error: status.textContent});
                    if ((status?.textContent || '').includes('Compiled output was refreshed')) return done({ok: true});
                    if (Date.now() >= deadline) return done({error: `compile action timed out: ${status?.textContent || ''}`});
                    setTimeout(poll, 20);
                };
                poll();
            """)
            assert recompiled.get("ok") is True, recompiled
            assert execute("return document.querySelector('#source-editor').value") == original_source
            visit(positive_url, "rgb(0, 0, 255)", "8px", "rgb(26, 26, 255)")

            # Invalid compiler input must leave the previous good source and generated CSS active.
            manager_tab()
            select_style()
            failed = execute_async("""
                const [source, done] = arguments;
                const deadline = Date.now() + 15000;
                const poll = () => {
                    const editor = document.querySelector('#source-editor');
                    if (!editor) return Date.now() >= deadline ? done({error: 'editor unavailable'}) : setTimeout(poll, 20);
                    editor.value = source;
                    editor.dispatchEvent(new Event('input', {bubbles: true}));
                    document.querySelector('#stage-source').click();
                    const review = () => {
                        const panel = document.querySelector('#review-panel');
                        if (panel && !panel.hidden) {
                            document.querySelector('#confirm-save').click();
                            const status = () => {
                                const current = document.querySelector('#global-status');
                                if (current?.dataset.error === 'true') return done({rejected: true});
                                if (Date.now() >= deadline) return done({error: `invalid compile did not fail: ${current?.textContent || ''}`});
                                setTimeout(status, 20);
                            };
                            status();
                            return;
                        }
                        if (Date.now() >= deadline) return done({error: 'invalid candidate did not reach review'});
                        setTimeout(review, 20);
                    };
                    review();
                };
                poll();
            """, invalid_source)
            assert failed.get("rejected") is True, failed
            unchanged = read_active("stylus-source-after-invalid-update")
            assert unchanged.get("success") and unchanged.get("source") == original_source
            visit(positive_url, "rgb(0, 0, 255)", "8px", "rgb(26, 26, 255)")

            # Backup import restores a changed raw source and typed values in one accepted flow.
            manager_tab()
            select_style()
            backup_path = profile / "stylus-backup.json"
            backup_path.write_text(json.dumps({
                "format": "ladybird-customizations", "version": 1,
                "customizations": [{
                    "id": installation_id, "kind": "style", "source": imported_source, "enabled": True,
                    "variables": json.dumps({"tone": "#00ff00", "gap": "8"}),
                }],
            }))
            upload = execute("""
                const input = document.querySelector('#source-file');
                input.hidden = false;
                window.confirm = () => true;
                return input;
            """)
            command(f"element/{upload['element-6066-11e4-a52e-4f735466cecf']}/value", {"text": str(backup_path)})
            wait_for_status("Imported 1 customization")
            select_style()
            imported = read_active("stylus-imported-source")
            assert imported.get("success") and imported.get("source") == imported_source
            visit(positive_url, "rgb(0, 255, 0)", "16px", "rgb(26, 255, 26)")

            # Rollback compiles the previous source with current typed values.
            manager_tab()
            select_style()
            rollback = execute_async("""
                const [expected, done] = arguments;
                const deadline = Date.now() + 15000;
                window.confirm = () => true;
                document.querySelector('#rollback-source').click();
                const poll = () => {
                    const editor = document.querySelector('#source-editor');
                    const status = document.querySelector('#global-status');
                    if (status?.dataset.error === 'true') return done({error: status.textContent});
                    if (editor?.value === expected) return done({restored: true});
                    if (Date.now() >= deadline) return done({error: `rollback timed out: ${status?.textContent || ''}`});
                    setTimeout(poll, 20);
                };
                poll();
            """, original_source)
            assert rollback.get("restored") is True, rollback
            rolled_back = read_active("stylus-rollback-source")
            assert rolled_back.get("success") and rolled_back.get("source") == original_source
            visit(positive_url, "rgb(0, 255, 0)", "16px", "rgb(26, 255, 26)")

            close_webdriver(process, port, session)
            process = session = None
            process, port, session = start_webdriver(profile)
            command("timeouts", {"script": 16000, "pageLoad": 16000})
            manager_tab()
            select_style()
            assert execute("return document.querySelector('#source-editor').value") == original_source
            visit(positive_url, "rgb(0, 255, 0)", "16px", "rgb(26, 255, 26)")
            visit(negative_url, "rgb(18, 52, 86)")
            visit(outside_url, "rgb(0, 0, 0)")
            print("PASS: real manager Stylus install, original source preservation, nested/section CSS, typed arithmetic/color variables, explicit compile, invalid-update last-good preservation, atomic backup import, rollback, and same-profile restart")
        finally:
            if process is not None:
                close_webdriver(process, port, session)
            server.shutdown()
            server.server_close()


def main():
    parser = argparse.ArgumentParser(description="Run the real customization manager Stylus integration test")
    parser.add_argument("webdriver", type=Path, help="Path to the Ladybird WebDriver executable")
    run_test(str(parser.parse_args().webdriver))


if __name__ == "__main__":
    main()
