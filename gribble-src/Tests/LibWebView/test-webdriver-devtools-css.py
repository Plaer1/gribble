#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause

import argparse
import runpy
import tempfile
import time
from pathlib import Path
from urllib.parse import quote

helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-delete-session.py")))


def run_test(binary, directory):
    process, port = helpers["launch_webdriver"](binary, "--profile-path", directory)
    session = None
    try:
        status, payload, raw = helpers["request"](port, "POST", "/session", {"capabilities": {"alwaysMatch": {"ladybird:headless": False}}})
        assert status == 200, raw
        session = payload["value"]["sessionId"]

        def command(path, body=None):
            status, payload, raw = helpers["request"](port, "GET" if body is None else "POST", f"/session/{session}/{path}", body)
            assert status == 200, raw
            return payload["value"]

        def script(source):
            return command("execute/sync", {"script": source, "args": []})

        def wait_for(expression):
            deadline = time.monotonic() + 8
            while not script(f"return Boolean({expression})"):
                assert time.monotonic() < deadline, expression
                time.sleep(0.05)

        # Identical selector text and duplicate declarations require exact source ranges.
        target = """<style>p{color:orange} @media all { p { /* keep */ color: lime; color: red !important; --a: 'x;y'; } }</style>
        <p id="sample">One</p><p>Two</p>"""
        command("url", {"url": "data:text/html," + quote(target)})
        original = command("window")
        inspector = command("window/new", {"type": "tab"})["handle"]
        command("window", {"handle": inspector})
        command("url", {"url": "about:devtools"})
        script("""
            window.row = () => Array.from(document.querySelectorAll('.dom-node-row')).find(r => r.textContent.includes('id="sample"'));
            window.byText = (selector, text) => Array.from(document.querySelectorAll(selector)).find(e => e.textContent.trim() === text);
        """)
        wait_for("row()")
        script("row().click()")
        wait_for("byText('.decl-value', 'red')")
        script("""
            byText('.decl-value', 'red').click();
            const value = document.querySelector('.css-fields input[placeholder=Value]');
            value.value = 'blue !important';
            value.dispatchEvent(new KeyboardEvent('keydown', {key: 'Enter', bubbles: true}));
        """)
        wait_for("byText('.decl-value', 'blue')")
        command("window", {"handle": original})
        result = script("return Array.from(document.querySelectorAll('p'), e => [getComputedStyle(e).color, e.hasAttribute('style')])")
        assert result == [["rgb(0, 0, 255)", False]] * 2, result

        command("window", {"handle": inspector})
        script("document.querySelector('.css-links button').click()")
        wait_for("byText('.css-toolbar button', 'Edit')")
        script("byText('.css-toolbar button', 'Edit').click()")
        assert script("return document.querySelector('.at-rule-entry')?.textContent.includes('@media all')")
        draft = script("return document.querySelector('#css-draft').value")
        assert "/* keep */" in draft and "color: lime;" in draft and "color: blue !important;" in draft, draft
        script("""
            const draft = document.querySelector('#css-draft');
            draft.value += ' p { padding: 21px; }';
            draft.dispatchEvent(new Event('input'));
            byText('.css-toolbar button', 'Apply').click();
        """)
        wait_for("!document.querySelector('#css-draft')")
        command("window", {"handle": original})
        assert script("return getComputedStyle(document.querySelector('p')).paddingLeft") == "21px"
        # A page script can edit its CSSOM without changing the authored
        # text. An old draft must not wipe that change or disappear.
        command("window", {"handle": inspector})
        script("byText('.css-toolbar button', 'Edit').click()")
        command("window", {"handle": original})
        script("document.styleSheets[0].insertRule('p { margin: 13px; }', 0)")
        command("window", {"handle": inspector})
        script("""
            const draft = document.querySelector('#css-draft');
            draft.value += ' p { padding: 99px; }';
            draft.dispatchEvent(new Event('input'));
            byText('.css-toolbar button', 'Apply').click();
        """)
        wait_for("document.querySelector('#css-draft') && !document.querySelector('#css-draft').readOnly")
        assert script("return document.querySelector('#css-draft').value.endsWith('99px; }')")
        command("window", {"handle": original})
        actual = script("const style = getComputedStyle(document.querySelector('p')); return [style.paddingLeft, style.marginLeft]")
        assert actual == ["21px", "13px"], actual
    finally:
        if session:
            helpers["request"](port, "DELETE", f"/session/{session}")
        process.terminate()
        process.wait(timeout=10)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("webdriver_binary")
    with tempfile.TemporaryDirectory() as profile:
        run_test(parser.parse_args().webdriver_binary, profile)
