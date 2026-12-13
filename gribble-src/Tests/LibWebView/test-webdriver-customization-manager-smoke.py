#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

import argparse
import runpy
import subprocess
import tempfile
import time
from pathlib import Path

helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-delete-session.py")))

SOURCE = """// ==UserScript==
// @name Manager smoke installation
// @namespace webdriver-manager-smoke
// @version 1.0
// @match https://smoke.invalid/*
// @run-at document-start
// @grant none
// ==/UserScript==
void 0;
"""


def run_test(webdriver_binary):
    with tempfile.TemporaryDirectory(prefix="ladybird-customization-manager-smoke-") as directory:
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
                status, payload, text = helpers["request"](port, method, f"/session/{session}/{path}", body)
                assert status == 200, f"WebDriver {method} {path} failed with HTTP {status}: {text}"
                return payload["value"]

            def command(path, body=None):
                return request("POST", path, body or {})

            def execute_async(script, *args):
                return command("execute/async", {
                    "script": script,
                    "args": [*args, 4500],
                })

            command("timeouts", {"script": 5000, "pageLoad": 5000})
            first_handle = request("GET", "window")
            command("url", {"url": "about:customization"})

            deadline = time.monotonic() + 15
            saved = execute_async(
                """
                const [source, timeoutMs, done] = arguments;
                const deadline = Date.now() + timeoutMs;
                const waitFor = (predicate, label) => new Promise((resolve, reject) => {
                    const poll = () => {
                        if (predicate()) return resolve();
                        if (Date.now() >= deadline) return reject(new Error(`Timed out waiting for ${label}`));
                        setTimeout(poll, 20);
                    };
                    poll();
                });
                const rowNamed = name => [...document.querySelectorAll("#customization-list .list-row")]
                    .find(row => row.querySelector(".item-select")?.textContent.includes(name));
                (async () => {
                    try {
                        await waitFor(() => !!document.querySelector("#new-script"), "manager UI");
                        document.querySelector("#new-script").click();
                        await waitFor(() => document.querySelector("#editor-context").textContent.includes("New source is parsed"), "new script editor");
                        const editor = document.querySelector("#source-editor");
                        editor.value = source;
                        editor.dispatchEvent(new Event("input", { bubbles: true }));
                        document.querySelector("#stage-source").click();
                        await waitFor(() => !document.querySelector("#review-panel").hidden
                            && !document.querySelector("#confirm-save").disabled, "reviewed installation");
                        document.querySelector("#confirm-save").click();
                        await waitFor(() => !!rowNamed("Manager smoke installation"), "saved installation row");
                        const enabled = rowNamed("Manager smoke installation").querySelector(".list-enabled input");
                        if (!enabled?.checked) throw new Error("new installation was not enabled");
                        done({ saved: true });
                    } catch (error) { done({ error: String(error) }); }
                })();
                """,
                SOURCE,
            )
            assert saved.get("saved") is True, saved
            assert time.monotonic() < deadline, "initial installation exceeded the 15-second smoke deadline"

            second_handle = command("window/new", {"type": "tab"})["handle"]
            command("window", {"handle": second_handle})
            command("url", {"url": "about:customization"})
            stale_page_ready = execute_async(
                """
                const [timeoutMs, done] = arguments;
                const deadline = Date.now() + timeoutMs;
                const rowNamed = name => [...document.querySelectorAll("#customization-list .list-row")]
                    .find(row => row.querySelector(".item-select")?.textContent.includes(name));
                const poll = () => {
                    const enabled = rowNamed("Manager smoke installation")?.querySelector(".list-enabled input");
                    if (enabled?.checked) return done({ ready: true });
                    if (Date.now() >= deadline) return done({ error: "second manager page did not load the enabled installation" });
                    setTimeout(poll, 20);
                };
                poll();
                """,
            )
            assert stale_page_ready.get("ready") is True, stale_page_ready
            assert time.monotonic() < deadline, "second manager page exceeded the 15-second smoke deadline"

            command("window", {"handle": first_handle})
            first_disable = execute_async(
                """
                const [timeoutMs, done] = arguments;
                const deadline = Date.now() + timeoutMs;
                const rowNamed = name => [...document.querySelectorAll("#customization-list .list-row")]
                    .find(row => row.querySelector(".item-select")?.textContent.includes(name));
                const checkbox = rowNamed("Manager smoke installation")?.querySelector(".list-enabled input");
                if (!checkbox?.checked) return done({ error: "first manager page did not begin enabled" });
                checkbox.click();
                const poll = () => {
                    const current = rowNamed("Manager smoke installation")?.querySelector(".list-enabled input");
                    if (current && current !== checkbox && !current.checked
                        && current.closest(".list-row").querySelector(".execution-status")?.textContent === "Disabled")
                        return done({ disabled: true });
                    if (Date.now() >= deadline) return done({ error: "first manager page did not save disablement", checked: current?.checked, status: document.querySelector("#global-status").textContent, row: current?.closest(".list-row")?.textContent });
                    setTimeout(poll, 20);
                };
                poll();
                """,
            )
            assert first_disable.get("disabled") is True, first_disable
            assert time.monotonic() < deadline, "first-page disable exceeded the 15-second smoke deadline"

            command("window", {"handle": second_handle})
            stale_disable = execute_async(
                """
                const [timeoutMs, done] = arguments;
                const deadline = Date.now() + timeoutMs;
                const rowNamed = name => [...document.querySelectorAll("#customization-list .list-row")]
                    .find(row => row.querySelector(".item-select")?.textContent.includes(name));
                const checkbox = rowNamed("Manager smoke installation")?.querySelector(".list-enabled input");
                if (!checkbox?.checked) return done({ error: "second manager page was not holding the old enabled state" });
                checkbox.click();
                const poll = () => {
                    const current = rowNamed("Manager smoke installation")?.querySelector(".list-enabled input");
                    const status = document.querySelector("#global-status")?.textContent || "";
                    if (current && !current.checked && status.includes("not applied"))
                        return done({ rejected: true });
                    if (Date.now() >= deadline) return done({ error: `stale mutation was not rejected/refreshed: ${status}` });
                    setTimeout(poll, 20);
                };
                poll();
                """,
            )
            assert stale_disable.get("rejected") is True, stale_disable
            assert time.monotonic() < deadline, "stale mutation check exceeded the 15-second smoke deadline"

            command("window", {"handle": first_handle})
            draft = execute_async(
                """
                const [timeoutMs, done] = arguments;
                const deadline = Date.now() + timeoutMs;
                const row = [...document.querySelectorAll("#customization-list .list-row")]
                    .find(candidate => candidate.querySelector(".item-select")?.textContent.includes("Manager smoke installation"));
                const waitFor = (predicate, label) => new Promise((resolve, reject) => {
                    const poll = () => {
                        if (predicate()) return resolve();
                        if (Date.now() >= deadline) return reject(new Error(`Timed out waiting for ${label}`));
                        setTimeout(poll, 20);
                    };
                    poll();
                });
                (async () => {
                    try {
                        row.querySelector(".item-select").click();
                        await waitFor(() => document.querySelector("#editor-context").textContent.includes("Editing Manager smoke installation"), "selected saved item");
                        const editor = document.querySelector("#source-editor");
                        const exactDraft = editor.value + "\\n// smoke draft survives review cancellation\\n";
                        editor.value = exactDraft;
                        editor.dispatchEvent(new Event("input", { bubbles: true }));
                        for (let iteration = 0; iteration < 2; ++iteration) {
                            document.querySelector("#stage-source").click();
                            await waitFor(() => !document.querySelector("#review-panel").hidden, `review attempt ${iteration + 1}`);
                            document.querySelector("#cancel-review").click();
                            await waitFor(() => document.querySelector("#review-panel").hidden, `cancel attempt ${iteration + 1}`);
                            if (editor.value !== exactDraft)
                                throw new Error(`review attempt ${iteration + 1} changed the source draft`);
                        }
                        done({ cancelledTwice: true, source: editor.value });
                    } catch (error) { done({ error: String(error) }); }
                })();
                """,
            )
            assert draft.get("cancelledTwice") is True, draft
            assert time.monotonic() < deadline, "stage/cancel/restage exceeded the 15-second smoke deadline"
            assert draft.get("source", "").endswith("// smoke draft survives review cancellation\n"), draft
            print("PASS: customization manager smoke install, stale enablement rejection, and draft-preserving review cancellation")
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


def main():
    parser = argparse.ArgumentParser(description="Run a bounded customization manager UI smoke test")
    parser.add_argument("webdriver", type=Path, help="Path to the Ladybird WebDriver executable")
    args = parser.parse_args()
    run_test(str(args.webdriver))


if __name__ == "__main__":
    main()
