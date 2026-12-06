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


def run_test(webdriver_binary):
    with tempfile.TemporaryDirectory(prefix="ladybird-customization-match-preview-") as directory:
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
                status, payload, text = helpers["request"](port, method, f"/session/{session}/{path}", body)
                assert status == 200, f"WebDriver {method} {path} failed with HTTP {status}: {text}"
                return payload["value"]

            def command(path, body=None):
                return request("POST", path, body or {})

            command("timeouts", {"script": 21000, "pageLoad": 10000})
            command("url", {"url": "about:customization"})
            origin = "https://example.com"
            source = f"""// ==UserScript==
// @name Match preview fixture
// @namespace webdriver-match-preview
// @version 1.0
// @match {origin}/*
// @exclude {origin}/private/*
// @noframes
// @grant none
// ==/UserScript==
globalThis.matchPreviewSourceMustNotRun = true;
"""
            resource_preview_source = """// ==UserScript==
// @name Resource disclosure preview
// @namespace webdriver-match-preview
// @version 1.0
// @resource logo https://review-user:review-pass@preview.invalid/images/logo.svg
// @grant none
// ==/UserScript==
"""
            style_source = f"""/* ==UserStyle==
@name UserCSS section preview fixture
@namespace webdriver-match-preview
@version 1.0
==/UserStyle== */
body {{ --global-range: yes; }}
@-moz-document domain(example.com) {{ .domain {{ color: red; }} }}
@-moz-document url-prefix(https://sub.example.com/docs/) {{ .docs {{ color: green; }} }}
"""
            result = command("execute/async", {
                "script": """
                    const [source, origin, styleSource, resourcePreviewSource] = arguments;
                    const done = arguments[arguments.length - 1];
                    const deadline = Date.now() + 18000;
                    const waitFor = (predicate, label) => new Promise((resolve, reject) => {
                        const poll = () => {
                            if (predicate()) return resolve();
                            if (Date.now() >= deadline) return reject(new Error(`Timed out waiting for ${label}`));
                            setTimeout(poll, 20);
                        };
                        poll();
                    });
                    const row = () => [...document.querySelectorAll("#customization-list .list-row")]
                        .find(candidate => candidate.querySelector(".item-select")?.textContent.includes("Match preview fixture"));
                    const previewResult = document.querySelector("#match-preview-result");
                    let lastPreviewResponse = null;
                    document.addEventListener("WebUIMessage", event => {
                        if (event.detail?.name === "customizationMatchPreview" || event.detail?.name === "customizationUserStyleSectionPreview")
                            lastPreviewResponse = event.detail.data;
                    }, true);
                    const waitForResult = async (text, error = false) => {
                        try {
                            await waitFor(() => previewResult.textContent.includes(text)
                                && (previewResult.dataset.error === "true") === error, `preview result ${text}`);
                        } catch (cause) {
                            throw new Error(`${cause}; result=${previewResult.textContent}; error=${previewResult.dataset.error}; response=${JSON.stringify(lastPreviewResponse)}`);
                        }
                    };
                    (async () => {
                        try {
                            await waitFor(() => !!document.querySelector("#new-script"), "customization UI");
                            document.querySelector("#new-script").click();
                            await waitFor(() => document.querySelector("#editor-context").textContent.includes("New source"), "new script editor");
                            const editor = document.querySelector("#source-editor");
                            editor.value = resourcePreviewSource;
                            editor.dispatchEvent(new Event("input", {bubbles: true}));
                            document.querySelector("#preview-source").click();
                            await waitFor(() => document.querySelector("#preview-summary").textContent.includes("Resource disclosure preview"), "resource metadata preview");
                            const resourceDetails = document.querySelector("#preview-details").textContent;
                            if (!resourceDetails.includes("Resource (@resource) logo")
                                || !resourceDetails.includes("line 5")
                                || !resourceDetails.includes("https://preview.invalid/images/logo.svg")
                                || resourceDetails.includes("review-user") || resourceDetails.includes("review-pass"))
                                throw new Error("resource review disclosure omitted its name/line/URL or exposed credentials");
                            document.querySelector("#new-script").click();
                            await waitFor(() => editor.value.includes("@name        New userscript"), "fresh source editor after resource preview");
                            editor.value = source;
                            editor.dispatchEvent(new Event("input", {bubbles: true}));
                            document.querySelector("#stage-source").click();
                            await waitFor(() => !document.querySelector("#review-panel").hidden, "metadata review");
                            document.querySelector("#confirm-save").click();
                            await waitFor(() => !!row(), "saved script row");
                            row().querySelector(".item-select").click();
                            await waitFor(() => !document.querySelector("#match-preview").hidden, "selected saved-script preview");

                            const advisory = document.querySelector("#match-preview").textContent;
                            if (!advisory.includes("does not predict execution") || !advisory.includes("authenticated destination"))
                                throw new Error("advisory limitations are not shown");
                            const url = document.querySelector("#match-preview-url");
                            const frame = document.querySelector("#match-preview-frame");
                            const button = document.querySelector("#run-match-preview");
                            url.value = `${origin}/ordinary/page`;
                            frame.value = "top";
                            button.click();
                            await waitForResult("metadata matches");
                            url.value = `${origin}/private/page`;
                            button.click();
                            await waitForResult("does not match");
                            url.value = `${origin}/ordinary/page`;
                            frame.value = "subframe";
                            button.click();
                            await waitForResult("does not match");
                            url.value = "http://[invalid";
                            button.click();
                            await waitForResult("valid absolute URL", true);
                            url.value = "https://example.com/" + "a".repeat(8200);
                            button.click();
                            await waitForResult("up to 8192 bytes", true);

                            // Capture the real browser response, change editor context, then
                            // deliver the same response late to exercise the UI generation guard.
                            url.value = `${origin}/ordinary/page`;
                            let held = null;
                            const capture = event => {
                                if (event.detail?.name !== "customizationMatchPreview") return;
                                held = event.detail;
                                event.stopImmediatePropagation();
                                document.removeEventListener("WebUIMessage", capture, true);
                            };
                            document.addEventListener("WebUIMessage", capture, true);
                            button.click();
                            await waitFor(() => held !== null, "actual preview reply capture");
                            document.querySelector("#new-style").click();
                            await waitFor(() => document.querySelector("#match-preview").hidden, "selection invalidation");
                            document.dispatchEvent(new CustomEvent("WebUIMessage", {detail: held}));
                            await new Promise(resolve => setTimeout(resolve, 100));
                            if (!document.querySelector("#match-preview").hidden
                                || previewResult.textContent.includes("metadata matches this URL"))
                                throw new Error("late response overwrote the newer editor context");
                            if (globalThis.matchPreviewSourceMustNotRun === true)
                                throw new Error("match preview executed the saved source");

                            // The same advisory UI previews saved UserCSS section selection by URL.
                            await waitFor(() => document.querySelector("#editor-context").textContent.includes("New source"), "new style editor after stale script preview");
                            const styleEditor = document.querySelector("#source-editor");
                            styleEditor.value = styleSource;
                            styleEditor.dispatchEvent(new Event("input", {bubbles: true}));
                            document.querySelector("#stage-source").click();
                            await waitFor(() => !document.querySelector("#review-panel").hidden, "UserCSS metadata review");
                            document.querySelector("#confirm-save").click();
                            // The manager's list filter remains on Scripts when a new style is
                            // created. Select Styles explicitly before looking for the promoted row.
                            document.querySelector("#tab-style").click();
                            await waitFor(() => document.querySelector("#tab-style").getAttribute("aria-selected") === "true"
                                && [...document.querySelectorAll("#customization-list .list-row")]
                                    .some(candidate => candidate.querySelector(".item-select")?.textContent.includes("UserCSS section preview fixture")), "saved UserCSS row");
                            const styleRow = [...document.querySelectorAll("#customization-list .list-row")]
                                .find(candidate => candidate.querySelector(".item-select")?.textContent.includes("UserCSS section preview fixture"));
                            styleRow.querySelector(".item-select").click();
                            await waitFor(() => !document.querySelector("#match-preview").hidden
                                && document.querySelector("#match-preview-heading").textContent.includes("UserCSS"), "selected style section preview");
                            if (!document.querySelector("#match-preview-frame-controls").hidden
                                || !document.querySelector("#match-preview-advisory").textContent.includes("does not validate CSS resources"))
                                throw new Error("style preview does not disclose its advisory scope");
                            const styleUrl = document.querySelector("#match-preview-url");
                            const styleButton = document.querySelector("#run-match-preview");
                            styleUrl.value = "https://sub.example.com/docs/page";
                            styleButton.click();
                            await waitForResult("3 of 3 CSS ranges");
                            const sectionDetails = document.querySelector("#match-preview-sections");
                            if (sectionDetails.hidden || sectionDetails.children.length !== 3
                                || !sectionDetails.textContent.includes("global · selected")
                                || !sectionDetails.textContent.includes("domain · selected")
                                || !sectionDetails.textContent.includes("url-prefix · selected")
                                || sectionDetails.textContent.includes(".domain") || sectionDetails.textContent.includes("color: red"))
                                throw new Error("UserCSS preview did not show bounded text-only section explanations");
                            styleUrl.value = "https://other.test/docs/page";
                            styleButton.click();
                            await waitForResult("1 of 3 CSS ranges");
                            styleUrl.value = "http://[invalid";
                            styleButton.click();
                            await waitForResult("valid absolute URL", true);
                            styleUrl.value = "https://example.com/" + "a".repeat(8200);
                            styleButton.click();
                            await waitForResult("up to 8192 bytes", true);

                            styleUrl.value = "https://sub.example.com/docs/page";
                            let heldStyle = null;
                            const captureStyle = event => {
                                if (event.detail?.name !== "customizationUserStyleSectionPreview") return;
                                heldStyle = event.detail;
                                event.stopImmediatePropagation();
                                document.removeEventListener("WebUIMessage", captureStyle, true);
                            };
                            document.addEventListener("WebUIMessage", captureStyle, true);
                            styleButton.click();
                            await waitFor(() => heldStyle !== null, "actual style preview reply capture");
                            document.querySelector("#new-script").click();
                            await waitFor(() => document.querySelector("#match-preview").hidden, "style selection invalidation");
                            document.dispatchEvent(new CustomEvent("WebUIMessage", {detail: heldStyle}));
                            await new Promise(resolve => setTimeout(resolve, 100));
                            if (!document.querySelector("#match-preview").hidden)
                                throw new Error("late UserCSS section response overwrote the newer editor context");
                            done({passed: true});
                        } catch (error) { done({error: String(error)}); }
                    })();
                """,
                "args": [source, origin, style_source, resource_preview_source],
            })
            assert result.get("passed") is True, result
            print("PASS: revision-bound userscript and UserCSS advisory previews, invalid input and stale response")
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
    parser = argparse.ArgumentParser(description="Run focused userscript and UserCSS advisory match-preview tests")
    parser.add_argument("webdriver", type=Path, help="Path to the Ladybird WebDriver executable")
    args = parser.parse_args()
    run_test(str(args.webdriver))


if __name__ == "__main__":
    main()
