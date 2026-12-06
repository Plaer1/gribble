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

from pathlib import Path

helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-delete-session.py")))


def run_test(webdriver_binary):
    class Handler(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            if self.path == "/frame":
                body = b"<!doctype html><meta charset=utf-8><title>Storage frame</title><p>Frame</p>"
            else:
                body = b"""<!doctype html>
                    <meta charset=utf-8>
                    <title>Session storage clear fixture</title>
                    <iframe id=child src=/frame></iframe>
                    <p>Storage clear fixture</p>
                """
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, format, *args):
            pass

    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    base_url = f"http://127.0.0.1:{server.server_port}/"

    with tempfile.TemporaryDirectory(prefix="ladybird-clear-session-storage-") as directory:
        port = helpers["unused_port"]()
        process = subprocess.Popen(
            [webdriver_binary, "--headless", "-l", "127.0.0.1", "-p", str(port), "--profile-path", directory]
        )
        session = None
        try:
            helpers["wait_for_port"](port)
            session = helpers["create_session"](port)

            def command(path, body=None):
                status, payload, raw = helpers["request"](port, "POST", f"/session/{session}/{path}", body)
                assert status == 200, f"WebDriver {path} failed with HTTP {status}: {raw}"
                return payload["value"]

            def get_window():
                status, payload, raw = helpers["request"](port, "GET", f"/session/{session}/window")
                assert status == 200, f"Could not read current WebDriver window: {raw}"
                return payload["value"]

            def create_tab():
                return command("window/new", {"type": "tab"})["handle"]

            def switch_to(handle):
                command("window", {"handle": handle})

            def execute(script, *args):
                return command("execute/sync", {"script": script, "args": list(args)})

            def wait_for_page():
                return command(
                    "execute/async",
                    {
                        "script": """
                        const done = arguments[0];
                        const deadline = Date.now() + 10000;
                        function check() {
                            const frame = document.querySelector('#child');
                            if (document.readyState === 'complete' && frame?.contentDocument?.readyState === 'complete') return done(true);
                            if (Date.now() >= deadline) return done(false);
                            setTimeout(check, 25);
                        }
                        check();
                        """,
                        "args": [],
                    },
                )

            command("timeouts", {"script": 15000})
            first_tab = get_window()
            second_tab = create_tab()

            for handle, label in ((first_tab, "tab-a"), (second_tab, "tab-b")):
                switch_to(handle)
                command("url", {"url": base_url})
                assert wait_for_page(), f"Page or same-origin child frame did not load for {label}"
                initialized = execute(
                    """
                    const frame = document.querySelector('#child');
                    window.clearSessionNoReload = arguments[0];
                    frame.contentWindow.clearSessionChildNoReload = arguments[0] + '-child';
                    localStorage.setItem('clear-session-shared-local', 'shared-value');
                    sessionStorage.setItem('clear-session-top', arguments[0]);
                    frame.contentWindow.sessionStorage.setItem('clear-session-child', arguments[0] + '-child');
                    document.cookie = 'clear-session-cookie=present; path=/; SameSite=Lax';
                    return {top: sessionStorage.getItem('clear-session-top'), child: frame.contentWindow.sessionStorage.getItem('clear-session-child')};
                    """,
                    label,
                )
                assert initialized == {"top": label, "child": f"{label}-child"}, initialized

            switch_to(first_tab)
            first_before = execute("return [sessionStorage.getItem('clear-session-top'), localStorage.getItem('clear-session-shared-local')];")
            assert first_before == ["tab-a", "shared-value"], first_before
            switch_to(second_tab)
            second_before = execute(
                "return [sessionStorage.getItem('clear-session-top'), localStorage.getItem('clear-session-shared-local'), document.cookie];"
            )
            assert second_before == ["tab-b", "shared-value", "clear-session-cookie=present"], second_before

            settings_tab = create_tab()
            switch_to(settings_tab)
            command("url", {"url": "about:settings#clearBrowsingData"})
            ready = command(
                "execute/async",
                {
                    "script": """
                    const done = arguments[0];
                    const deadline = Date.now() + 10000;
                    function check() {
                        const dialog = document.querySelector('#browsing-data-settings-dialog');
                        if (dialog?.open && document.querySelector('#clear-browsing-data-remove-data') && document.querySelector('#clear-browsing-data-site-data')) return done(true);
                        if (Date.now() >= deadline) return done(false);
                        setTimeout(check, 25);
                    }
                    check();
                    """,
                    "args": [],
                },
            )
            assert ready, "Clear browsing data controls did not load"
            result = command(
                "execute/async",
                {
                    "script": """
                    const done = arguments[0];
                    const dialog = document.querySelector('#browsing-data-settings-dialog');
                    const button = document.querySelector('#clear-browsing-data-remove-data');
                    const status = document.querySelector('#clear-browsing-data-status');
                    for (const id of ['clear-browsing-data-cached-files', 'clear-browsing-data-history', 'clear-browsing-data-download-history'])
                        document.querySelector(`#${id}`).checked = false;
                    document.querySelector('#clear-browsing-data-site-data').checked = true;
                    let settled = false;
                    let pendingWasVisible = false;
                    let toggleStayedDisabled = false;
                    const finish = result => {
                        if (settled) return;
                        settled = true;
                        document.removeEventListener('WebUIMessage', receive);
                        done(result);
                    };
                    const receive = event => {
                        if (event.detail.name === 'clearedBrowsingData')
                            finish({ok: true, pendingWasVisible, toggleStayedDisabled, dialogClosed: !dialog.open});
                        else if (event.detail.name === 'clearBrowsingDataFailed')
                            finish({ok: false, message: status.textContent});
                    };
                    document.addEventListener('WebUIMessage', receive);
                    button.click();
                    pendingWasVisible = dialog.open && button.disabled && status.textContent.includes('Removing');
                    const cachedFiles = document.querySelector('#clear-browsing-data-cached-files');
                    cachedFiles.checked = true;
                    cachedFiles.dispatchEvent(new Event('change', {bubbles: true}));
                    toggleStayedDisabled = button.disabled;
                    """,
                    "args": [],
                },
            )
            assert result.get("ok") is True, result
            assert result.get("pendingWasVisible") is True, result
            assert result.get("toggleStayedDisabled") is True, result
            assert result.get("dialogClosed") is True, result

            for handle, label in ((first_tab, "tab-a"), (second_tab, "tab-b")):
                switch_to(handle)
                cleared_without_reload = command(
                    "execute/async",
                    {
                        "script": """
                        const [label, done] = arguments;
                        const deadline = Date.now() + 10000;
                        function check() {
                            const frame = document.querySelector('#child');
                            const state = {
                                top: sessionStorage.getItem('clear-session-top'),
                                child: frame.contentWindow.sessionStorage.getItem('clear-session-child'),
                                local: localStorage.getItem('clear-session-shared-local'),
                                cookie: document.cookie,
                                topWindow: window.clearSessionNoReload,
                                childWindow: frame.contentWindow.clearSessionChildNoReload,
                            };
                            if (state.top === null && state.child === null && state.local === null && state.cookie === ''
                                && state.topWindow === label && state.childWindow === label + '-child') return done({cleared: true, state});
                            if (Date.now() >= deadline) return done({cleared: false, state, label});
                            setTimeout(check, 25);
                        }
                        check();
                        """,
                        "args": [label],
                    },
                )
                assert cleared_without_reload["cleared"], cleared_without_reload

            print("PASS: settings site-data clear updates live top-level and child sessionStorage, shared localStorage, and cookies")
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


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("webdriver_binary")
    run_test(parser.parse_args().webdriver_binary)
