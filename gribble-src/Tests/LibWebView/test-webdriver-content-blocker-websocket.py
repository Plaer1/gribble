#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

import argparse
import base64
import hashlib
import json
import runpy
import socket
import ssl
import subprocess
import tempfile
import threading
import time
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-delete-session.py")))


def run_test(webdriver_binary):
    websocket_requests = []
    secure_websocket_requests = []
    tls_handshakes = []
    http_requests = []
    requests_lock = threading.Lock()

    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def do_GET(self):
            if self.path == "/page":
                body = b"<!doctype html><meta charset=utf-8><title>WebSocket blocker fixture</title>"
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return

            if self.path.startswith("/worker-fetch") or self.path == "/worker-live-fetch":
                with requests_lock:
                    http_requests.append(self.path)
                body = b"worker fetch allowed"
                self.send_response(200)
                self.send_header("Content-Type", "text/plain")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return

            if self.headers.get("Upgrade", "").lower() != "websocket":
                self.send_error(400)
                return
            with requests_lock:
                (secure_websocket_requests if getattr(self.server, "is_secure", False) else websocket_requests).append(self.path)
            key = self.headers.get("Sec-WebSocket-Key")
            if not key:
                self.send_error(400)
                return
            accept = base64.b64encode(hashlib.sha1((key + "258EAFA5-E914-47DA-95CA-C5AB0DC85B11").encode()).digest()).decode()
            self.send_response(101, "Switching Protocols")
            self.send_header("Upgrade", "websocket")
            self.send_header("Connection", "Upgrade")
            self.send_header("Sec-WebSocket-Accept", accept)
            self.end_headers()
            self.close_connection = True

        def log_message(self, format, *args):
            pass

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    base_url = f"http://127.0.0.1:{server.server_port}"
    ws_base = f"ws://127.0.0.1:{server.server_port}"

    class TLSThreadingHTTPServer(ThreadingHTTPServer):
        def __init__(self, address, handler, context):
            self.context = context
            self.is_secure = True
            super().__init__(address, handler)

        def get_request(self):
            connection, address = super().get_request()
            try:
                connection = self.context.wrap_socket(connection, server_side=True)
            except ssl.SSLError:
                connection.close()
                raise
            with requests_lock:
                tls_handshakes.append(address)
            return connection, address

    with tempfile.TemporaryDirectory(prefix="ladybird-blocker-websocket-") as directory:
        certificate = Path(directory) / "wss-test-certificate.pem"
        private_key = Path(directory) / "wss-test-private-key.pem"
        subprocess.run([
            "openssl", "req", "-x509", "-newkey", "rsa:2048", "-nodes", "-days", "1",
            "-keyout", str(private_key), "-out", str(certificate), "-subj", "/CN=127.0.0.1",
            "-addext", "subjectAltName=IP:127.0.0.1", "-addext", "basicConstraints=critical,CA:TRUE",
            "-addext", "extendedKeyUsage=serverAuth",
        ], check=True, stdout=subprocess.DEVNULL, stderr=subprocess.DEVNULL)
        tls_context = ssl.SSLContext(ssl.PROTOCOL_TLS_SERVER)
        tls_context.load_cert_chain(certificate, private_key)
        tls_server = TLSThreadingHTTPServer(("127.0.0.1", 0), Handler, tls_context)
        threading.Thread(target=tls_server.serve_forever, daemon=True).start()
        wss_base = f"wss://127.0.0.1:{tls_server.server_port}"
        config = Path(directory) / "config"
        config.mkdir()
        (config / "Settings.json").write_text(json.dumps({"contentBlockers": {"enabled": True, "builtInLists": {"easyList": False}}}))
        port = helpers["unused_port"]()
        process = subprocess.Popen([webdriver_binary, "--headless", "-l", "127.0.0.1", "-p", str(port), "--profile-path", directory, "--certificate", str(certificate)])
        session = None
        try:
            helpers["wait_for_port"](port)
            session = helpers["create_session"](port)

            def command(path, body):
                status, payload, raw = helpers["request"](port, "POST", f"/session/{session}/{path}", body)
                assert status == 200, f"WebDriver {path} failed with HTTP {status}: {raw}"
                return payload["value"]

            def switch_window(handle):
                return command("window", {"handle": handle})

            def current_window_handle():
                status, payload, raw = helpers["request"](port, "GET", f"/session/{session}/window")
                assert status == 200, f"Could not read current WebDriver window: {raw}"
                return payload["value"]

            def create_tab():
                status, payload, raw = helpers["request"](port, "POST", f"/session/{session}/window/new", {"type": "tab"})
                assert status == 200, f"Could not create control tab: {raw}"
                return payload["value"]["handle"]

            command("timeouts", {"script": 15000})
            next_policy_request_id = 41000

            def set_policy(filters, rules):
                nonlocal next_policy_request_id
                next_policy_request_id += 1
                request_id = next_policy_request_id
                command("url", {"url": "about:settings#blocking"})
                result = command("execute/async", {
                    "script": """
                    const [filters, rules, requestId, done] = arguments;
                    let snapshot = null;
                    let receipt = null;
                    const finish = () => {
                        if (!snapshot || !receipt) return;
                        document.removeEventListener('WebUIMessage', onSettings);
                        document.removeEventListener('WebUIMessage', onResult);
                        done({snapshot, receipt});
                    };
                    const onSettings = event => {
                        if (event.detail.name !== 'loadSettings') return;
                        const state = event.detail.data.contentBlockers;
                        if (state?.customFilters === filters && state.dynamicRules === rules) {
                            snapshot = state;
                            finish();
                        }
                    };
                    const onResult = event => {
                        if (event.detail.name !== 'dynamicContentBlockingRulesResult') return;
                        const data = event.detail.data;
                        if (data.requestId === requestId && data.rules === rules) {
                            receipt = data;
                            finish();
                        }
                    };
                    document.addEventListener('WebUIMessage', onSettings);
                    document.addEventListener('WebUIMessage', onResult);
                    ladybird.sendMessage('setCustomContentBlockerFilters', filters);
                    ladybird.sendMessage('setDynamicContentBlockingRules', {requestId, rules});
                    ladybird.sendMessage('loadCurrentSettings');
                    """,
                    "args": [filters, rules, request_id],
                })
                assert result["receipt"].get("success") is True, f"Dynamic policy was rejected: {result['receipt']}"
                assert result["snapshot"].get("customFilters") == filters and result["snapshot"].get("dynamicRules") == rules, result
                command("url", {"url": f"{base_url}/page"})

            def set_site_enabled(enabled):
                command("url", {"url": "about:settings#blocking"})
                result = command("execute/async", {
                    "script": """
                    const [enabled, done] = arguments;
                    const expected = enabled ? [] : ['127.0.0.1'];
                    const receive = event => {
                        if (event.detail.name !== 'loadSettings') return;
                        const sites = event.detail.data.contentBlockers?.disabledSites;
                        if (!sites || JSON.stringify([...sites].sort()) !== JSON.stringify(expected)) return;
                        document.removeEventListener('WebUIMessage', receive);
                        done([...sites]);
                    };
                    document.addEventListener('WebUIMessage', receive);
                    ladybird.sendMessage('setContentBlockerEnabledForSite', {site: '127.0.0.1', enabled});
                    ladybird.sendMessage('loadCurrentSettings');
                    """,
                    "args": [enabled],
                })
                command("url", {"url": f"{base_url}/page"})
                return result

            social_settings_handle = None

            def set_social_embed_tag(tag, enabled, expect_accepted=True):
                nonlocal social_settings_handle
                return_handle = current_window_handle()
                if social_settings_handle is None:
                    social_settings_handle = create_tab()
                switch_window(social_settings_handle)
                command("url", {"url": "about:settings#blocking"})
                result = command("execute/async", {
                    "script": """
                    const [tag, enabled, done] = arguments;
                    const receive = event => {
                        if (event.detail.name !== 'contentBlockerSocialEmbedTagResult') return;
                        document.removeEventListener('WebUIMessage', receive);
                        done(event.detail.data);
                    };
                    document.addEventListener('WebUIMessage', receive);
                    ladybird.sendMessage('setContentBlockerSocialEmbedTag', {tag, enabled});
                    """,
                    "args": [tag, enabled],
                })
                assert result.get("accepted") is expect_accepted, f"Unexpected social embed setting result: {result}"
                switch_window(return_handle)
                return result

            def attempt(path, base=ws_base):
                return command("execute/async", {
                    "script": """
                    const [url, done] = arguments;
                    let finished = false;
                    const finish = value => {
                        if (finished) return;
                        finished = true;
                        clearTimeout(timer);
                        done(value);
                    };
                    const socket = new WebSocket(url);
                    socket.onopen = () => {
                        socket.close();
                        finish('open');
                    };
                    socket.onerror = () => finish('error');
                    socket.onclose = () => finish('closed');
                    const timer = setTimeout(() => {
                        try { socket.close(); } catch (_) { }
                        finish('timeout');
                    }, 8000);
                    """,
                    "args": [f"{base}{path}"],
                })

            def requests_snapshot():
                with requests_lock:
                    return list(websocket_requests)

            def http_requests_snapshot():
                with requests_lock:
                    return list(http_requests)

            def worker_operation(script, target_url):
                return command("execute/async", {
                    "script": """
                    const [workerScript, target, done] = arguments;
                    const worker = new Worker(URL.createObjectURL(new Blob([workerScript], {type: 'text/javascript'})));
                    const timer = setTimeout(() => { worker.terminate(); done('timeout'); }, 10000);
                    worker.onmessage = event => { clearTimeout(timer); worker.terminate(); done(event.data); };
                    worker.onerror = () => { clearTimeout(timer); worker.terminate(); done('error'); };
                    worker.postMessage(target);
                    """,
                    "args": [script, target_url],
                })

            def nested_worker_fetch(target_url):
                nested_script = """
                onmessage = async event => {
                    try {
                        const response = await fetch(event.data);
                        postMessage(`status:${response.status}`);
                    } catch (_) { postMessage('error'); }
                };
                """
                outer_script = f"""
                onmessage = event => {{
                    const nested = new Worker(URL.createObjectURL(new Blob([{json.dumps(nested_script)}], {{type:'text/javascript'}})));
                    nested.onmessage = result => postMessage(result.data);
                    nested.postMessage(event.data);
                }};
                """
                return worker_operation(outer_script, target_url)

            def persistent_worker_fetch(target_url):
                return command("execute/async", {
                    "script": """
                    const [target, done] = arguments;
                    const worker = window.__contentBlockerPersistentWorker;
                    if (!worker) { done('missing-worker'); return; }
                    const timer = setTimeout(() => done('timeout'), 10000);
                    worker.onmessage = event => { clearTimeout(timer); done(event.data); };
                    worker.postMessage(target);
                    """,
                    "args": [target_url],
                })

            def wait_for_persistent_worker_policy(target_url, expected):
                deadline = time.monotonic() + 10
                observed = []
                while time.monotonic() < deadline:
                    result = persistent_worker_fetch(target_url)
                    observed.append(result)
                    if result == expected:
                        return observed
                    time.sleep(0.1)
                raise AssertionError(f"Running worker did not reach policy result {expected!r}; observed {observed}")

            static_block = f"|{ws_base}/socket/static|$websocket"
            set_policy(static_block, "")
            set_site_enabled(True)
            before = requests_snapshot()
            assert attempt("/socket/static") in ("error", "closed"), "Static WebSocket block did not fail the connection"
            assert requests_snapshot() == before, f"Blocked static WebSocket reached the server: {requests_snapshot()}"

            static_exception = f"@@|{ws_base}/socket/static-exception|$websocket"
            set_policy(f"|{ws_base}/socket/static-exception|$websocket\n{static_exception}", "")
            before = requests_snapshot()
            assert attempt("/socket/static-exception") == "open", "Static WebSocket exception did not allow the connection"
            assert requests_snapshot() == before + ["/socket/static-exception"], requests_snapshot()

            # An explicit dynamic allow must bypass a matching static block.
            set_policy(static_block, "* * websocket allow\n")
            before = requests_snapshot()
            assert attempt("/socket/static") == "open", "Dynamic allow did not bypass the static WebSocket block"
            assert requests_snapshot() == before + ["/socket/static"], requests_snapshot()

            # Noop cancels dynamic inheritance but still evaluates the static filter.
            noop_filter = f"|{ws_base}/socket/noop|$websocket"
            set_policy(noop_filter, "* * websocket noop\n")
            before = requests_snapshot()
            assert attempt("/socket/noop") in ("error", "closed"), "Dynamic noop incorrectly bypassed static WebSocket filtering"
            assert requests_snapshot() == before, requests_snapshot()

            # Dynamic block takes precedence over a matching static exception.
            exception_filter = f"@@|{ws_base}/socket/dynamic-block|$websocket"
            set_policy(exception_filter, "* * websocket block\n")
            before = requests_snapshot()
            assert attempt("/socket/dynamic-block") in ("error", "closed"), "Dynamic WebSocket block lost to a static exception"
            assert requests_snapshot() == before, requests_snapshot()

            # The existing per-top-level-site disable setting bypasses both dynamic and static rules.
            set_policy(f"|{ws_base}/socket/site-disabled|$websocket", "* * websocket block\n")
            set_site_enabled(False)
            before = requests_snapshot()
            assert attempt("/socket/site-disabled") == "open", "Site-disabled WebSocket did not bypass blocking"
            assert requests_snapshot() == before + ["/socket/site-disabled"], requests_snapshot()
            set_site_enabled(True)

            # Dedicated-worker fetches use the browser-canonical top-level site context.
            worker_fetch_url = f"{base_url}/worker-fetch"
            set_policy(f"|{worker_fetch_url}|", "")
            before_http = http_requests_snapshot()
            assert worker_operation("onmessage = async e => { try { const r = await fetch(e.data); postMessage(`status:${r.status}`); } catch (_) { postMessage('error'); } };", worker_fetch_url) == "error"
            assert http_requests_snapshot() == before_http, "Blocked dedicated-worker fetch reached the server"
            set_site_enabled(False)
            before_http = http_requests_snapshot()
            assert worker_operation("onmessage = async e => { try { const r = await fetch(e.data); postMessage(`status:${r.status}`); } catch (_) { postMessage('error'); } };", worker_fetch_url) == "status:200"
            assert http_requests_snapshot() == before_http + ["/worker-fetch"], http_requests_snapshot()

            worker_socket_path = "/socket/worker-site-disabled"
            worker_socket_filter = f"|{ws_base}{worker_socket_path}|$websocket"
            set_policy(worker_socket_filter, "")
            set_site_enabled(True)
            before_ws = requests_snapshot()
            worker_socket_script = f"""
                onmessage = event => {{
                    const socket = new WebSocket(event.data);
                    socket.onopen = () => {{ socket.close(); postMessage('open'); }};
                    socket.onerror = () => postMessage('error');
                }};
            """
            assert worker_operation(worker_socket_script, f"{ws_base}{worker_socket_path}") == "error"
            assert requests_snapshot() == before_ws, "Blocked dedicated-worker WebSocket reached the server"
            set_site_enabled(False)
            before_ws = requests_snapshot()
            assert worker_operation(worker_socket_script, f"{ws_base}{worker_socket_path}") == "open"
            assert requests_snapshot() == before_ws + [worker_socket_path], requests_snapshot()

            # A profile-wide reviewed tag remains off until explicitly enabled, then
            # activates a tagged exception in a live worker only after its policy snapshot is accepted.
            tagged_worker_path = "/socket/tagged-worker"
            tagged_worker_filter = f"|{ws_base}{tagged_worker_path}|$websocket\n@@|{ws_base}{tagged_worker_path}|$websocket,tag=fb-embeds"
            set_policy(tagged_worker_filter, "")
            set_site_enabled(True)
            set_social_embed_tag("unreviewed-tag", True, expect_accepted=False)
            tagged_worker_script = """
                onmessage = event => {
                    const socket = new WebSocket(event.data);
                    socket.onopen = () => { socket.close(); postMessage('open'); };
                    socket.onerror = () => postMessage('error');
                };
                postMessage('ready');
            """
            command("url", {"url": f"{base_url}/page"})
            command("execute/async", {
                "script": """
                const [source, done] = arguments;
                const worker = window.__taggedPolicyWorker = new Worker(URL.createObjectURL(new Blob([source], {type:'text/javascript'})));
                const timer = setTimeout(() => done('timeout'), 10000);
                worker.onmessage = event => { if (event.data !== 'ready') return; clearTimeout(timer); done('ready'); };
                """,
                "args": [tagged_worker_script],
            })

            def persistent_worker_socket(target_url):
                return command("execute/async", {
                    "script": """
                    const [target, done] = arguments;
                    const worker = window.__taggedPolicyWorker;
                    if (!worker) { done('missing-worker'); return; }
                    const timer = setTimeout(() => done('timeout'), 8000);
                    worker.onmessage = event => { clearTimeout(timer); done(event.data); };
                    worker.postMessage(target);
                    """,
                    "args": [target_url],
                })

            def wait_for_worker_socket(target_url, expected):
                deadline = time.monotonic() + 10
                observed = []
                while time.monotonic() < deadline:
                    result = persistent_worker_socket(target_url)
                    observed.append(result)
                    if result == expected:
                        return observed
                    time.sleep(0.1)
                raise AssertionError(f"Running worker did not reach tagged policy result {expected!r}: {observed}")

            before_ws = requests_snapshot()
            assert persistent_worker_socket(f"{ws_base}{tagged_worker_path}") == "error", "Tagged allow exception was active by default"
            assert requests_snapshot() == before_ws, requests_snapshot()
            set_social_embed_tag("unreviewed-tag", True, expect_accepted=False)
            assert persistent_worker_socket(f"{ws_base}{tagged_worker_path}") == "error", "Unknown tag changed the current policy"
            assert requests_snapshot() == before_ws, requests_snapshot()
            set_social_embed_tag("fb-embeds", True)
            wait_for_worker_socket(f"{ws_base}{tagged_worker_path}", "open")
            before_ws = requests_snapshot()
            assert persistent_worker_socket(f"{ws_base}{tagged_worker_path}") == "open", "Accepted social tag did not update the live worker"
            assert requests_snapshot() == before_ws + [tagged_worker_path], "Tagged exception did not reach the server"
            set_social_embed_tag("fb-embeds", False)
            wait_for_worker_socket(f"{ws_base}{tagged_worker_path}", "error")
            before_ws = requests_snapshot()
            assert persistent_worker_socket(f"{ws_base}{tagged_worker_path}") == "error"
            assert requests_snapshot() == before_ws, "Disabled tagged exception still reached the server"

            # Shared workers never inherit a first owner's site exemption. If the runtime
            # implements SharedWorker, a site-disabled creator still must not authorize it.
            shared_socket_path = "/socket/shared-worker-site-disabled"
            shared_filter = f"|{ws_base}{shared_socket_path}|$websocket"
            set_policy(shared_filter, "")
            before_ws = requests_snapshot()
            shared_result = command("execute/async", {
                "script": """
                const [target, done] = arguments;
                if (typeof SharedWorker !== 'function') { done('unsupported'); return; }
                const source = `onconnect = event => { const port = event.ports[0]; port.onmessage = message => { const socket = new WebSocket(message.data); socket.onopen = () => { socket.close(); port.postMessage('open'); }; socket.onerror = () => port.postMessage('error'); }; };`;
                const worker = new SharedWorker(URL.createObjectURL(new Blob([source], {type:'text/javascript'})));
                worker.port.onmessage = event => { worker.port.close(); done(event.data); };
                worker.port.start();
                worker.port.postMessage(target);
                setTimeout(() => { worker.port.close(); done('timeout'); }, 10000);
                """,
                "args": [f"{ws_base}{shared_socket_path}"],
            })
            assert shared_result in ("error", "unsupported"), f"Shared worker inherited the creator's site exemption: {shared_result}"
            assert requests_snapshot() == before_ws, "Shared worker without an owner exemption reached the server"

            concurrent_shared_result = command("execute/async", {
                "script": """
                const done = arguments[arguments.length - 1];
                if (typeof SharedWorker !== 'function') { done('unsupported'); return; }
                const source = `let next = 0; onconnect = event => event.ports[0].postMessage(++next);`;
                const url = URL.createObjectURL(new Blob([source], {type:'text/javascript'}));
                const first = new SharedWorker(url, {name:'content-blocker-concurrent'});
                const second = new SharedWorker(url, {name:'content-blocker-concurrent'});
                const values = [null, null];
                const timeout = setTimeout(() => done({timeout:true, values}), 10000);
                const receive = (port, index) => {
                    port.onmessage = event => {
                        values[index] = event.data;
                        if (values.every(value => value !== null)) { clearTimeout(timeout); first.port.close(); second.port.close(); done(values); }
                    };
                    port.start();
                };
                receive(first.port, 0);
                receive(second.port, 1);
                """,
                "args": [],
            })
            assert concurrent_shared_result in ([1, 2], "unsupported"), f"Concurrent shared-worker owners were not connected after policy acceptance: {concurrent_shared_result}"

            # A worker already running observes browser policy changes, without being restarted.
            live_worker_script = """
                onmessage = async event => {
                    try {
                        const response = await fetch(event.data);
                        postMessage(`status:${response.status}`);
                    } catch (_) { postMessage('error'); }
                };
                postMessage('ready');
            """
            set_site_enabled(True)
            command("url", {"url": f"{base_url}/page"})
            ready = command("execute/async", {
                "script": """
                const [source, done] = arguments;
                const worker = window.__contentBlockerPersistentWorker = new Worker(URL.createObjectURL(new Blob([source], {type:'text/javascript'})));
                const timer = setTimeout(() => done('timeout'), 10000);
                worker.onmessage = event => { if (event.data !== 'ready') return; clearTimeout(timer); done('ready'); };
                """,
                "args": [live_worker_script],
            })
            assert ready == "ready", f"Persistent worker did not start: {ready}"
            main_handle = current_window_handle()
            control_handle = create_tab()
            switch_window(control_handle)
            live_worker_url = f"{base_url}/worker-live-fetch"
            set_policy(f"|{live_worker_url}|", "")
            switch_window(main_handle)
            wait_for_persistent_worker_policy(live_worker_url, "error")
            before_http = http_requests_snapshot()
            assert persistent_worker_fetch(live_worker_url) == "error", "Running worker did not retain the new blocker rules"
            assert http_requests_snapshot() == before_http, "Newly blocked running-worker fetch reached the server"

            switch_window(control_handle)
            set_policy("", "")
            switch_window(main_handle)
            before_http = http_requests_snapshot()
            wait_for_persistent_worker_policy(live_worker_url, "status:200")
            assert persistent_worker_fetch(live_worker_url) == "status:200", "Running worker did not retain the cleared blocker rules"
            assert http_requests_snapshot() == before_http + ["/worker-live-fetch", "/worker-live-fetch"], http_requests_snapshot()

            switch_window(control_handle)
            set_policy(f"|{live_worker_url}|", "")
            switch_window(main_handle)
            wait_for_persistent_worker_policy(live_worker_url, "error")
            before_http = http_requests_snapshot()
            assert persistent_worker_fetch(live_worker_url) == "error", "Running worker did not retain the installed blocker rules"
            assert http_requests_snapshot() == before_http, "Blocked running-worker request reached the server"

            # Site-only changes use the same acknowledged worker channel without rebuilding rules.
            switch_window(control_handle)
            set_site_enabled(False)
            switch_window(main_handle)
            before_http = http_requests_snapshot()
            wait_for_persistent_worker_policy(live_worker_url, "status:200")
            assert persistent_worker_fetch(live_worker_url) == "status:200", "Running worker did not receive the site-disable update"
            assert http_requests_snapshot() == before_http + ["/worker-live-fetch", "/worker-live-fetch"], http_requests_snapshot()

            switch_window(control_handle)
            set_site_enabled(True)
            switch_window(main_handle)
            wait_for_persistent_worker_policy(live_worker_url, "error")
            before_http = http_requests_snapshot()
            assert persistent_worker_fetch(live_worker_url) == "error", "Running worker did not receive the site re-enable update"
            assert http_requests_snapshot() == before_http, "Re-blocked worker request reached the server"

            # A nested dedicated worker inherits the same browser-validated root context.
            nested_url = f"{base_url}/worker-fetch?nested=1"
            set_policy(f"|{nested_url}|", "")
            set_site_enabled(False)
            before_http = http_requests_snapshot()
            assert nested_worker_fetch(nested_url) == "status:200"
            assert http_requests_snapshot() == before_http + ["/worker-fetch?nested=1"], http_requests_snapshot()
            set_site_enabled(True)

            # The WSS blocker check must run before TCP/TLS and the HTTP Upgrade handshake.
            secure_block_path = "/socket/wss-blocked"
            set_policy(f"|{wss_base}{secure_block_path}|$websocket", "")
            with requests_lock:
                before_handshakes = len(tls_handshakes)
                before_secure_requests = list(secure_websocket_requests)
            assert attempt(secure_block_path, wss_base) in ("error", "closed"), "Static WSS block did not fail the connection"
            with requests_lock:
                assert len(tls_handshakes) == before_handshakes, f"Blocked WSS reached TLS: {tls_handshakes}"
                assert secure_websocket_requests == before_secure_requests, f"Blocked WSS reached HTTP Upgrade: {secure_websocket_requests}"

            secure_exception_path = "/socket/wss-exception"
            set_policy(
                f"|{wss_base}{secure_exception_path}|$websocket\n@@|{wss_base}{secure_exception_path}|$websocket",
                "",
            )
            with requests_lock:
                before_handshakes = len(tls_handshakes)
                before_secure_requests = list(secure_websocket_requests)
            assert attempt(secure_exception_path, wss_base) == "open", "Static WSS exception did not complete the trusted TLS/WebSocket handshake"
            with requests_lock:
                assert len(tls_handshakes) == before_handshakes + 1, f"Allowed WSS did not make exactly one TLS connection: {tls_handshakes}"
                assert secure_websocket_requests == before_secure_requests + [secure_exception_path], f"Allowed WSS did not reach exactly one HTTP Upgrade: {secure_websocket_requests}"

            status, payload, raw = helpers["request"](port, "DELETE", f"/session/{session}")
            assert status == 200 and payload == {"value": None}, f"Delete Session failed: {raw}"
            session = None
        finally:
            if session is not None:
                try:
                    helpers["request"](port, "DELETE", f"/session/{session}")
                except OSError:
                    pass
            process.terminate()
            try:
                process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=5)
            tls_server.shutdown()
            tls_server.server_close()
            server.shutdown()
            server.server_close()


def main():
    parser = argparse.ArgumentParser(description="Exercise content-blocker enforcement on WebSocket handshakes")
    parser.add_argument("webdriver", type=Path, help="Path to the Ladybird WebDriver executable")
    args = parser.parse_args()
    run_test(str(args.webdriver))


if __name__ == "__main__":
    main()
