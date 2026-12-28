#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause

import argparse
import runpy
import tempfile
import time
from pathlib import Path
from http.server import BaseHTTPRequestHandler, HTTPServer
import threading

helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-delete-session.py")))


def run_test(binary, directory):
    process, port = helpers["launch_webdriver"](binary, "--profile-path", directory)
    server = None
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

        class Handler(BaseHTTPRequestHandler):
            def do_GET(self):
                docs = {
                    "/": "<title>Test</title><script>window.needle='first';</script>\n"
                         "<script>window.needle+='second';</script><script src='/demo.js'></script>",
                    "/demo.js": "window.needle+='third';\nconst xyz=123;\n// " + "x" * 19000
                                + "\nfunction f(){return 2;}\n//# sourceMappingURL=data:application/json;base64,"
                                  "eyJ2ZXJzaW9uIjozLCJzb3VyY2VzIjpbImRlbW8udHMiXSwic291cmNlc0NvbnRlbnQiOlsibGV0IG9yaWdpbmFsOiBudW1iZXIgPSAyOyJdfQ==",
                }
                text = docs.get(self.path, "").encode()
                self.send_response(200)
                self.send_header("Content-Type", "text/javascript" if self.path.endswith(".js") else "text/html")
                self.send_header("Content-Length",str(len(text)))
                self.end_headers()
                self.wfile.write(text)

        server = HTTPServer(("127.0.0.1", 0), Handler)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        command("url", {"url": f"http://127.0.0.1:{server.server_port}/"})
        original = command("window")
        inspector = command("window/new", {"type": "tab"})["handle"]
        command("window", {"handle": inspector})
        command("url", {"url": "about:devtools"})
        wait_for("document.querySelector('.dom-node-row')")
        script("""window.$=id=>document.getElementById(id); document.querySelector('[data-panel=sources]').click()""")
        wait_for("$('sources-tree').textContent.includes('demo.js')")
        script("""$('source-search').value='needle';$('source-search').dispatchEvent(new KeyboardEvent('keydown',{key:'Enter'}))""")
        wait_for("$('source-count').textContent.includes('matches')")
        assert script("return $('source-matches').children.length===3")
        script("""Array.from($('source-matches').children).find(e=>e.textContent.startsWith('demo.js')).click()""")
        wait_for("$('editor-body').querySelector('mark')")
        assert script("return $('editor-body').querySelector('mark').textContent==='needle'")
        script("""$('source-line').value='2:7';$('source-go').click()""")
        assert script("return $('editor-body').querySelector('mark').textContent==='x'")
        script("""$('source-find').value='123';$('source-next').click()""")
        assert script("return $('editor-body').querySelector('mark').textContent==='123'")
        script("window.rawText=$('editor-body').textContent; $('source-format').click()")
        assert script("return $('editor-body').textContent===rawText && !!$('editor-body').querySelector('[data-break]')")
        script("$('source-format').click()")
        assert script("return !$('source-original').hidden")
        script("$('source-original').value='0';$('source-original').dispatchEvent(new Event('change'))")
        assert script("return $('editor-body').textContent.includes('let original')")
        script("$('source-original').value='-1';$('source-original').dispatchEvent(new Event('change'))")
        assert script("return $('editor-body').textContent===rawText")
        script("""$('source-wrap').click()""")
        command("window/rect",{"width":740,"height":825})
        time.sleep(.25)
        assert script("return $('editor-body').clientWidth === $('editor-body').scrollWidth")
        script("""$('source-edit').click(); $('source-draft').value="window.needle='changed Ω';";$('source-draft').dispatchEvent(new Event("input"));$('source-search').value='changed';$('source-search').dispatchEvent(new KeyboardEvent('keydown',{key:'Enter'}))""")
        wait_for("$('source-count').textContent.includes('matches')")
        assert script("return $('source-matches').children.length===1")
        script("""window.saved = []; URL.createObjectURL = b=>{ b.text().then(t=>saved.push(t));return 'blob:fake'; }; HTMLAnchorElement.prototype.click=function(){saved.push(this.download)}; $('source-draft').dispatchEvent(new KeyboardEvent("keydown",{ctrlKey:true,key:"s",bubbles:true}));""")
        wait_for("saved.length===2")
        assert script("return saved[0].endsWith('.js') && saved[1] === $('source-draft').value")
        script("""window.confirm=()=>true;$('source-edit').click()""")
        wait_for("!$('source-draft')")
        assert script("return $('editor-body').innerText.includes('third')")
        script("""$('sources-tree').querySelector('button').click()""")
        wait_for("$('source-note').textContent.includes('Document source')")
        script("""$('source-export').click()""")
        wait_for("saved.length===4")
        assert script("return saved[2].endsWith('.html') && saved[3].includes('<title>Test</title>')")
        command("window", {"handle":original})
        assert script("return window.needle")=="firstsecondthird"
        print("PASS")
    finally:
        if server:
            server.shutdown()
            server.server_close()
        if session:
            helpers["request"](port, "DELETE", f"/session/{session}")
        process.terminate()
        process.wait(timeout=10)


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("webdriver_binary")
    with tempfile.TemporaryDirectory() as profile:
        run_test(parser.parse_args().webdriver_binary, profile)
