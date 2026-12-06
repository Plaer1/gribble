#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

"""Exercise document-scoped userstyle PNG admission through the real manager."""

import argparse
import http.server
import runpy
import subprocess
import tempfile
import threading
from pathlib import Path

helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-delete-session.py")))

PNG_URL = "data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGP4z8DwHwAFAAH/iZk9HQAAAABJRU5ErkJggg=="
MAX_OCCURRENCES = 128


class FixtureHandler(http.server.BaseHTTPRequestHandler):
    paths = []

    def do_GET(self):
        self.paths.append(self.path)
        body = b"<!doctype html><meta charset=utf-8><title>image budget</title><div class=budget-probe>probe</div>"
        self.send_response(200)
        self.send_header("Content-Type", "text/html; charset=utf-8")
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        self.wfile.write(body)

    def log_message(self, *_args):
        pass


def run_test(webdriver_binary):
    FixtureHandler.paths = []
    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), FixtureHandler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    origin = f"http://127.0.0.1:{server.server_address[1]}"
    try:
        with tempfile.TemporaryDirectory(prefix="ladybird-usercss-image-budget-") as directory:
            profile = Path(directory)
            (profile / "config").mkdir()
            port = helpers["unused_port"]()
            process = subprocess.Popen([
                webdriver_binary,
                "--headless",
                "-l", "127.0.0.1",
                "-p", str(port),
                "--profile-path", str(profile),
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

                def make_source(name, body):
                    return f"""/* ==UserStyle==
@name {name}
@namespace webdriver-usercss-image-budget
@version 1.0
@preprocessor default
@match {origin}/*
==/UserStyle== */
{body}
"""

                def install_style(source, name):
                    result = execute_async("""
                        const [source, name, done] = arguments;
                        const deadline = Date.now() + 12000;
                        const status = () => document.querySelector('#global-status')?.textContent || '';
                        const waitFor = (predicate, label) => new Promise((resolve, reject) => {
                            const poll = () => predicate() ? resolve() : Date.now() >= deadline
                                ? reject(new Error(`Timed out waiting for ${label}`)) : setTimeout(poll, 20);
                            poll();
                        });
                        const rowNamed = () => [...document.querySelectorAll('#customization-list .list-row')]
                            .find(row => row.querySelector('.item-select')?.textContent.includes(name));
                        const diagnostic = () => ({
                            status: status(),
                            styleFilter: document.querySelector('#tab-style')?.getAttribute('aria-selected') || '',
                            context: document.querySelector('#editor-context')?.textContent || '',
                            row: rowNamed() ? {
                                id: rowNamed().dataset.installationId || '',
                                enabled: !!rowNamed().querySelector('.list-enabled input')?.checked,
                                label: rowNamed().querySelector('.item-select')?.textContent || '',
                            } : null,
                        });
                        (async () => {
                            try {
                                await waitFor(() => !!document.querySelector('#new-style'), 'manager UI');
                                const styleTab = document.querySelector('#tab-style');
                                if (styleTab.getAttribute('aria-selected') !== 'true') styleTab.click();
                                await waitFor(() => styleTab.getAttribute('aria-selected') === 'true', 'Styles filter');
                                document.querySelector('#new-style').click();
                                await waitFor(() => document.querySelector('#editor-context')?.textContent.includes('New source is parsed'), 'style editor');
                                const editor = document.querySelector('#source-editor');
                                editor.value = source;
                                editor.dispatchEvent(new Event('input', { bubbles: true }));
                                document.querySelector('#stage-source').click();
                                await waitFor(() => !document.querySelector('#review-panel').hidden
                                    && !document.querySelector('#confirm-save').disabled, 'style review');
                                document.querySelector('#confirm-save').click();
                                const status = document.querySelector('#global-status');
                                await waitFor(() => status.dataset.error === 'true'
                                    || (document.querySelector('#review-panel').hidden
                                        && rowNamed()
                                        && document.querySelector('#editor-context')?.textContent.includes(`Editing ${name}`)
                                        && document.querySelector('#source-editor')?.value === source), 'completed save and exact source readback');
                                if (status.dataset.error === 'true') throw new Error(status.textContent);
                                let savedRow = rowNamed();
                                let enabled = savedRow?.querySelector('.list-enabled input');
                                if (!enabled) throw new Error(`saved style has no enable control: ${JSON.stringify(diagnostic())}`);
                                if (!enabled.checked) {
                                    enabled.click();
                                    await waitFor(() => status.dataset.error === 'true'
                                        || (rowNamed()?.querySelector('.list-enabled input')?.checked
                                            && status.textContent.startsWith('Enablement saved:')), 'explicit style enablement');
                                    if (status.dataset.error === 'true') throw new Error(status.textContent);
                                    savedRow = rowNamed();
                                    enabled = savedRow?.querySelector('.list-enabled input');
                                }
                                savedRow?.querySelector('.item-select')?.click();
                                await waitFor(() => document.querySelector('#editor-context')?.textContent.includes(`Editing ${name}`)
                                    && document.querySelector('#source-editor')?.value === source, 'exact saved source readback');
                                done({ saved: true, enabled: !!enabled?.checked, sourceMatches: true, ...diagnostic() });
                            } catch (error) {
                                done({ error: String(error), ...diagnostic() });
                            }
                        })();
                    """, source, name)
                    assert result.get("saved") is True, result
                    assert result.get("enabled") is True and result.get("sourceMatches") is True, result

                # The first style exceeds only the occurrence limit. If it were admitted,
                # it would leave a unique computed marker that the valid boundary case does not set.
                image_declaration = ".budget-probe { background-image: url(\"" + PNG_URL + "\"); }\n"
                over_budget_declarations = ".budget-probe { --over-budget-marker: admitted !important; }\n" + \
                    image_declaration * (MAX_OCCURRENCES + 1)
                exact_budget_declarations = ".budget-probe { color: rgb(0, 128, 0) !important; }\n" + \
                    image_declaration * MAX_OCCURRENCES
                assert over_budget_declarations.count(PNG_URL) == MAX_OCCURRENCES + 1
                assert exact_budget_declarations.count(PNG_URL) == MAX_OCCURRENCES
                assert over_budget_declarations.count(".budget-probe { background-image:") == MAX_OCCURRENCES + 1
                assert exact_budget_declarations.count(".budget-probe { background-image:") == MAX_OCCURRENCES
                assert over_budget_declarations.count("{") == over_budget_declarations.count("}")
                assert exact_budget_declarations.count("{") == exact_budget_declarations.count("}")
                over_budget_source = make_source("Over budget image style", over_budget_declarations)
                exact_budget_source = make_source("Exact budget image style", exact_budget_declarations)

                command("timeouts", {"script": 15000, "pageLoad": 15000})
                command("url", {"url": "about:customization"})
                install_style(over_budget_source, "Over budget image style")
                install_style(exact_budget_source, "Exact budget image style")
                command("url", {"url": origin + "/page"})
                observed = execute_async("""
                    const done = arguments[arguments.length - 1];
                    const deadline = Date.now() + 10000;
                    const poll = () => {
                        const probe = document.querySelector('.budget-probe');
                        if (probe) {
                            const style = getComputedStyle(probe);
                            if (style.color === 'rgb(0, 128, 0)' && style.backgroundImage.includes('data:image/png')) {
                                return done({
                                    color: style.color,
                                    backgroundImagePresent: true,
                                    overBudgetMarker: style.getPropertyValue('--over-budget-marker').trim(),
                                });
                            }
                        }
                        if (Date.now() >= deadline) {
                            let sheetRuleCounts = [];
                            for (const sheet of document.styleSheets) {
                                try { sheetRuleCounts.push(sheet.cssRules.length); }
                                catch { sheetRuleCounts.push(null); }
                            }
                            return done({
                                error: 'exact-boundary style did not apply',
                                color: probe ? getComputedStyle(probe).color : null,
                                backgroundImage: probe ? getComputedStyle(probe).backgroundImage.slice(0, 128) : null,
                                overBudgetMarker: probe ? getComputedStyle(probe).getPropertyValue('--over-budget-marker').trim() : null,
                                sheetRuleCounts,
                                styleElementCount: document.querySelectorAll('style').length,
                            });
                        }
                        setTimeout(poll, 25);
                    };
                    poll();
                """)
                assert "error" not in observed, observed
                assert observed["overBudgetMarker"] == "", observed
                assert FixtureHandler.paths == ["/page"], f"unexpected resource requests: {FixtureHandler.paths}"
                assert len(request("GET", "window/handles")) == 1, "style application opened another tab/window"
                print("PASS: real manager admitted exactly 128 PNG occurrences, omitted the 129-occurrence installation without a phantom charge, preserved the valid style, and made no resource/window requests")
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
    finally:
        server.shutdown()
        server.server_close()


def main():
    parser = argparse.ArgumentParser(description="Run userstyle aggregate image budget browser test")
    parser.add_argument("webdriver", type=Path, help="Path to Ladybird WebDriver executable")
    run_test(str(parser.parse_args().webdriver))


if __name__ == "__main__":
    main()
