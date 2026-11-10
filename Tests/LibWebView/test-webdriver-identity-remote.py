#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

"""Exercise explicit loopback fetch, review, apply, rejection, cancellation and restart."""

import argparse
import http.server
import json
import runpy
import subprocess
import tempfile
import threading
from pathlib import Path
from urllib.parse import urlsplit

helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-delete-session.py")))
EVENT_TIMEOUT_SECONDS = 10


def run_test(webdriver_binary):
    records = []
    records_lock = threading.Lock()
    slow_started = threading.Event()
    release_slow = threading.Event()
    slow_finished = threading.Event()
    remote_policy = None
    override_policy = None

    class Handler(http.server.BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def respond(self, body, content_type="application/json", extra_headers=()):
            encoded = body if isinstance(body, bytes) else body.encode()
            self.send_response(200)
            self.send_header("Content-Type", content_type)
            self.send_header("Content-Length", str(len(encoded)))
            self.send_header("Cache-Control", "no-store")
            for name, value in extra_headers:
                self.send_header(name, value)
            self.end_headers()
            try:
                self.wfile.write(encoded)
            except OSError:
                pass

        def do_GET(self):
            path = urlsplit(self.path).path
            record = {"path": path, "userAgent": self.headers.get("User-Agent"), "cookie": self.headers.get("Cookie")}
            with records_lock:
                records.append(record)
            if path == "/policy":
                self.respond(json.dumps(remote_policy))
            elif path == "/overrides":
                self.respond(json.dumps(override_policy))
            elif path == "/invalid":
                self.respond(b"{not-json")
            elif path == "/redirect":
                self.send_response(302)
                self.send_header("Location", "/policy")
                self.send_header("Content-Length", "0")
                self.end_headers()
            elif path == "/slow":
                slow_started.set()
                release_slow.wait(timeout=EVENT_TIMEOUT_SECONDS)
                try:
                    self.respond(json.dumps(remote_policy))
                finally:
                    slow_finished.set()
            elif path == "/identity-check":
                self.respond("<!doctype html><body id=ua></body><script>document.getElementById('ua').textContent=navigator.userAgent;</script>", "text/html; charset=utf-8")
            elif path == "/seed-cookie":
                self.respond("<!doctype html><title>cookie seeded</title>", "text/html; charset=utf-8", [("Set-Cookie", "u04_remote=seeded; Path=/")])
            else:
                self.send_error(404)

        def log_message(self, format, *args):
            pass

    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    base_url = f"http://127.0.0.1:{server.server_port}"

    with tempfile.TemporaryDirectory(prefix="ladybird-identity-remote-") as profile:
        (Path(profile) / "config").mkdir()
        webdriver_port = helpers["unused_port"]()

        def start_webdriver():
            process = subprocess.Popen([webdriver_binary, "--headless", "-l", "127.0.0.1", "-p", str(webdriver_port), "--profile-path", profile])
            helpers["wait_for_port"](webdriver_port)
            return process

        process = start_webdriver()
        session = None
        try:
            session = helpers["create_session"](webdriver_port)

            def command(path, body=None, method="POST"):
                status, payload, raw = helpers["request"](webdriver_port, method, f"/session/{session}/{path}", body)
                assert status == 200, f"WebDriver {path} failed with HTTP {status}: {raw}"
                return payload["value"]

            command("timeouts", {"script": 15000})

            def wait_for_js(expression, label):
                return command("execute/async", {
                    "script": f"""
                    const done = arguments[0];
                    const deadline = performance.now() + 8000;
                    const poll = () => {{
                        let value;
                        try {{ value = ({expression}); }} catch (error) {{ done({{error: String(error), label: {json.dumps(label)}}}); return; }}
                        if (value) {{ done(value === true ? {{ok: true}} : value); return; }}
                        if (performance.now() >= deadline) {{ done({{error: 'timeout', label: {json.dumps(label)}}}); return; }}
                        setTimeout(poll, 20);
                    }};
                    poll();
                    """,
                    "args": [],
                })

            command("url", {"url": base_url + "/seed-cookie"})
            seeded = wait_for_js("document.cookie.includes('u04_remote=seeded')", "loopback cookie seeded")
            assert "error" not in seeded, seeded
            command("url", {"url": "about:identity"})

            def identity_state():
                result = command("execute/async", {
                    "script": """
                    const done = arguments[0];
                    const requestId = 987654321;
                    const receive = event => {
                        if (event.detail.name !== 'identityState' || event.detail.data.requestId !== requestId) return;
                        document.removeEventListener('WebUIMessage', receive);
                        done(event.detail.data);
                    };
                    document.addEventListener('WebUIMessage', receive);
                    ladybird.sendMessage('loadIdentity', {requestId});
                    """,
                    "args": [],
                })
                assert "configuration" in result, result
                return result

            ready = wait_for_js("!document.getElementById('identity-controls').disabled", "initial identity policy")
            assert "error" not in ready, ready
            state = identity_state()
            remote_policy = json.loads(json.dumps(state["configuration"]))
            target_profile = remote_policy["profiles"][0]
            target_profile["mode"] = "replace"
            target_profile["userAgent"] = "Ladybird-U04-Remote-Policy/1"
            remote_policy["defaultProfileId"] = target_profile["id"]
            remote_policy["tabOverrides"] = []
            remote_policy["windowOverrides"] = []
            override_policy = json.loads(json.dumps(remote_policy))
            override_policy["windowOverrides"] = [{"contextId": 999999, "action": "native"}]

            with records_lock:
                remote_paths = {"/policy", "/overrides", "/invalid", "/redirect", "/slow"}
                assert not [record for record in records if record["path"] in remote_paths], records
            initial_default = command("execute/sync", {"script": "return document.getElementById('default-profile').value;", "args": []})
            command("execute/sync", {"script": f"""
                document.getElementById('remote-policy-endpoint').value = {json.dumps(base_url + '/policy')};
                document.getElementById('remote-policy-endpoint').dispatchEvent(new Event('input', {{bubbles:true}}));
                document.getElementById('remote-policy-fetch').click();
            """, "args": []})
            ready = wait_for_js("document.getElementById('remote-policy-preview').textContent.includes('Review ready')", "valid preview")
            assert "error" not in ready, ready
            assert command("execute/sync", {"script": "return document.getElementById('default-profile').value;", "args": []}) == initial_default
            after_preview = identity_state()
            assert after_preview["revision"] == state["revision"] and after_preview["configuration"] == state["configuration"], after_preview
            with records_lock:
                policy_requests = [record for record in records if record["path"] == "/policy"]
            assert len(policy_requests) == 1 and policy_requests[0]["cookie"] is None, policy_requests

            command("execute/sync", {"script": f"""
                const input = document.getElementById('remote-policy-endpoint');
                input.value = {json.dumps(base_url + '/policy')};
                input.dispatchEvent(new Event('input', {{bubbles:true}}));
            """, "args": []})
            invalidated = wait_for_js("document.getElementById('remote-policy-apply').disabled && document.getElementById('remote-policy-preview').textContent === ''", "draft invalidates preview")
            assert "error" not in invalidated, invalidated
            command("execute/sync", {"script": "document.getElementById('remote-policy-fetch').click();", "args": []})
            second_preview = wait_for_js("document.getElementById('remote-policy-preview').textContent.includes('Review ready')", "refetched preview")
            assert "error" not in second_preview, second_preview

            command("execute/sync", {"script": "document.getElementById('remote-policy-apply').click();", "args": []})
            applied = wait_for_js("document.getElementById('status').textContent.includes('Applied the reviewed remote identity policy')", "explicit apply")
            assert "error" not in applied, applied
            new_default = command("execute/sync", {"script": "return document.getElementById('default-profile').value;", "args": []})
            assert new_default == f"profile:{target_profile['id']}", new_default
            applied_state = identity_state()
            applied_revision = applied_state["revision"]
            assert next(profile for profile in applied_state["configuration"]["profiles"] if profile["id"] == target_profile["id"])["userAgent"] == target_profile["userAgent"], applied_state

            command("url", {"url": base_url + "/identity-check"})
            with records_lock:
                identity_record = [record for record in records if record["path"] == "/identity-check"]
            assert len(identity_record) == 1 and identity_record[0]["userAgent"] == target_profile["userAgent"], identity_record
            assert command("execute/sync", {"script": "return navigator.userAgent;", "args": []}) == target_profile["userAgent"]

            # Invalid content, redirects, credential URLs, fragments and forbidden live overrides leave the active policy intact.
            for endpoint, expected in [
                (base_url + "/invalid", "valid native identity policy"),
                (base_url + "/redirect", "redirected"),
                (f"http://user:secret@127.0.0.1:{server.server_port}/policy", "credentials or a fragment"),
                (base_url + "/policy#fragment", "credentials or a fragment"),
                (base_url + "/overrides", "window or tab overrides"),
            ]:
                command("url", {"url": "about:identity"})
                ui_ready = wait_for_js("!document.getElementById('identity-controls').disabled", "identity UI ready")
                assert "error" not in ui_ready, ui_ready
                command("execute/sync", {"script": f"""
                    const input = document.getElementById('remote-policy-endpoint');
                    input.value = {json.dumps(endpoint)};
                    input.dispatchEvent(new Event('input', {{bubbles:true}}));
                    document.getElementById('remote-policy-fetch').click();
                """, "args": []})
                failed = wait_for_js("document.getElementById('status').classList.contains('error')", "remote rejection")
                assert "error" not in failed, failed
                status_text = command("execute/sync", {"script": "return document.getElementById('status').textContent;", "args": []})
                assert expected in status_text, {"endpoint": endpoint, "status": status_text}
                assert command("execute/sync", {"script": "return document.getElementById('default-profile').value;", "args": []}) == new_default
                unchanged = identity_state()
                assert unchanged["revision"] == applied_revision, unchanged
                assert next(profile for profile in unchanged["configuration"]["profiles"] if profile["id"] == target_profile["id"])["userAgent"] == target_profile["userAgent"], unchanged

            # Cancel a late response after the loopback server confirms that it received the request.
            command("execute/sync", {"script": f"""
                const input = document.getElementById('remote-policy-endpoint');
                input.value = {json.dumps(base_url + '/slow')};
                input.dispatchEvent(new Event('input', {{bubbles:true}}));
                document.getElementById('remote-policy-fetch').click();
            """, "args": []})
            assert slow_started.wait(EVENT_TIMEOUT_SECONDS), "slow endpoint was not fetched"
            command("execute/sync", {"script": f"""
                const input = document.getElementById('remote-policy-endpoint');
                input.value = {json.dumps(base_url + '/policy')};
                input.dispatchEvent(new Event('input', {{bubbles:true}}));
            """, "args": []})
            release_slow.set()
            assert slow_finished.wait(EVENT_TIMEOUT_SECONDS), "slow loopback response did not finish"
            cancelled = wait_for_js("document.getElementById('remote-policy-preview').textContent === ''", "cancelled late response")
            assert "error" not in cancelled, cancelled
            assert command("execute/sync", {"script": "return document.getElementById('default-profile').value;", "args": []}) == new_default
            unchanged = identity_state()
            assert unchanged["revision"] == applied_revision, unchanged

            helpers["request"](webdriver_port, "DELETE", f"/session/{session}")
            session = None
            process.terminate()
            process.wait(timeout=10)
            process = start_webdriver()
            session = helpers["create_session"](webdriver_port)
            command("url", {"url": "about:identity"})
            persisted = wait_for_js("!document.getElementById('identity-controls').disabled && document.getElementById('default-profile').value !== ''", "restarted identity policy")
            assert "error" not in persisted, persisted
            assert command("execute/sync", {"script": "return document.getElementById('default-profile').value;", "args": []}) == new_default
            assert command("execute/sync", {"script": "return document.getElementById('remote-policy-endpoint').value;", "args": []}) == ""
            with records_lock:
                policy_requests = [record for record in records if record["path"] == "/policy"]
                assert len(policy_requests) == 2 and all(record["cookie"] is None for record in policy_requests), records
            print("PASS: explicit remote policy review/apply, rejection, cancellation and same-profile restart")
        finally:
            release_slow.set()
            if session is not None:
                try:
                    helpers["request"](webdriver_port, "DELETE", f"/session/{session}")
                except OSError:
                    pass
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=5)
            server.shutdown()
            server.server_close()


def main():
    parser = argparse.ArgumentParser(description="Check manual remote identity policy review and apply")
    parser.add_argument("webdriver", type=Path)
    args = parser.parse_args()
    run_test(str(args.webdriver))


if __name__ == "__main__":
    main()
