#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

import argparse
import http.server
import json
import runpy
import subprocess
import tempfile
import threading
import time
from pathlib import Path

helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-delete-session.py")))


def run_test(webdriver_binary):
    requests = []
    post_requests = []
    requests_lock = threading.Lock()

    class Handler(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            with requests_lock:
                requests.append(self.path)
            if self.path == "/page":
                body = b"""<!doctype html><meta charset=utf-8><title>Popup filter</title>
                    <button id=open>Open</button>
                    <a id=popup-link target=_blank>Open link</a>
                    <form id=get-popup method=get action="/target?ignored=old" target=_blank>
                      <input type=hidden name=kind value=blocked-get><button>Submit GET popup</button>
                    </form>
                    <form id=post-popup method=post action="/target?post=1" target=_blank>
                      <input type=hidden name=kind value=blocked-post><button>Submit POST popup</button>
                    </form>
                    <form id=named-get method=get action="/target?ignored=old" target="existing-popup-target">
                      <input type=hidden name=kind value=allowed-get><button>Submit named GET</button>
                    </form>
                    <form id=named-post method=post action="/target?named-post=1" target="existing-popup-target">
                      <input type=hidden name=kind value=named-post><button>Submit named POST</button>
                    </form>
                    <dialog id=dialog>
                      <form method=dialog action="/target?dialog=1" target=_blank>
                        <button id=dialog-submit value=dialog-result>Close dialog</button>
                      </form>
                    </dialog>
                    <script>
                    const button = document.querySelector('#open');
                    button.onclick = () => { window.lastPopup = window.open(button.dataset.url, button.dataset.name); };
                    </script>"""
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            if self.path.startswith("/target"):
                body = b"<!doctype html><meta charset=utf-8><title>Popup target</title>"
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            self.send_error(404)

        def do_POST(self):
            length = int(self.headers.get("Content-Length", "0"))
            body = self.rfile.read(length)
            with requests_lock:
                post_requests.append((self.path, body))
            response = b"<!doctype html><meta charset=utf-8><title>Popup target</title>"
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(response)))
            self.end_headers()
            self.wfile.write(response)

        def log_message(self, format, *args):
            pass

    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    base_url = f"http://127.0.0.1:{server.server_port}"
    blocked_window_rule = f"|{base_url}/target?blocked=1$popup"
    blocked_link_rule = f"|{base_url}/target?blocked-link=1$popup"
    blocked_get_rule = f"|{base_url}/target?kind=blocked-get$popup"
    blocked_post_rule = f"|{base_url}/target$popup,method=POST"
    blocked_named_rule = f"|{base_url}/target?named=1$popup"
    blocked_dialog_rule = f"|{base_url}/target?dialog=1$popup"
    initial_filters = "\n".join((blocked_window_rule, blocked_link_rule, blocked_get_rule, blocked_post_rule, blocked_named_rule, blocked_dialog_rule))

    with tempfile.TemporaryDirectory(prefix="ladybird-blocker-popup-") as directory:
        config = Path(directory) / "config"
        config.mkdir()
        (config / "Settings.json").write_text(json.dumps({
            "contentBlockers": {
                "enabled": True,
                "builtInLists": {"easyList": False},
                "customFilters": initial_filters,
            }
        }))
        port = helpers["unused_port"]()
        process = subprocess.Popen([
            webdriver_binary,
            "--headless",
            "-l", "127.0.0.1",
            "-p", str(port),
            "--profile-path", directory,
        ])
        session = None
        try:
            helpers["wait_for_port"](port)
            session = helpers["create_session"](port)

            def raw(method, path, body=None):
                status, payload, text = helpers["request"](port, method, f"/session/{session}/{path}", body)
                assert status == 200, f"WebDriver {method} {path} failed with HTTP {status}: {text}"
                return payload["value"]

            def command(path, body):
                return raw("POST", path, body)

            def handles():
                return raw("GET", "window/handles")

            def click_popup(url, name="_blank"):
                command("execute/sync", {
                    "script": "const button = document.querySelector('#open'); button.dataset.url = arguments[0]; button.dataset.name = arguments[1];",
                    "args": [url, name],
                })
                element = command("element", {"using": "css selector", "value": "#open"})["element-6066-11e4-a52e-4f735466cecf"]
                command(f"element/{element}/click", {})

            def click_popup_link(url):
                command("execute/sync", {
                    "script": "document.querySelector('#popup-link').href = arguments[0];",
                    "args": [url],
                })
                element = command("element", {"using": "css selector", "value": "#popup-link"})["element-6066-11e4-a52e-4f735466cecf"]
                command(f"element/{element}/click", {})

            def submit_form(form_id):
                element = command("element", {"using": "css selector", "value": f"#{form_id} button"})["element-6066-11e4-a52e-4f735466cecf"]
                command(f"element/{element}/click", {})

            command("timeouts", {"script": 15000})
            settings_handle = raw("GET", "window")
            page_handle = command("window/new", {"type": "tab"})["handle"]
            command("window", {"handle": page_handle})
            command("url", {"url": f"{base_url}/page"})
            initial_handles = handles()

            # The blocked new target must be rejected before the browser is asked to create a tab.
            click_popup(f"{base_url}/target?blocked=1")
            time.sleep(0.25)
            assert handles() == initial_handles, "A blocked popup created a tab"
            with requests_lock:
                assert "/target?blocked=1" not in requests, f"A blocked popup reached the server: {requests}"
            assert command("execute/sync", {"script": "return window.lastPopup === null", "args": []}) is True

            # A concrete link target=_blank is checked at the same pre-creation boundary.
            click_popup_link(f"{base_url}/target?blocked-link=1")
            time.sleep(0.25)
            assert handles() == initial_handles, "A blocked target=_blank link created a tab"
            with requests_lock:
                assert "/target?blocked-link=1" not in requests, f"A blocked target=_blank link reached the server: {requests}"

            before_get_handles = handles()
            submit_form("get-popup")
            time.sleep(0.25)
            assert handles() == before_get_handles, "A blocked GET form popup created a tab"
            with requests_lock:
                assert "/target?kind=blocked-get" not in requests, f"A blocked GET form popup reached the server: {requests}"

            before_post_handles = handles()
            submit_form("post-popup")
            time.sleep(0.25)
            assert handles() == before_post_handles, "A blocked POST form popup created a tab"
            with requests_lock:
                assert not post_requests, f"A blocked POST form popup reached the server: {post_requests}"

            # method=dialog must close the dialog without choosing a browsing context, even when its action URL matches $popup.
            dialog_handles = handles()
            command("execute/sync", {"script": "document.querySelector('#dialog').showModal()", "args": []})
            dialog_button = command("element", {"using": "css selector", "value": "#dialog-submit"})["element-6066-11e4-a52e-4f735466cecf"]
            command(f"element/{dialog_button}/click", {})
            dialog_result = command("execute/sync", {
                "script": "const dialog = document.querySelector('#dialog'); return { open: dialog.open, result: dialog.returnValue };",
                "args": [],
            })
            assert dialog_result == {"open": False, "result": "dialog-result"}, f"Dialog form semantics changed: {dialog_result}"
            assert handles() == dialog_handles, "A method=dialog form created a target"
            with requests_lock:
                assert "/target?dialog=1" not in requests, f"A method=dialog form navigated to its action: {requests}"

            # Create a named target while it is still about:blank, which is outside this bounded HTTP(S) slice.
            command("execute/sync", {
                "script": "window.namedPopup = window.open('about:blank', 'existing-popup-target'); return !!window.namedPopup;",
                "args": [],
            })
            for _ in range(100):
                current_handles = handles()
                if len(current_handles) == len(initial_handles) + 1:
                    break
                time.sleep(0.05)
            assert len(current_handles) == len(initial_handles) + 1, f"Could not create named about:blank target: {current_handles}"

            # The same blocking filter must not suppress navigation of an existing named target.
            click_popup(f"{base_url}/target?named=1", "existing-popup-target")
            for _ in range(100):
                with requests_lock:
                    named_seen = "/target?named=1" in requests
                if named_seen:
                    break
                time.sleep(0.05)
            assert named_seen, f"Existing named target navigation was blocked: {requests}"
            assert len(handles()) == len(current_handles), "Navigating an existing named target created another tab"

            # Existing named form targets bypass popup classification and retain exact GET/POST serialization.
            named_handles = handles()
            submit_form("named-get")
            for _ in range(100):
                with requests_lock:
                    named_get_seen = "/target?kind=allowed-get" in requests
                if named_get_seen:
                    break
                time.sleep(0.05)
            assert named_get_seen, f"GET form query serialization changed: {requests}"

            submit_form("named-post")
            for _ in range(100):
                with requests_lock:
                    named_post_seen = ("/target?named-post=1", b"kind=named-post") in post_requests
                if named_post_seen:
                    break
                time.sleep(0.05)
            assert named_post_seen, f"Existing named POST form changed method/body: {post_requests}"
            assert handles() == named_handles, "Submitting to an existing named form target created another tab"

            # A static exception restores creation of a new popup.
            command("window", {"handle": settings_handle})
            command("url", {"url": "about:settings#blocking"})
            exception_rule = f"@@|{base_url}/target$popup"
            result = command("execute/async", {
                "script": """
                    const [filters, done] = arguments;
                    const expected = filters;
                    const onSettings = event => {
                        if (event.detail.name !== 'loadSettings') return;
                        if (event.detail.data.contentBlockers?.customFilters !== expected) return;
                        document.removeEventListener('WebUIMessage', onSettings);
                        done(event.detail.data);
                    };
                    document.addEventListener('WebUIMessage', onSettings);
                    ladybird.sendMessage('setCustomContentBlockerFilters', filters);
                    ladybird.sendMessage('loadCurrentSettings');
                """,
                "args": [f"{initial_filters}\n{exception_rule}"],
            })
            assert result.get("contentBlockers", {}).get("customFilters") == f"{initial_filters}\n{exception_rule}", result

            command("window", {"handle": page_handle})
            before_exception_handles = handles()
            click_popup(f"{base_url}/target?exception=1")
            for _ in range(100):
                current_handles = handles()
                with requests_lock:
                    exception_seen = "/target?exception=1" in requests
                if exception_seen and len(current_handles) == len(before_exception_handles) + 1:
                    break
                time.sleep(0.05)
            assert exception_seen, f"Popup exception did not allow the target request: {requests}"
            assert len(current_handles) == len(before_exception_handles) + 1, f"Popup exception did not create one new target: {current_handles}"

            # The same exception also permits a fresh link target.
            before_link_handles = handles()
            click_popup_link(f"{base_url}/target?exception-link=1")
            for _ in range(100):
                current_handles = handles()
                with requests_lock:
                    exception_link_seen = "/target?exception-link=1" in requests
                if exception_link_seen and len(current_handles) == len(before_link_handles) + 1:
                    break
                time.sleep(0.05)
            assert exception_link_seen, f"Popup exception did not allow the link target: {requests}"
            assert len(current_handles) == len(before_link_handles) + 1, f"Popup exception did not create one link target: {current_handles}"

            # The exception permits the same form as POST without changing its method or body.
            before_post_exception_handles = handles()
            submit_form("post-popup")
            for _ in range(100):
                current_handles = handles()
                with requests_lock:
                    allowed_post_seen = ("/target?post=1", b"kind=blocked-post") in post_requests
                if allowed_post_seen and len(current_handles) == len(before_post_exception_handles) + 1:
                    break
                time.sleep(0.05)
            assert allowed_post_seen, f"Popup exception did not allow unchanged POST form data: {post_requests}"
            assert len(current_handles) == len(before_post_exception_handles) + 1, f"Popup exception did not create POST target: {current_handles}"

            status, payload, text = helpers["request"](port, "DELETE", f"/session/{session}")
            assert status == 200 and payload == {"value": None}, f"Delete Session failed: {text}"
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
            server.shutdown()
            server.server_close()
        if process.returncode not in (0, -15):
            raise RuntimeError(f"WebDriver exited with status {process.returncode}")


def main():
    parser = argparse.ArgumentParser(description="Verify bounded static popup filtering")
    parser.add_argument("webdriver_binary")
    args = parser.parse_args()
    run_test(args.webdriver_binary)


if __name__ == "__main__":
    main()
