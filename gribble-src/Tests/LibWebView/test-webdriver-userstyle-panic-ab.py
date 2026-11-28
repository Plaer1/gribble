#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

"""Run identical temporary-profile navigation/menu flows with and without installed UserCSS.

This is a diagnostic fixture for the intermittent LibWeb Rust style-reaction assertion. It does
not establish causation from one pass: run both arms repeatedly and compare panic/backtrace output.
"""

import argparse
import json
import os
import runpy
import subprocess
import tempfile
import threading
import time
from pathlib import Path


HERE = Path(__file__).resolve().parent
GM_FIXTURE = runpy.run_path(str(HERE / "test-webdriver-customization-gm.py"))
HELPERS = GM_FIXTURE["helpers"]
WAIT_HELPER = GM_FIXTURE["WAIT_HELPER"]
FIXTURE_SERVER = GM_FIXTURE["FixtureServer"]
INSTALL_SCRIPT = GM_FIXTURE["INSTALL_SCRIPT"]
USERSTYLE = GM_FIXTURE["USERSTYLE"]

SCRIPT = lambda port: f"""// ==UserScript==
// @name panic A-B menu fixture
// @namespace ladybird-test
// @version 1.0.0
// @match http://127.0.0.1:{port}/*
// @grant GM_registerMenuCommand
// ==/UserScript==
GM_registerMenuCommand("Panic A-B command", () => {{
    document.documentElement.dataset.menuRan = "yes";
}});
"""


def run_arm(webdriver_binary, server, port, install_style):
    with tempfile.TemporaryDirectory(prefix=f"ladybird-panic-ab-{'css' if install_style else 'no-css'}-") as directory:
        profile = Path(directory)
        arm_started_unix_ns = time.time_ns()
        downloads = profile / "downloads"
        downloads.mkdir()
        webdriver_port = HELPERS["unused_port"]()
        process = subprocess.Popen(
            [webdriver_binary, "--headless", "-l", "127.0.0.1", "-p", str(webdriver_port), "--profile-path", str(profile)],
            env={**os.environ, "XDG_DOWNLOAD_DIR": str(downloads)},
        )
        session = None
        navigation_phase = "session setup"
        try:
            HELPERS["wait_for_port"](webdriver_port)
            session = HELPERS["create_session"](webdriver_port)

            def command(method, path, body=None):
                status, payload, response = HELPERS["request"](webdriver_port, method, f"/session/{session}/{path}", body)
                if status != 200:
                    raise AssertionError(f"{method} {path}: HTTP {status}: {response}")
                value = payload.get("value")
                if isinstance(value, dict) and value.get("error"):
                    raise AssertionError(f"{path}: {value}")
                return value

            def execute(script, *args):
                return command("POST", "execute/sync", {"script": script, "args": list(args)})

            def execute_async(script, *args):
                result = command("POST", "execute/async", {"script": script, "args": list(args)})
                if isinstance(result, dict) and result.get("error"):
                    raise AssertionError(f"execute/async failed: {result}")
                return result

            def navigate(url, phase):
                nonlocal navigation_phase
                navigation_phase = phase
                try:
                    command("POST", "url", {"url": url})
                except Exception as error:
                    raise AssertionError(
                        f"navigation phase={phase!r}, webdriver_pid={process.pid}, "
                        f"arm_started_unix_ns={arm_started_unix_ns}, url={url!r}: {error}"
                    ) from error

            def wait_for(script, label, timeout=15):
                deadline = time.monotonic() + timeout
                last = None
                while time.monotonic() < deadline:
                    last = execute(script)
                    if last:
                        return last
                    time.sleep(0.05)
                raise AssertionError(f"Timed out waiting for {label}; last value={last!r}")

            command("POST", "timeouts", {"script": 30000, "pageLoad": 30000})
            manager_handle = command("GET", "window")
            navigate("about:customization", "open manager")
            execute_async(INSTALL_SCRIPT, "script", SCRIPT(port), "panic A-B menu fixture")
            if install_style:
                execute_async(WAIT_HELPER + """
                const [source] = arguments;
                const done = arguments[arguments.length - 1];
                (async () => {
                    try {
                        document.querySelector("#tab-style").click();
                        document.querySelector("#new-style").click();
                        const editor = document.querySelector("#source-editor");
                        editor.value = source;
                        editor.dispatchEvent(new Event("input", { bubbles: true }));
                        document.querySelector("#stage-source").click();
                        await waitFor(() => !document.querySelector("#review-panel").hidden && !document.querySelector("#confirm-save").disabled, "style review");
                        document.querySelector("#confirm-save").click();
                        await waitFor(() => document.querySelector("#review-panel").hidden
                            && document.querySelector("#editor-context").textContent.includes("revision 1")
                            && document.querySelector("#source-editor").value === source, "promoted style reloaded");
                        done({ ok: true });
                    } catch (error) { done({ error: String(error), status: document.querySelector("#global-status")?.textContent }); }
                })();
                """, USERSTYLE)

            navigate(f"http://127.0.0.1:{port}/page-a", "navigate page A")
            first_page_color = wait_for(
                "return getComputedStyle(document.querySelector('#styled')).color",
                "first page style sample",
            )
            second_handle = command("POST", "window/new", {"type": "tab"})["handle"]
            command("POST", "window", {"handle": second_handle})
            navigate(f"http://127.0.0.1:{port}/page-b", "navigate page B")
            second_page_color = wait_for(
                "return getComputedStyle(document.querySelector('#styled')).color",
                "second page style sample",
            )
            navigate("about:customization", "return to manager")

            interaction = execute_async(WAIT_HELPER + """
            const done = arguments[arguments.length - 1];
            (async () => {
                try {
                    document.querySelector("#tab-menu").click();
                    const button = await waitFor(() => [...document.querySelectorAll("#menu-list .menu-row")]
                        .find(row => row.textContent.includes("panic A-B menu fixture") && row.textContent.includes("/page-a"))?.querySelector(".menu-command"), "registered menu command for page A");
                    button.click();
                    await waitFor(() => document.querySelector("#global-status").textContent.includes("Ran"), "menu command dispatch");
                    done({ ok: true });
                } catch (error) { done({ error: String(error) }); }
            })();
            """)
            if isinstance(interaction, dict) and interaction.get("error"):
                raise AssertionError(interaction["error"])

            command("POST", "window", {"handle": manager_handle})
            menu_ran = wait_for(
                "return document.documentElement.dataset.menuRan === 'yes'",
                "page A menu callback",
            )
            return {
                "installed_usercss": install_style,
                "webdriver_pid": process.pid,
                "arm_started_unix_ns": arm_started_unix_ns,
                "page_a_color": first_page_color,
                "page_b_color": second_page_color,
                "menu_visible_after_interaction": bool(menu_ran),
                "result": "completed",
            }
        finally:
            if session is not None:
                try:
                    HELPERS["request"](webdriver_port, "DELETE", f"/session/{session}", {})
                except Exception:
                    pass
            process.terminate()
            try:
                process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("webdriver_binary")
    parser.add_argument("--repeats", type=int, default=3)
    args = parser.parse_args()
    if args.repeats < 1 or args.repeats > 10:
        parser.error("--repeats must be between 1 and 10")
    os.environ.setdefault("RUST_BACKTRACE", "1")

    server = FIXTURE_SERVER()
    thread = threading.Thread(target=server.serve_forever, daemon=True)
    thread.start()
    port = server.server_address[1]
    failures = []
    try:
        for iteration in range(args.repeats):
            for install_style in (False, True):
                try:
                    result = run_arm(args.webdriver_binary, server, port, install_style)
                    print(json.dumps({"iteration": iteration + 1, **result}, sort_keys=True), flush=True)
                except Exception as error:
                    failure = {"iteration": iteration + 1, "installed_usercss": install_style, "result": "failed", "error": str(error)}
                    failures.append(failure)
                    print(json.dumps(failure, sort_keys=True), flush=True)
    finally:
        server.shutdown()
        server.server_close()
        thread.join(timeout=5)
    if failures:
        raise SystemExit(f"{len(failures)} of {args.repeats * 2} A/B arms failed")


if __name__ == "__main__":
    main()
