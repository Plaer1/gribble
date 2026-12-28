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

        target = '<style>#sample {color:red;--long-' + 'x' * 180 + ':2px}</style><p id="sample" style="padding:9px">Original</p>'
        command("url", {"url": "data:text/html," + quote(target)})
        original = command("window")
        inspector = command("window/new", {"type": "tab"})["handle"]
        command("window", {"handle": inspector})
        command("url", {"url": "about:devtools"})
        script("""
            window.row = () => Array.from(document.querySelectorAll('.dom-node-row')).find(r => r.textContent.includes('id="sample"'));
            window.edit = (field, value, key = 'Enter') => {
                field.click();
                if (field.closest('.dom-node-row'))
                    field.dispatchEvent(new MouseEvent('dblclick', {bubbles:true}));
                const editor = document.activeElement;
                if (editor.localName !== 'textarea') throw Error('Editor did not open');
                editor.value = value;
                editor.dispatchEvent(new KeyboardEvent('keydown', {key, bubbles:true}));
            };
        """)
        wait_for("row()")
        script("row().click()")
        wait_for("document.querySelector('.rule-block .decl-name')")
        assert script("""
            const lines = document.querySelectorAll('.rule-block:last-child .rule-declaration');
            return lines[0].clientHeight === lines[1].clientHeight && lines[1].scrollWidth > lines[1].clientWidth;
        """)
        script("edit(document.querySelector('.add-style'), 'opacity: .1', 'Escape')")
        script("edit(Array.from(document.querySelectorAll('.rule-declaration')).find(r => r.textContent.startsWith('color:')), 'color: blue')")
        wait_for("row()?.textContent.includes('blue')")
        script("edit(row().querySelector('.dom-tag'), 'title=edited')")
        wait_for("row()?.textContent.includes('edited')")
        script("""
            const text = Array.from(document.querySelectorAll('.dom-text')).find(t => t.textContent.includes('Original'));
            if (!text.getClientRects().length) row().querySelector('.dom-toggle').click();
            edit(text, 'Changed');
        """)
        wait_for("document.getElementById('dom-tree').textContent.includes('Changed')")
        script('''window.panel = id=>document.querySelector('[data-panel='+id+']').click()
        panel('console')
        document.querySelector('#console-input').value='const fixture = 40;\\nfixture + 2'
        document.querySelector('#console-run').click()''')
        wait_for("document.querySelector('.eval-result')?.textContent.includes('42')")
        script("panel('sources')")
        wait_for("document.querySelector('#sources-tree button')")
        script("document.querySelector('#sources-tree button').click()")
        wait_for("!document.querySelector('#source-actions').hidden")
        script("document.querySelector('#source-edit').click()")
        wait_for("document.querySelector('#source-draft')")
        script("document.querySelector('#source-draft').value='window.unexpected = 1'")
        command("window", {"handle": original})
        assert script("return !window.unexpected")
        command("window", {"handle": inspector})
        script("panel('inspector');document.querySelector('#rail-toggle').click()")
        assert script("return !document.querySelector('.side-pane').getClientRects().length")
        script("document.querySelector('#rail-toggle').click()")
        command("window", {"handle": original})
        result = script("""
            const p = document.getElementById('sample');
            return [p.title, p.textContent, getComputedStyle(p).color, p.style.paddingTop, p.style.opacity];
        """)
        assert result == ["edited", "Changed", "rgb(0, 0, 255)", "9px", ""], result
        command("url", {"url": "data:text/html,<p>replacement</p>"})
        command("window", {"handle": inspector})
        wait_for("document.querySelector('#dom-tree').textContent.includes('replacement')")
        assert script("return !document.querySelector('#source-draft,.eval-result') && !row()")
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
