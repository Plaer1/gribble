#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

"""Exercise bounded USO preprocessing through the real customization manager."""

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
    requests = []

    def do_GET(self):
        self.requests.append(self.path)
        body = b"<!doctype html><meta charset=utf-8><div id=uso-probe>USO probe</div>"
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *_args):
        pass


def start_webdriver(webdriver_binary, profile, phase):
    port = helpers["unused_port"]()
    process = subprocess.Popen([
        webdriver_binary,
        "--headless",
        "-l", "127.0.0.1",
        "-p", str(port),
        "--profile-path", str(profile),
    ])
    print(f"[USO phase {phase}] WebDriver launched pid={process.pid} port={port}", flush=True)
    helpers["wait_for_port"](port)
    session = helpers["create_session"](port)
    return process, port, session


def stop_webdriver(process, port, session):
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


def run_test(webdriver_binary):
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), FixtureHandler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    origin = f"http://127.0.0.1:{server.server_address[1]}"
    page_url = f"{origin}/uso"
    outside_url = f"{origin}/outside"
    source = f'''/* ==UserStyle==
@name USO manager integration fixture
@namespace webdriver-uso-integration
@version 1.0
@preprocessor uso
@match {origin}/*
@var select palette "Palette" {{
 * "red:Red*": "color: rgb(255, 0, 0);",
 * "blue:Blue": "color: rgb(0, 0, 255);"
 * }}
@var number spacing "Spacing" [2, 1, 4, 1, "px"]
@var text extra "Extra declaration" "background-color: rgb(0, 255, 0);"
==/UserStyle== */
@-moz-document url-prefix("{page_url}") {{
  #uso-probe {{ /*[[palette]]*/ padding-left: /*[[spacing]]*/; /*[[extra]]*/ }}
}}
'''
    imported_source = source.replace("@version 1.0", "@version 1.1", 1)

    def request(port, session, method, path, body=None):
        status, payload, raw = helpers["request"](port, method, f"/session/{session}/{path}", body)
        assert status == 200, f"WebDriver {method} {path} failed with HTTP {status}: {raw}"
        return payload["value"]

    def run_manager_phase(port, session, profile, phase, process_id):
        def step(label):
            print(f"[USO phase {phase} pid={process_id}] {label}", flush=True)

        def command(path, body=None):
            return request(port, session, "POST", path, body or {})

        def execute(script, *args):
            return command("execute/sync", {"script": script, "args": list(args)})

        def execute_async(script, *args):
            return command("execute/async", {"script": script, "args": list(args)})

        def wait_for_manager():
            ready = execute_async("""
                const done = arguments[arguments.length - 1];
                const deadline = Date.now() + 10000;
                const poll = () => document.querySelector('#new-style')
                    ? done({ready: true}) : Date.now() >= deadline
                        ? done({error: 'manager UI did not load'}) : setTimeout(poll, 20);
                poll();
            """)
            assert ready.get("ready") is True, ready

        def wait_status(needle, timeout=12000):
            result = execute_async("""
                const [needle, timeoutMs, done] = arguments;
                const deadline = Date.now() + timeoutMs;
                const poll = () => {
                    const element = document.querySelector('#global-status');
                    const status = element?.textContent || '';
                    if (element?.dataset.error === 'true') return done({error: status});
                    if (status.includes(needle)) return done({status});
                    if (Date.now() >= deadline) return done({error: `status did not include ${needle}: ${status}`});
                    setTimeout(poll, 20);
                };
                poll();
            """, needle, timeout)
            assert "error" not in result, result

        def wait_for_error():
            result = execute_async("""
                const done = arguments[arguments.length - 1];
                const deadline = Date.now() + 10000;
                const poll = () => {
                    const element = document.querySelector('#global-status');
                    if (element?.dataset.error === 'true') return done({error: element.textContent});
                    if (Date.now() >= deadline) return done({missing: true, status: element?.textContent || ''});
                    setTimeout(poll, 20);
                };
                poll();
            """)
            assert "error" in result, f"expected bounded import rejection, got {result}"
            return result["error"]

        def webui_request(message, response_name, payload):
            return execute_async("""
                const [message, responseName, payload, done] = arguments;
                window.__usoRequestSequence = (window.__usoRequestSequence || 0) + 1;
                const requestId = `uso-fixture-${Date.now()}-${window.__usoRequestSequence}`;
                let settled = false;
                const finish = result => {
                    if (settled) return;
                    settled = true;
                    clearTimeout(timeout);
                    document.removeEventListener('WebUIMessage', listener);
                    done(result);
                };
                const listener = event => {
                    if (event.detail?.name !== responseName || event.detail.data?.requestId !== requestId) return;
                    finish(event.detail.data);
                };
                const timeout = setTimeout(() => finish({success: false, error: `${responseName} timed out`}), 10000);
                document.addEventListener('WebUIMessage', listener);
                try { ladybird.sendMessage(message, {...payload, requestId}); }
                catch (error) { finish({success: false, error: String(error)}); }
            """, message, response_name, payload)

        def export_backup():
            response = webui_request("exportCustomizationBackup", "customizationBackupExported", {"includeValues": False})
            assert response.get("success") is True, response
            return response["backup"]

        def upload_backup(filename, backup):
            backup_path = profile / filename
            backup_path.write_text(json.dumps(backup))
            upload = execute("""
                const input = document.querySelector('#source-file');
                input.hidden = false;
                window.confirm = () => true;
                return input;
            """)
            command(f"element/{upload['element-6066-11e4-a52e-4f735466cecf']}/value", {"text": str(backup_path)})

        def manager_tab(expected_extra=None):
            command("url", {"url": "about:customization"})
            wait_for_manager()
            select_style(expected_extra)

        def install_style():
            result = execute_async("""
                const [source, done] = arguments;
                const deadline = Date.now() + 15000;
                const waitFor = (predicate, label) => new Promise((resolve, reject) => {
                    const poll = () => predicate() ? resolve() : Date.now() >= deadline
                        ? reject(new Error(`Timed out waiting for ${label}`)) : setTimeout(poll, 20);
                    poll();
                });
                (async () => {
                    try {
                        const tab = document.querySelector('#tab-style');
                        tab.click();
                        await waitFor(() => tab.getAttribute('aria-selected') === 'true', 'style filter');
                        document.querySelector('#new-style').click();
                        await waitFor(() => document.querySelector('#editor-context').textContent.includes('New source is parsed'), 'new style editor');
                        const editor = document.querySelector('#source-editor');
                        editor.value = source;
                        editor.dispatchEvent(new Event('input', {bubbles: true}));
                        document.querySelector('#stage-source').click();
                        await waitFor(() => !document.querySelector('#review-panel').hidden
                            && !document.querySelector('#confirm-save').disabled, 'USO review');
                        document.querySelector('#confirm-save').click();
                        await waitFor(() => document.querySelector('#review-panel').hidden
                            && [...document.querySelectorAll('#customization-list .list-row')]
                                .some(row => row.querySelector('.item-select')?.textContent.includes('USO manager integration fixture')),
                            'USO promotion');
                        done({installed: true});
                    } catch (error) { done({error: String(error)}); }
                })();
            """, source)
            assert result.get("installed") is True, result

        def select_style(expected_extra=None):
            result = execute_async("""
                const [expectedExtra, done] = arguments;
                const deadline = Date.now() + 10000;
                const poll = () => {
                    const tab = document.querySelector('#tab-style');
                    if (tab && tab.getAttribute('aria-selected') !== 'true') tab.click();
                    if (tab?.getAttribute('aria-selected') === 'true') {
                        const row = [...document.querySelectorAll('#customization-list .list-row')]
                            .find(item => item.querySelector('.item-select')?.textContent.includes('USO manager integration fixture'));
                        if (row) {
                            row.querySelector('.item-select').click();
                            const waitForVariables = () => document.querySelector('#editor-context')?.textContent.includes('Editing USO manager integration fixture')
                                && document.querySelector('#variables-form [data-variable-name="palette"]')
                                && (expectedExtra === null || document.querySelector('#variables-form [data-variable-name="extra"]')?.value === expectedExtra)
                                ? done({selected: true}) : Date.now() >= deadline
                                    ? done({error: 'USO variable controls did not load'}) : setTimeout(waitForVariables, 20);
                            waitForVariables();
                            return;
                        }
                    }
                    if (Date.now() >= deadline) return done({error: 'USO style row not found in Styles filter'});
                    setTimeout(poll, 20);
                };
                poll();
            """, expected_extra)
            assert result.get("selected") is True, result

        def visit(url, expected_color, expected_spacing, expected_background):
            command("url", {"url": url})
            observed = execute_async("""
                const [expectedColor, expectedSpacing, expectedBackground, done] = arguments;
                const deadline = Date.now() + 10000;
                const poll = () => {
                    const element = document.querySelector('#uso-probe');
                    if (element) {
                        const style = getComputedStyle(element);
                        if (style.color === expectedColor && style.paddingLeft === expectedSpacing
                            && style.backgroundColor === expectedBackground)
                            return done({color: style.color, spacing: style.paddingLeft, background: style.backgroundColor});
                    }
                    if (Date.now() >= deadline) return done({error: 'USO style did not reach expected values', element: !!document.querySelector('#uso-probe')});
                    setTimeout(poll, 20);
                };
                poll();
            """, expected_color, expected_spacing, expected_background)
            assert "error" not in observed, observed

        command("timeouts", {"script": 20000, "pageLoad": 15000})
        step("open customization manager")
        if phase == 0:
            command("url", {"url": "about:customization"})
            wait_for_manager()
            step("install USO source and review candidate")
            install_style()
            step("select installed style and verify raw source")
            select_style()
            assert execute("return document.querySelector('#source-editor').value") == source, "manager replaced original USO source"
            installation_id = execute("return [...document.querySelectorAll('#customization-list .list-row')].find(item => item.querySelector('.item-select')?.textContent.includes('USO manager integration fixture'))?.dataset.installationId")
            assert installation_id, "saved USO installation id missing"
            step("check default page rendering")
            visit(page_url, "rgb(255, 0, 0)", "2px", "rgb(0, 255, 0)")
            command("url", {"url": "about:customization"})
            select_style()
            step("save typed variable overrides")
            updated = execute_async("""
                const done = arguments[arguments.length - 1];
                const deadline = Date.now() + 10000;
                const setValue = (name, value) => {
                    const input = document.querySelector(`#variables-form [data-variable-name="${name}"]`);
                    if (!input) throw new Error(`Missing ${name} control`);
                    input.value = value;
                    input.dispatchEvent(new Event('input', {bubbles: true}));
                };
                try {
                    setValue('palette', 'blue');
                    setValue('spacing', '3');
                    setValue('extra', 'background-color: rgb(0, 0, 255);');
                    document.querySelector('#save-variables').click();
                    const poll = () => {
                        const status = document.querySelector('#global-status');
                        if (status?.dataset.error === 'true') return done({error: status.textContent});
                        if (status?.textContent.includes('Variable values saved')) return done({saved: true});
                        if (Date.now() >= deadline) return done({error: `USO save timed out: ${status?.textContent || ''}`});
                        setTimeout(poll, 20);
                    };
                    poll();
                } catch (error) { done({error: String(error)}); }
            """)
            assert updated.get("saved") is True, updated
            step("check updated rendering and URL exclusion")
            visit(page_url, "rgb(0, 0, 255)", "3px", "rgb(0, 0, 255)")
            visit(outside_url, "rgb(0, 0, 0)", "0px", "rgba(0, 0, 0, 0)")

            command("url", {"url": "about:customization"})
            select_style()
            step("reject unsafe loopback resource override")
            invalid = execute_async("""
                const [blockedUrl, done] = arguments;
                const input = document.querySelector('#variables-form [data-variable-name="extra"]');
                input.value = `background-image: url(${blockedUrl});`;
                input.dispatchEvent(new Event('input', {bubbles: true}));
                document.querySelector('#save-variables').click();
                const deadline = Date.now() + 10000;
                const poll = () => {
                    const status = document.querySelector('#global-status');
                    if (status?.dataset.error === 'true') return done({rejected: true, status: status.textContent});
                    if (Date.now() >= deadline) return done({error: 'unsafe USO update was not rejected'});
                    setTimeout(poll, 20);
                };
                poll();
            """, f"{origin}/blocked.png")
            assert invalid.get("rejected") is True, invalid
            step("verify rejected update kept last-good values")
            select_style("background-color: rgb(0, 0, 255);")
            persisted = execute("return document.querySelector('#variables-form [data-variable-name=\"extra\"]').value")
            assert persisted == "background-color: rgb(0, 0, 255);", persisted
            visit(page_url, "rgb(0, 0, 255)", "3px", "rgb(0, 0, 255)")

            step("export native USO backup with accepted source and variables")
            manager_tab("background-color: rgb(0, 0, 255);")
            installed = webui_request("getCustomization", "customizationLoaded", {"id": installation_id})
            assert installed.get("success") is True and installed.get("source") == source, installed
            backup = export_backup()
            assert backup.get("format") == "ladybird-customizations" and backup.get("version") == 1, backup
            assert len(backup.get("customizations", [])) == 1, backup.get("customizations")
            backup_record = backup["customizations"][0]
            assert backup_record.get("id") == installation_id and backup_record.get("source") == source, backup_record
            assert json.loads(backup_record["variables"]) == {
                "palette": "blue",
                "spacing": "3",
                "extra": "background-color: rgb(0, 0, 255);",
            }, backup_record.get("variables")

            step("import changed source and typed values through file upload")
            valid_backup = json.loads(json.dumps(backup))
            valid_record = valid_backup["customizations"][0]
            valid_record["source"] = imported_source
            valid_record["variables"] = json.dumps({
                "palette": "red",
                "spacing": "4",
                "extra": "background-color: rgb(255, 255, 0);",
            })
            upload_backup("uso-valid-backup.json", valid_backup)
            wait_status("Imported 1 customization")
            select_style("background-color: rgb(255, 255, 0);")
            imported_active = webui_request("getCustomization", "customizationLoaded", {"id": installation_id})
            assert imported_active.get("success") is True and imported_active.get("source") == imported_source, imported_active
            visit(page_url, "rgb(255, 0, 0)", "4px", "rgb(255, 255, 0)")

            step("reject invalid imported resource atomically")
            manager_tab("background-color: rgb(255, 255, 0);")
            before_invalid = export_backup()["customizations"][0]
            before_invalid_active = webui_request("getCustomization", "customizationLoaded", {"id": installation_id})
            invalid_backup = json.loads(json.dumps(valid_backup))
            invalid_backup["customizations"][0]["source"] = imported_source.replace("@version 1.1", "@version 1.2", 1)
            invalid_backup["customizations"][0]["variables"] = json.dumps({
                "palette": "blue",
                "spacing": "2",
                "extra": f"background-image: url({origin}/blocked.png);",
            })
            upload_backup("uso-invalid-backup.json", invalid_backup)
            rejection = wait_for_error()
            assert "USO" in rejection or "style variable" in rejection.lower(), rejection
            after_invalid = export_backup()["customizations"][0]
            after_invalid_active = webui_request("getCustomization", "customizationLoaded", {"id": installation_id})
            assert after_invalid["source"] == before_invalid["source"] == imported_source
            assert after_invalid["variables"] == before_invalid["variables"]
            assert after_invalid_active.get("revision") == before_invalid_active.get("revision")
            visit(page_url, "rgb(255, 0, 0)", "4px", "rgb(255, 255, 0)")

            step("rollback to previous source while retaining imported values")
            manager_tab("background-color: rgb(255, 255, 0);")
            rolled_back = execute_async("""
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
            """, source)
            assert rolled_back.get("restored") is True, rolled_back
            rollback_record = export_backup()["customizations"][0]
            assert rollback_record["source"] == source
            assert json.loads(rollback_record["variables"]) == json.loads(valid_record["variables"])
            visit(page_url, "rgb(255, 0, 0)", "4px", "rgb(255, 255, 0)")
        else:
            step("verify persisted style after restart")
            command("url", {"url": page_url})
            visit(page_url, "rgb(255, 0, 0)", "4px", "rgb(255, 255, 0)")
            command("url", {"url": "about:customization"})
            wait_for_manager()
            select_style("background-color: rgb(255, 255, 0);")
            assert execute("return document.querySelector('#source-editor').value") == source, "rollback source did not persist across restart"
            assert execute("return document.querySelector('#variables-form [data-variable-name=\"palette\"]').value") == "red"
            assert execute("return document.querySelector('#variables-form [data-variable-name=\"spacing\"]').value") == "4"

    try:
        with tempfile.TemporaryDirectory(prefix="ladybird-customization-uso-") as directory:
            profile = Path(directory)
            (profile / "config").mkdir()
            for phase in range(2):
                process, port, session = start_webdriver(webdriver_binary, profile, phase)
                try:
                    run_manager_phase(port, session, profile, phase, process.pid)
                finally:
                    stop_webdriver(process, port, session)
    finally:
        server.shutdown()
        server.server_close()
    assert "/blocked.png" not in FixtureHandler.requests, "rejected USO resource update reached the loopback server"
    print("PASS: USO manager install, variable update, resource rejection, outside exclusion, backup export/import, atomic invalid import, rollback, and restart persistence")


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("webdriver", type=Path)
    args = parser.parse_args()
    run_test(args.webdriver)


if __name__ == "__main__":
    main()
