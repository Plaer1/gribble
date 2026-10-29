#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

import argparse
import json
import runpy
import subprocess
import tempfile
from pathlib import Path

helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-delete-session.py")))


def run_test(webdriver_binary):
    with tempfile.TemporaryDirectory(prefix="ladybird-dashboard-") as directory:
        config = Path(directory) / "config"
        config.mkdir()
        (config / "Bookmarks.json").write_text(
            json.dumps(
                {
                    "version": 1,
                    "items": [
                        {"id": "fixture-safe", "type": "bookmark", "title": "Dashboard fixture site", "url": "https://example.test/"},
                        {"id": "fixture-unsafe", "type": "bookmark", "title": "Unsafe fixture site", "url": "javascript:alert(1)"},
                    ],
                }
            )
        )
        port = helpers["unused_port"]()
        process = subprocess.Popen(
            [webdriver_binary, "--headless", "-l", "127.0.0.1", "-p", str(port), "--profile-path", directory]
        )
        session = None
        try:
            helpers["wait_for_port"](port)
            session = helpers["create_session"](port)

            def command(path, body):
                status, payload, raw = helpers["request"](port, "POST", f"/session/{session}/{path}", body)
                assert status == 200, f"WebDriver {path} failed with HTTP {status}: {raw}"
                return payload["value"]

            def script(source, *args):
                return command("execute/sync", {"script": source, "args": list(args)})

            def wait_for(source, *args):
                return command(
                    "execute/async",
                    {
                        "script": """
                        const [predicate, values, done] = arguments;
                        const started = Date.now();
                        const poll = () => {
                            let result;
                            try { result = (new Function(...values.map((_, i) => `arg${i}`), `return (${predicate})`))(...values); }
                            catch (error) { return done({error: String(error)}); }
                            if (result) return done({result});
                            if (Date.now() - started > 15000) return done({timeout: true, href: location.href, title: document.title});
                            setTimeout(poll, 50);
                        };
                        poll();
                        """,
                        "args": [source, list(args)],
                    },
                )

            command("timeouts", {"script": 20000})
            command("url", {"url": "about:newtab"})
            ready = wait_for("document.querySelector('#favorites-strip') && document.querySelector('#widget-grid textarea[aria-label=\"Dashboard notes\"]')")
            assert ready.get("result"), f"New Tab dashboard did not become ready: {ready}"

            initial = script("""
                return {
                    title: document.querySelector('h1')?.textContent.trim(),
                    favoriteSummary: document.querySelector('#favorites-summary')?.textContent,
                    favorites: [...document.querySelectorAll('#favorites-strip a')].map(link => ({
                        title: link.querySelector('span:not(.favorite-icon)')?.textContent,
                        href: link.href,
                    })),
                    visibleWidgets: [...document.querySelectorAll('#widget-grid [data-widget]')].map(node => node.dataset.widget),
                    notes: document.querySelector('#widget-grid textarea[aria-label="Dashboard notes"]')?.value,
                };
            """)
            assert initial["title"] == "New tab", initial
            assert "1 saved sites" in initial["favoriteSummary"], initial
            assert initial["favorites"] == [{"title": "Dashboard fixture site", "href": "https://example.test/"}], initial
            assert {"resources", "clock", "notes", "blocking", "stacks"}.issubset(initial["visibleWidgets"]), initial
            assert initial["notes"] == "", initial

            script("""
                const notes = document.querySelector('#widget-grid textarea[aria-label="Dashboard notes"]');
                notes.value = 'Dashboard persistence fixture';
                notes.dispatchEvent(new Event('input', {bubbles: true}));
                const stacks = [...document.querySelectorAll('#widget-visibility label')]
                    .find(label => label.textContent.includes('Open stacks'))?.querySelector('input');
                stacks.checked = false;
                stacks.dispatchEvent(new Event('change', {bubbles: true}));
            """)
            saved = wait_for("document.querySelector('#dashboard-status')?.textContent === 'Saved'")
            assert saved.get("result"), f"Dashboard changes were not acknowledged: {saved}"
            persisted = script("""
                return {
                    notes: document.querySelector('#widget-grid textarea[aria-label="Dashboard notes"]')?.value,
                    stacksVisible: Boolean(document.querySelector('#widget-grid [data-widget="stacks"]')),
                    favoriteSummary: document.querySelector('#favorites-summary')?.textContent,
                };
            """)
            assert persisted["notes"] == "Dashboard persistence fixture", persisted
            assert not persisted["stacksVisible"], persisted

            command("url", {"url": "about:blank"})
            command("url", {"url": "about:newtab"})
            restored = wait_for("document.querySelector('#widget-grid textarea[aria-label=\"Dashboard notes\"]')?.value === 'Dashboard persistence fixture'")
            assert restored.get("result"), f"Saved dashboard state did not reload: {restored}"
            assert script("return !document.querySelector('#widget-grid [data-widget=\"stacks\"]')"), "Widget visibility did not persist"

            script("window.confirm = () => true; document.querySelector('#reset-dashboard').click();")
            reset = wait_for("document.querySelector('#dashboard-status')?.textContent === 'Default dashboard restored'")
            assert reset.get("result"), f"Dashboard reset was not acknowledged: {reset}"
            reset_state = script("""
                return {
                    notes: document.querySelector('#widget-grid textarea[aria-label="Dashboard notes"]')?.value,
                    stacksVisible: Boolean(document.querySelector('#widget-grid [data-widget="stacks"]')),
                    summary: document.querySelector('#favorites-summary')?.textContent,
                };
            """)
            assert reset_state["notes"] == "" and reset_state["stacksVisible"], reset_state

            command("url", {"url": "about:blank"})
            command("url", {"url": "about:newtab"})
            reset_persisted = wait_for("document.querySelector('#widget-grid textarea[aria-label=\"Dashboard notes\"]')?.value === ''")
            assert reset_persisted.get("result"), f"Reset state did not persist: {reset_persisted}"
            assert script("return Boolean(document.querySelector('#widget-grid [data-widget=\"stacks\"]'))"), "Default widgets did not persist after reset"

            status, payload, raw = helpers["request"](port, "DELETE", f"/session/{session}")
            assert status == 200 and payload == {"value": None}, f"Delete Session failed: {raw}"
            session = None
        finally:
            if session is not None:
                helpers["request"](port, "DELETE", f"/session/{session}")
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
        if process.returncode not in (0, -15):
            raise RuntimeError(f"WebDriver exited with status {process.returncode}")


def main():
    parser = argparse.ArgumentParser(description="Exercise New Tab dashboard persistence in a fresh headless Ladybird profile")
    parser.add_argument("webdriver_binary")
    args = parser.parse_args()
    run_test(args.webdriver_binary)


if __name__ == "__main__":
    main()
