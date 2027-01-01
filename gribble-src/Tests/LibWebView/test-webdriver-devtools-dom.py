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

        target = '<main><section><p id="sample">Original</p><b>Sibling</b></section></main>'
        command("url", {"url": "data:text/html," + quote(target)})
        original = command("window")
        inspector = command("window/new", {"type": "tab"})["handle"]
        command("window", {"handle": inspector})
        command("url", {"url": "about:devtools"})
        script("""
            window.samples = () => Array.from(document.querySelectorAll('.dom-node-row'))
                .filter(row => row.textContent.includes('id="sample"'));
            window.row = () => samples()[0];
            window.press = key => document.activeElement.dispatchEvent(new KeyboardEvent('keydown', {key,bubbles:true}));
            window.action = name => {
                row().querySelector('.dom-more').click();
                const item = Array.from(document.querySelectorAll('#dom-actions button')).find(button => button.textContent.startsWith(name));
                if (!item) throw Error('Missing action ' + name);
                item.click();
            };
            window.edit = value => {
                const field = document.activeElement;
                if (field.localName !== 'textarea') throw Error('Editor did not open');
                field.value = value;
                press('Enter');
            };
        """)
        wait_for("row()")
        script("""
            for (let group = row().parentElement; group; group = group.parentElement)
                if (group.hidden) group.previousElementSibling.querySelector('.dom-toggle').click();
            row().click();
            press('F2');
        """)
        wait_for("document.activeElement.localName === 'textarea'")
        script("press('Escape')")
        assert script("return document.activeElement === row()")
        # The depth view must preserve the tree editor's selection and must not
        # leave page styles or extra nodes behind when it closes.
        script("document.getElementById('toggle-layers').click()")
        wait_for("document.getElementById('layers-readout').textContent.includes('#sample')")
        script("""
            const slider = document.getElementById('layers-depth');
            slider.value = 0;
            slider.dispatchEvent(new Event('input'));
            document.getElementById('layers-reset').click();
            document.getElementById('layers-canvas').focus();
            press('Escape');
        """)
        assert script("return document.getElementById('layers-depth').value === '18'")
        assert script("return document.getElementById('dom-layers').hidden && row().classList.contains('selected')")
        command("window", {"handle": original})
        assert script("return document.body.innerHTML") == target
        command("window", {"handle": inspector})
        script("action('Rename tag'); edit('aside')")
        wait_for("row()?.querySelector('.dom-tag').textContent.toLowerCase() === '<aside'")
        script("action('Undo')")
        wait_for("row()?.querySelector('.dom-tag').textContent.toLowerCase() === '<p'")
        script("action('Redo')")
        wait_for("row()?.querySelector('.dom-tag').textContent.toLowerCase() === '<aside'")
        script("action('Move down')")
        wait_for("row()?.previousElementSibling?.classList.contains('dom-children')")
        script("action('Duplicate')")
        wait_for("samples().length === 2")
        script("action('Delete')")
        wait_for("samples().length === 1")
        script("action('Edit as HTML')")
        wait_for("document.activeElement.localName === 'textarea'")
        script("""edit('<article id="sample">Changed</article>')""")
        wait_for("row()?.querySelector('.dom-tag').textContent.toLowerCase() === '<article'")
        command("window", {"handle": original})
        assert script("return document.querySelector('section').innerHTML") == '<b>Sibling</b><article id="sample">Changed</article>'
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
