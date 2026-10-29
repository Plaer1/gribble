#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

import argparse
import runpy
import sqlite3
import subprocess
import tempfile
from pathlib import Path

helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-delete-session.py")))


SOURCE = """// ==UserScript==
// @name <img src=x onerror=globalThis.injected=true>
// @namespace webdriver-fixture
// @version 1.0
// @grant none
// ==/UserScript==
globalThis.customizationSourceMustNotRun = true;
"""


def start(webdriver_binary, profile):
    port = helpers["unused_port"]()
    process = subprocess.Popen([webdriver_binary, "--headless", "-l", "127.0.0.1", "-p", str(port), "--profile-path", str(profile)])
    helpers["wait_for_port"](port)
    session = helpers["create_session"](port)
    return process, port, session


def run_test(webdriver_binary):
    with tempfile.TemporaryDirectory(prefix="ladybird-customization-manager-") as directory:
        profile = Path(directory)
        for pass_number in range(2):
            process, port, session = start(webdriver_binary, profile)
            try:
                def command(path, body):
                    status, payload, raw = helpers["request"](port, "POST", f"/session/{session}/{path}", body)
                    assert status == 200, f"WebDriver {path} failed with HTTP {status}: {raw}"
                    return payload["value"]

                command("url", {"url": "about:customization"})
                command("timeouts", {"script": 15000})
                result = command("execute/async", {
                    "script": """
                    const fixture = arguments[0];
                    const done = arguments[arguments.length - 1];
                    const nativeList = () => new Promise((resolve, reject) => {
                        const requestId = `diagnostic-${Date.now()}`;
                        const timeout = setTimeout(() => reject(new Error("native list timeout")), 4000);
                        const listener = event => {
                            if (event.detail.name !== "customizationsListed" || event.detail.data?.requestId !== requestId) return;
                            clearTimeout(timeout);
                            document.removeEventListener("WebUIMessage", listener);
                            resolve(event.detail.data);
                        };
                        document.addEventListener("WebUIMessage", listener);
                        ladybird.sendMessage("listCustomizations", {requestId, offset: 0, limit: 10});
                    });
                    const waitFor = (predicate, label) => new Promise((resolve, reject) => {
                        const deadline = Date.now() + 12000;
                        const poll = () => {
                            if (predicate()) return resolve();
                            if (Date.now() >= deadline) return reject(new Error(`Timed out waiting for ${label}`));
                            setTimeout(poll, 25);
                        };
                        poll();
                    });
                    (async () => {
                        try {
                            const list = document.querySelector("#customization-list");
                            const sourceEditor = document.querySelector("#source-editor");
                            const matchingRow = () => [...list.querySelectorAll(".list-row")]
                                .find(row => row.querySelector(".item-select")?.textContent.includes("<img src=x onerror=globalThis.injected=true>"));
                            if (fixture.passNumber === 0) {
                                await waitFor(() => !!document.querySelector("#new-script"), "customization editor");
                                document.querySelector("#new-script").click();
                                sourceEditor.value = fixture.source;
                                sourceEditor.dispatchEvent(new Event("input", {bubbles: true}));
                                document.querySelector("#stage-source").click();
                                await waitFor(() => !document.querySelector("#review-panel").hidden, "metadata review");
                                if (!document.querySelector("#review-panel").textContent.includes("Candidate revision"))
                                    throw new Error("review was not shown after staging");
                                if (document.querySelector("#grant-options input"))
                                    throw new Error("unexpected grant acknowledgement for @grant none");
                                document.querySelector("#confirm-save").click();
                                await waitFor(() => !!matchingRow() && sourceEditor.value === fixture.source, "saved item and editor reload");
                                matchingRow().querySelector(".item-select").click();
                                await waitFor(() => document.querySelector("#editor-context").textContent.includes("Editing "), "saved source selection");
                                const safe = !document.querySelector("img") && globalThis.injected !== true && globalThis.customizationSourceMustNotRun !== true;
                                if (!safe || sourceEditor.value !== fixture.source || !list.textContent.includes("<img src=x onerror=globalThis.injected=true>"))
                                    throw new Error("source rendering or execution boundary failed");
                                done({saved: true});
                            } else {
                                try {
                                    await waitFor(() => !!matchingRow(), "persisted customization row");
                                } catch (error) {
                                    const native = await nativeList().catch(nativeError => ({error: String(nativeError)}));
                                    throw new Error(JSON.stringify({
                                        waitError: String(error),
                                        url: location.href,
                                        status: document.querySelector("#global-status")?.textContent,
                                        list: list.textContent,
                                        native,
                                    }));
                                }
                                matchingRow().querySelector(".item-select").click();
                                await waitFor(() => document.querySelector("#editor-context").textContent.includes("Editing "), "persisted source selection");
                                if (sourceEditor.value !== fixture.source || globalThis.customizationSourceMustNotRun === true || document.querySelector("img"))
                                    throw new Error("restart, rendering, or execution check failed");
                                done({persisted: true});
                            }
                        } catch (error) { done({error: String(error)}); }
                    })();
                    """,
                    "args": [{"passNumber": pass_number, "source": SOURCE}],
                })
                if "error" in result:
                    print(f"WebDriver diagnostic pass {pass_number}: {result['error']}")
                    for database_path in profile.rglob("*"):
                        if not database_path.is_file() or database_path.suffix not in (".sqlite", ".db"):
                            continue
                        try:
                            connection = sqlite3.connect(database_path)
                            tables = {row[0] for row in connection.execute("SELECT name FROM sqlite_master WHERE type='table'")}
                            if "CustomizationInstallations" in tables:
                                rows = connection.execute("SELECT id, active_revision FROM CustomizationInstallations ORDER BY id").fetchall()
                                revisions = connection.execute("SELECT id, revision, name, staged FROM CustomizationRevisions ORDER BY id, revision").fetchall()
                                print(f"Profile database {database_path}: installations={rows!r}, revisions={revisions!r}")
                            connection.close()
                        except sqlite3.Error as database_error:
                            print(f"Could not inspect {database_path}: {database_error}")
                assert "error" not in result, result
                assert result.get("saved" if pass_number == 0 else "persisted") is True, result
            finally:
                try:
                    helpers["request"](port, "DELETE", f"/session/{session}", {})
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
    args = parser.parse_args()
    run_test(args.webdriver_binary)


if __name__ == "__main__":
    main()
