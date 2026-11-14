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


def run_test(webdriver_binary, graphical):
    with tempfile.TemporaryDirectory() as directory:
        config = Path(directory) / "config"
        config.mkdir()
        settings_file = config / "Settings.json"
        settings_file.write_text(
            json.dumps(
                {
                    "searchEngine": {
                        "name": "Google",
                        "custom": [{"name": "Plain custom", "url": "https://example.com/search?q=%s"}],
                    },
                    "autocompleteEngine": {"name": "Google"},
                }
            )
        )
        arguments = ["--profile-path", directory]
        if not graphical:
            arguments.append("--headless")
        process, port = helpers["launch_webdriver"](webdriver_binary, *arguments)
        session = None
        try:
            status, payload, raw = helpers["request"](
                port, "POST", "/session", {"capabilities": {"alwaysMatch": {"ladybird:headless": not graphical}}}
            )
            assert status == 200, raw
            session = payload["value"]["sessionId"]

            def command(path, body=None, method="POST"):
                status, payload, raw = helpers["request"](port, method, f"/session/{session}/{path}", body)
                assert status == 200, raw
                return payload["value"]

            def script(source, *args):
                return command("execute/sync", {"script": source, "args": list(args)})

            def change_settings(action, condition, *args):
                command(
                    "execute/async",
                    {
                        "script": f"""
                        const parameters = Array.from(arguments);
                        const done = parameters.pop();
                        document.addEventListener('WebUIMessage', function listener(event) {{
                            if (event.detail.name !== 'loadSettings') return;
                            if (!Object.hasOwn(event.detail.data, 'searchEngine')) return;
                            const settings = event.detail.data;
                            if (!({condition})) return;
                            document.removeEventListener('WebUIMessage', listener);
                            done();
                        }});
                        {action}
                    """,
                        "args": list(args),
                    },
                )

            def select_engine(name):
                change_settings(
                    """
                    const select = document.querySelector('#search-engine');
                    const option = [...select.options].find(candidate =>
                        candidate.textContent === parameters[0] || candidate.textContent.startsWith(parameters[0] + ' ·'));
                    if (!option) throw new Error(`No search-engine option for ${parameters[0]}`);
                    select.value = option.value;
                    select.dispatchEvent(new Event('change', { bubbles: true }));
                """,
                    "(settings.searchEngine.engine || '') === parameters[0]",
                    name,
                )

            def toggle_suggestions(enabled):
                change_settings(
                    "document.querySelector('#search-address-suggestions').click();",
                    "settings.searchEngine.suggestions === parameters[0]",
                    enabled,
                )

            def state():
                return script("""
                    const checkbox = document.querySelector('#search-address-suggestions');
                    return [checkbox.checked, checkbox.disabled,
                            document.querySelector('#search-address-suggestions-description').textContent];
                """)

            def load_settings(expected_engine):
                command("url", {"url": "about:settings#search"})
                command(
                    "execute/async",
                    {
                        "script": """
                        const expectedEngine = arguments[0];
                        const done = arguments[1];
                        const list = document.querySelector('#search-engine');
                        function ready() {
                            const selected = list.selectedOptions[0]?.textContent || '';
                            return (selected === expectedEngine || selected.startsWith(expectedEngine + ' ·')) && list.options.length > 10;
                        }
                        if (ready()) return done();
                        const observer = new MutationObserver(() => {
                            if (!ready()) return;
                            observer.disconnect();
                            done();
                        });
                        observer.observe(list, {childList: true});
                    """,
                        "args": [expected_engine],
                    },
                )

            load_settings("Google")
            assert script("return document.querySelectorAll('#search-list .search-engine-row-summary[aria-pressed]').length > 0")
            assert state() == [True, False, "Sends what you type to Google."]
            assert script("return document.querySelector('#search-direct-site-suggestions').checked") is True
            change_settings(
                "document.querySelector('#search-direct-site-suggestions').click();",
                "settings.searchEngine.directSiteSuggestionsEnabled === false",
            )
            saved = json.loads(settings_file.read_text())
            assert saved["searchEngine"]["directSiteSuggestionsEnabled"] is False
            for engine in ("Bing", "Ecosia", "Yandex"):
                select_engine(engine)
                assert state() == [True, False, f"Sends what you type to {engine}."]
            select_engine("Mojeek")
            assert state() == [True, True, "Suggestions aren't available for Mojeek."]
            select_engine("DuckDuckGo")
            assert state() == [True, False, "Sends what you type to DuckDuckGo."]
            select_engine("Brave")
            assert state() == [True, False, "Sends what you type to Brave."]
            toggle_suggestions(False)
            select_engine("Google")
            assert state()[:2] == [False, False]
            select_engine("Plain custom")
            assert state()[:2] == [False, True]

            script("document.querySelector('#search-settings').click()")
            assert script("return location.hash === '#searchEngines' && document.activeElement === document.querySelector('#search-list-filter')")
            assert script("return document.querySelector('#search-dialog').tagName === 'SECTION' && !document.querySelector('#search-dialog').hidden")
            script("""
                document.querySelector('#search-custom-name').value = 'Custom suggestions';
                document.querySelector('#search-custom-nickname').value = 'custom';
                document.querySelector('#search-custom-url').value = 'https://example.com/search?q=%s';
            """)
            for url in ("https://example.com/suggest", "file:///tmp/%s", "data:text/plain,%s"):
                script(
                    """
                    document.querySelector('#search-custom-suggestions-url').value = arguments[0];
                    document.querySelector('#search-custom-add').click();
                """,
                    url,
                )
                assert script("return Boolean(document.querySelector('#search-edit-status').textContent)")

            change_settings(
                """
                document.querySelector('#search-custom-suggestions-url').value = 'https://example.com/suggest?q=%s';
                document.querySelector('#search-custom-add').click();
            """,
                "settings.searchEngine.custom.some(engine => engine.name === 'Custom suggestions')",
            )
            engine_row_loaded = command(
                "execute/async",
                {
                    "script": """
                    const done = arguments[0];
                    const list = document.querySelector('#search-list');
                    const ready = () => [...document.querySelectorAll('#search-list .search-engine-row-summary')]
                        .some(button => button.textContent.includes('Custom suggestions'));
                    if (ready()) return done({result: true});
                    if (!list) return done({error: 'Search engine list is missing.'});
                    const observer = new MutationObserver(() => {
                        if (!ready()) return;
                        observer.disconnect();
                        clearTimeout(timeout);
                        done({result: true});
                    });
                    observer.observe(list, {childList: true, subtree: true, characterData: true});
                    const timeout = setTimeout(() => {
                        observer.disconnect();
                        done({result: false, rows: [...document.querySelectorAll('#search-list .search-engine-row-summary')].map(button => button.textContent)});
                    }, 5000);
                    """,
                    "args": [],
                },
            )
            assert engine_row_loaded.get("result"), f"New search engine did not appear in the workbench: {engine_row_loaded}"
            assert script("""
                const row = [...document.querySelectorAll('#search-list .search-engine-row')]
                    .find(item => item.textContent.includes('Custom suggestions'));
                row?.querySelector('.search-engine-row-summary')?.click();
                return Boolean(row) && document.querySelector('#search-custom-name').value === 'Custom suggestions'
                    && document.querySelector('#search-custom-enabled').checked;
            """)
            script("""
                const filter = document.querySelector('#search-list-filter');
                filter.value = 'Custom suggestions';
                filter.dispatchEvent(new Event('input', { bubbles: true }));
            """)
            assert script("""
                const rows = [...document.querySelectorAll('#search-list .search-engine-row')];
                const moveUp = document.querySelector('#search-engine-move-up');
                const moveDown = document.querySelector('#search-engine-move-down');
                return rows.length === 1 && moveUp.disabled && moveDown.disabled
                    && moveUp.title.includes('Clear the filter') && moveDown.title.includes('Clear the filter');
            """)
            script("""
                const filter = document.querySelector('#search-list-filter');
                filter.value = '';
                filter.dispatchEvent(new Event('input', { bubbles: true }));
            """)
            assert script("return !document.querySelector('#search-engine-move-up').disabled && document.querySelector('#search-engine-move-down').disabled")
            select_engine("Custom suggestions")
            assert state()[:2] == [False, False]
            toggle_suggestions(True)
            saved = json.loads(settings_file.read_text())
            assert "autocompleteEngine" not in saved
            assert saved["searchEngine"]["engine"] == "Custom suggestions"
            assert saved["searchEngine"]["suggestions"]
            assert saved["searchEngine"]["defaultEngineId"] == next(engine["id"] for engine in saved["searchEngine"]["custom"] if engine["name"] == "Custom suggestions")
            assert saved["searchEngine"]["custom"][1]["nickname"] == "custom"
            assert "name" not in saved["searchEngine"]
            assert saved["searchEngine"]["custom"][1]["suggestionsUrl"] == "https://example.com/suggest?q=%s"

            helpers["request"](port, "DELETE", f"/session/{session}")
            session = helpers["create_session"](port)
            load_settings("Custom suggestions")
            assert state()[:2] == [True, False], "Combined search preference did not survive a new browser process"
            assert script("return document.querySelector('#search-direct-site-suggestions').checked") is False
            change_settings(
                "ladybird.sendMessage('removeCustomSearchEngine', { id: parameters[0] });",
                "!settings.searchEngine.engine",
                saved["searchEngine"]["defaultEngineId"],
            )
            assert state() == [True, True, "Choose a search engine to use search suggestions."]
            print("PASS: search and suggestions use one engine, migrate, and preserve the user's toggle")
        finally:
            if session is not None:
                helpers["request"](port, "DELETE", f"/session/{session}")
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("webdriver_binary")
    parser.add_argument("--graphical", action="store_true")
    args = parser.parse_args()
    run_test(args.webdriver_binary, args.graphical)
