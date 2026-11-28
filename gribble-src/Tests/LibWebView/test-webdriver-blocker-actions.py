#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

import argparse
import http.server
import json
import runpy
import struct
import subprocess
import tempfile
import threading
import zlib
from pathlib import Path

helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-delete-session.py")))


def png_bytes(width, height):
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)

    scanline = b"\0" + bytes((40, 110, 220, 255)) * width
    raw = scanline * height
    header = struct.pack(">IIBBBBB", width, height, 8, 6, 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", zlib.compress(raw)) + chunk(b"IEND", b"")


def run_test(webdriver_binary):
    requests = []
    image_body = png_bytes(2, 2)

    class Handler(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            requests.append(("GET", self.path, b""))
            if self.path == "/page":
                body = b"<!doctype html><meta charset=utf-8><title>Blocker action fixture</title><img id=probe src=/ads/pixel.png>"
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            if self.path == "/strict/page":
                body = b"<!doctype html><meta charset=utf-8><title>Strict-party fixture</title>"
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            if self.path == "/csp-page":
                body = b"<!doctype html><meta charset=utf-8><title>Author CSP fixture</title><img id=probe src=/ads/pixel.png>"
                self.send_response(200)
                self.send_header("Content-Security-Policy", "img-src 'none'")
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            if self.path == "/ads/pixel.png":
                self.send_response(200)
                self.send_header("Content-Type", "image/png")
                self.send_header("Content-Length", str(len(image_body)))
                self.end_headers()
                self.wfile.write(image_body)
                return
            if self.path == "/strict/probe.png":
                self.send_response(200)
                self.send_header("Content-Type", "image/png")
                self.send_header("Content-Length", str(len(image_body)))
                self.end_headers()
                self.wfile.write(image_body)
                return
            if self.path == "/ads/empty.js":
                response = b"window.emptyOriginalScriptRan = true;"
                self.send_response(200)
                self.send_header("Content-Type", "application/javascript")
                self.send_header("Content-Length", str(len(response)))
                self.end_headers()
                self.wfile.write(response)
                return
            if self.path == "/empty-xhr":
                response = b"original XHR body"
                self.send_response(200)
                self.send_header("Content-Type", "text/plain")
                self.send_header("Content-Length", str(len(response)))
                self.end_headers()
                self.wfile.write(response)
                return
            if self.path == "/empty-control":
                response = b"unfiltered control body"
                self.send_response(200)
                self.send_header("Content-Type", "text/plain")
                self.send_header("Content-Length", str(len(response)))
                self.end_headers()
                self.wfile.write(response)
                return
            if self.path == "/denyallow/probe":
                response = b"denyallow destination reached server"
                self.send_response(200)
                self.send_header("Content-Type", "text/plain")
                self.send_header("Content-Length", str(len(response)))
                self.end_headers()
                self.wfile.write(response)
                return
            if self.path == "/method-check":
                response = b"unfiltered GET reached server"
                self.send_response(200)
                self.send_header("Content-Type", "text/plain")
                self.send_header("Content-Length", str(len(response)))
                self.end_headers()
                self.wfile.write(response)
                return
            if self.path.startswith("/track"):
                response = b"GET rewrite reached server"
                self.send_response(200)
                self.send_header("Content-Type", "text/plain")
                self.send_header("Content-Length", str(len(response)))
                self.end_headers()
                self.wfile.write(response)
                return
            self.send_error(404)

        def do_POST(self):
            body = self.rfile.read(int(self.headers.get("Content-Length", "0")))
            requests.append(("POST", self.path, body))
            response = b"rewrite reached server"
            self.send_response(200)
            self.send_header("Content-Type", "text/plain")
            self.send_header("Content-Length", str(len(response)))
            self.end_headers()
            self.wfile.write(response)

        def do_PUT(self):
            self._record_method_request()

        def do_PATCH(self):
            self._record_method_request()

        def do_DELETE(self):
            self._record_method_request()

        def do_OPTIONS(self):
            self._record_method_request()

        def _record_method_request(self):
            body = self.rfile.read(int(self.headers.get("Content-Length", "0")))
            requests.append((self.command, self.path, body))
            response = b"method request reached server"
            self.send_response(200)
            self.send_header("Content-Type", "text/plain")
            self.send_header("Content-Length", str(len(response)))
            self.end_headers()
            self.wfile.write(response)

        def log_message(self, format, *args):
            pass

    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    base_url = f"http://127.0.0.1:{server.server_port}"

    cross_origin_requests = []

    class CrossOriginHandler(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            cross_origin_requests.append(self.path)
            self.send_response(200)
            self.send_header("Content-Type", "image/png")
            self.send_header("Content-Length", str(len(image_body)))
            self.end_headers()
            self.wfile.write(image_body)

        def log_message(self, format, *args):
            pass

    # 127.0.0.2 is another loopback address, allowing exact-host tests without
    # public DNS or external network access.
    cross_origin_server = http.server.ThreadingHTTPServer(("127.0.0.2", 0), CrossOriginHandler)
    threading.Thread(target=cross_origin_server.serve_forever, daemon=True).start()
    cross_origin_url = f"http://127.0.0.2:{cross_origin_server.server_port}/cors/target.png"
    strict_alias_url = f"http://127.0.0.2:{cross_origin_server.server_port}/strict/probe.png"
    redirect_filter = f"|{base_url}/ads/pixel.png|$image,redirect=1x1.gif"
    noop_redirect_filter = f"|{base_url}/ads/noop.js|$script,redirect=empty"
    safe_redirect_filters = f"{redirect_filter}\n{noop_redirect_filter}"

    with tempfile.TemporaryDirectory(prefix="ladybird-blocker-actions-") as directory:
        config = Path(directory) / "config"
        config.mkdir()
        (config / "Settings.json").write_text(
            json.dumps({"contentBlockers": {"enabled": True, "builtInLists": {"easyList": False}}})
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

            def set_filters(filters):
                command("url", {"url": "about:settings#blocking"})
                return command("execute/async", {
                    "script": """
                    const filters = arguments[0];
                    const done = arguments[1];
                    const receive = event => {
                        if (event.detail.name !== 'loadSettings') return;
                        if (event.detail.data.contentBlockers?.customFilters !== filters) return;
                        document.removeEventListener('WebUIMessage', receive);
                        done(event.detail.data.contentBlockers);
                    };
                    document.addEventListener('WebUIMessage', receive);
                    ladybird.sendMessage('setCustomContentBlockerFilters', filters);
                    ladybird.sendMessage('loadCurrentSettings');
                    """,
                    "args": [filters],
                })

            def set_site_enabled(enabled):
                command("url", {"url": "about:settings#blocking"})
                return command("execute/async", {
                    "script": """
                    const enabled = arguments[0];
                    const done = arguments[1];
                    const expected = enabled ? [] : ['127.0.0.1'];
                    const receive = event => {
                        if (event.detail.name !== 'loadSettings') return;
                        const sites = event.detail.data.contentBlockers?.disabledSites;
                        if (!sites || JSON.stringify([...sites].sort()) !== JSON.stringify(expected)) return;
                        document.removeEventListener('WebUIMessage', receive);
                        done(sites);
                    };
                    document.addEventListener('WebUIMessage', receive);
                    ladybird.sendMessage('setContentBlockerEnabledForSite', {site: '127.0.0.1', enabled});
                    ladybird.sendMessage('loadCurrentSettings');
                    """,
                    "args": [enabled],
                })

            def navigate_to_page():
                command("url", {"url": f"{base_url}/page"})
                return command("execute/async", {
                    "script": """
                    const done = arguments[0];
                    const started = Date.now();
                    const poll = () => {
                        const image = document.querySelector('#probe');
                        if (image?.complete) return done({width: image.naturalWidth, height: image.naturalHeight});
                        if (Date.now() - started > 10000) return done({timeout: true, href: location.href});
                        setTimeout(poll, 50);
                    };
                    poll();
                    """,
                    "args": [],
                })

            def pixel_request_count():
                return sum(path == "/ads/pixel.png" for _, path, _ in requests)

            command("timeouts", {"script": 15000})
            set_filters(safe_redirect_filters)
            before_redirect = pixel_request_count()
            redirected = navigate_to_page()
            assert redirected.get("width") == 1, f"Redirect resource MIME/body was not used: {redirected}"
            assert pixel_request_count() == before_redirect, f"Synthetic redirect reached the original image server: {requests}"
            script_loaded = command("execute/async", {
                "script": """
                const done = arguments[0];
                const script = document.createElement('script');
                script.src = '/ads/noop.js';
                script.onload = () => done({loaded: true});
                script.onerror = () => done({loaded: false});
                document.head.append(script);
                """,
                "args": [],
            })
            assert script_loaded.get("loaded") is True, f"Empty packaged JavaScript redirect did not load: {script_loaded}"
            assert not any(path == "/ads/noop.js" for _, path, _ in requests), requests

            # `$empty` is the block-only shorthand for the same reviewed zero-byte JavaScript resource.
            # Test both concrete URL patterns. The script path and XHR path are
            # distinct requests, so each needs its own matching rule.
            empty_rule = f"|{base_url}/ads/empty.js|$empty\n|{base_url}/empty-xhr|$empty"
            set_filters(empty_rule)
            command("url", {"url": f"{base_url}/page"})
            before_empty_script = sum(path == "/ads/empty.js" for _, path, _ in requests)
            empty_script = command("execute/async", {
                "script": """
                const done = arguments[0];
                window.emptyOriginalScriptRan = false;
                const script = document.createElement('script');
                script.src = '/ads/empty.js';
                script.onload = () => done({loaded: true, originalRan: window.emptyOriginalScriptRan});
                script.onerror = () => done({loaded: false, originalRan: window.emptyOriginalScriptRan});
                document.head.append(script);
                """,
                "args": [],
            })
            assert empty_script == {"loaded": True, "originalRan": False}, empty_script
            assert sum(path == "/ads/empty.js" for _, path, _ in requests) == before_empty_script, requests

            before_empty_xhr = sum(path == "/empty-xhr" for _, path, _ in requests)
            empty_xhr = command("execute/async", {
                "script": """
                const done = arguments[0];
                fetch('/empty-xhr', {cache: 'no-store'})
                    .then(async response => done({status: response.status, body: await response.text()}))
                    .catch(error => done({error: String(error)}));
                """,
                "args": [],
            })
            assert empty_xhr == {"status": 200, "body": ""}, empty_xhr
            assert sum(path == "/empty-xhr" for _, path, _ in requests) == before_empty_xhr, requests

            empty_control = command("execute/async", {
                "script": """
                const done = arguments[0];
                fetch('/empty-control', {cache: 'no-store'})
                    .then(async response => done({status: response.status, body: await response.text()}))
                    .catch(error => done({error: String(error)}));
                """,
                "args": [],
            })
            assert empty_control == {"status": 200, "body": "unfiltered control body"}, empty_control

            # Author CSP still governs requests that the blocker could redirect.
            set_filters(redirect_filter)
            before_csp = pixel_request_count()
            command("url", {"url": f"{base_url}/csp-page"})
            csp_image = command("execute/async", {
                "script": """
                const done = arguments[0];
                const image = document.querySelector('#probe');
                const started = Date.now();
                const poll = () => {
                    if (image?.complete) return done({width: image.naturalWidth, complete: image.complete});
                    if (Date.now() - started > 10000) return done({timeout: true});
                    setTimeout(poll, 50);
                };
                poll();
                """,
                "args": [],
            })
            assert csp_image.get("complete") and csp_image.get("width") == 0, f"Author CSP did not block redirected image: {csp_image}"
            assert pixel_request_count() == before_csp, f"CSP-blocked redirected image reached the server: {requests}"

            # A trusted synthetic body does not acquire CORS permission.
            cors_filter = f"|{cross_origin_url}|$xmlhttprequest,redirect=1x1.gif"
            set_filters(cors_filter)
            command("url", {"url": f"{base_url}/page"})
            cors_result = command("execute/async", {
                "script": """
                const [url, done] = arguments;
                fetch(url, {mode: 'cors'})
                    .then(() => done({outcome: 'resolved'}))
                    .catch(error => done({outcome: 'rejected', error: String(error)}));
                """,
                "args": [cross_origin_url],
            })
            assert cors_result.get("outcome") == "rejected", f"Cross-origin synthetic response incorrectly passed CORS: {cors_result}"
            assert cross_origin_requests == [], f"Cross-origin redirect unexpectedly hit its network target: {cross_origin_requests}"

            exception_filter = f"{redirect_filter}\n@@|{base_url}/ads/pixel.png|$image"
            set_filters(exception_filter)
            before_exception = pixel_request_count()
            excepted = navigate_to_page()
            assert excepted.get("width") == 2, f"Static exception did not restore the original network response: {excepted}"
            assert pixel_request_count() == before_exception + 1, requests

            set_filters(redirect_filter)
            set_site_enabled(False)
            before_site_bypass = pixel_request_count()
            disabled = navigate_to_page()
            assert disabled.get("width") == 2, f"Site-disabled request did not reach the server: {disabled}"
            assert pixel_request_count() == before_site_bypass + 1, requests
            set_site_enabled(True)

            redirect_rule_only = f"|{base_url}/ads/pixel.png|$image,redirect-rule=1x1.gif"
            set_filters(redirect_rule_only)
            before_redirect_rule = pixel_request_count()
            redirect_rule_result = navigate_to_page()
            assert redirect_rule_result.get("width") == 2, f"redirect-rule incorrectly redirected or blocked: {redirect_rule_result}"
            assert pixel_request_count() == before_redirect_rule + 1, requests

            # A redirect-rule resource applies when another matching filter blocks.
            # It reuses the same admitted inert pack and must not contact the origin.
            blocking_redirect_rule = (
                f"|{base_url}/ads/pixel.png|$image\n"
                f"|{base_url}/ads/pixel.png|$image,redirect-rule=1x1.gif"
            )
            set_filters(blocking_redirect_rule)
            before_blocking_redirect_rule = pixel_request_count()
            blocked_redirect_rule_result = navigate_to_page()
            assert blocked_redirect_rule_result.get("width") == 1, f"Blocking filter did not apply its redirect-rule resource: {blocked_redirect_rule_result}"
            assert pixel_request_count() == before_blocking_redirect_rule, f"Blocking redirect-rule reached the original image server: {requests}"

            rewrite_filter = f"|{base_url}/track^$removeparam=utm_source"
            set_filters(rewrite_filter)
            command("url", {"url": f"{base_url}/page"})
            get_rewrite_result = command("execute/async", {
                "script": """
                const done = arguments[0];
                (async () => {
                    const results = [];
                    for (const url of [
                        '/track?utm_source&id=1',
                        '/track?utm_source=&keep=2&flag#section',
                        '/track?source=x&keep=3&flag#section',
                    ]) {
                        const response = await fetch(url);
                        results.push({status: response.status, body: await response.text()});
                    }
                    done(results);
                })().catch(error => done({error: String(error)}));
                """,
                "args": [],
            })
            assert len(get_rewrite_result) == 3 and all(item.get("status") == 200 and item.get("body") == "GET rewrite reached server" for item in get_rewrite_result), get_rewrite_result
            rewritten_gets = [path for method, path, _ in requests if method == "GET" and path.startswith("/track?")]
            assert rewritten_gets == ["/track?id=1", "/track?keep=2&flag", "/track?source=x&keep=3&flag"], rewritten_gets

            regex_filter = f"|{base_url}/track^$removeparam=/^utm_source=ad.offer$/i"
            set_filters(regex_filter)
            command("url", {"url": f"{base_url}/page"})
            regex_result = command("execute/async", {
                "script": """
                const done = arguments[0];
                fetch('/track?UTM_SOURCE=ad%2Foffer&keep=&flag')
                    .then(async response => done({status: response.status, body: await response.text()}))
                    .catch(error => done({error: String(error)}));
                """,
                "args": [],
            })
            assert regex_result.get("status") == 200 and regex_result.get("body") == "GET rewrite reached server", regex_result
            rewritten_regex_gets = [path for method, path, _ in requests if method == "GET" and path.startswith("/track?")]
            assert rewritten_regex_gets[-1] == "/track?keep=&flag", rewritten_regex_gets

            remove_all_filter = f"|{base_url}/track^$xmlhttprequest,removeparam"
            set_filters(remove_all_filter)
            command("url", {"url": f"{base_url}/page"})
            before_remove_all = len(requests)
            remove_all_result = command("execute/async", {
                "script": """
                const done = arguments[0];
                (async () => {
                    const results = [];
                    for (const url of ['/track?a=1&flag&empty=#fragment', '/track?keep=2']) {
                        const response = await fetch(url);
                        results.push({status: response.status, body: await response.text()});
                    }
                    done(results);
                })().catch(error => done({error: String(error)}));
                """,
                "args": [],
            })
            assert all(item.get("status") == 200 and item.get("body") == "GET rewrite reached server" for item in remove_all_result), remove_all_result
            remove_all_gets = [(method, path) for method, path, _ in requests[before_remove_all:] if method == "GET" and path.startswith("/track")]
            assert remove_all_gets == [("GET", "/track"), ("GET", "/track")], remove_all_gets

            remove_all_post_filter = f"|{base_url}/track^$xmlhttprequest,removeparam,method=post"
            set_filters(remove_all_post_filter)
            command("url", {"url": f"{base_url}/page"})
            before_remove_all_post = len(requests)
            remove_all_post = command("execute/async", {
                "script": """
                const done = arguments[0];
                fetch('/track?a=1&flag', {method: 'POST', body: 'keep-post-body'})
                    .then(async response => done({status: response.status, body: await response.text()}))
                    .catch(error => done({error: String(error)}));
                """,
                "args": [],
            })
            assert remove_all_post.get("status") == 200 and remove_all_post.get("body") == "rewrite reached server", remove_all_post
            remove_all_post_requests = [(method, path, body) for method, path, body in requests[before_remove_all_post:] if method == "POST"]
            assert remove_all_post_requests == [("POST", "/track", b"keep-post-body")], remove_all_post_requests

            negated_removeparam_filter = f"|{base_url}/track^$xmlhttprequest,removeparam=~keep"
            set_filters(negated_removeparam_filter)
            command("url", {"url": f"{base_url}/page"})
            before_negated_get = len(requests)
            negated_get = command("execute/async", {
                "script": """
                const done = arguments[0];
                fetch('/track?keep=one&drop=two&keep=&%6beep=encoded&=empty')
                    .then(async response => done({status: response.status, body: await response.text()}))
                    .catch(error => done({error: String(error)}));
                """,
                "args": [],
            })
            assert negated_get.get("status") == 200 and negated_get.get("body") == "GET rewrite reached server", negated_get
            negated_get_requests = [(method, path) for method, path, _ in requests[before_negated_get:] if method == "GET" and path.startswith("/track")]
            assert negated_get_requests == [("GET", "/track?keep=one&keep=")], negated_get_requests

            before_negated_post = len(requests)
            negated_post = command("execute/async", {
                "script": """
                const done = arguments[0];
                fetch('/track?keep=one&drop=two', {method: 'POST', body: 'preserve-negated-post-body'})
                    .then(async response => done({status: response.status, body: await response.text()}))
                    .catch(error => done({error: String(error)}));
                """,
                "args": [],
            })
            assert negated_post.get("status") == 200 and negated_post.get("body") == "rewrite reached server", negated_post
            negated_post_requests = [(method, path, body) for method, path, body in requests[before_negated_post:] if method == "POST" and path.startswith("/track")]
            assert negated_post_requests == [("POST", "/track?keep=one", b"preserve-negated-post-body")], negated_post_requests

            negated_regex_filter = f"|{base_url}/track^$xmlhttprequest,removeparam=~/^utm_source=ad.offer$/i"
            set_filters(negated_regex_filter)
            command("url", {"url": f"{base_url}/page"})
            before_negated_regex_get = len(requests)
            negated_regex_get = command("execute/async", {
                "script": """
                const done = arguments[0];
                (async () => {
                    const matching = await fetch('/track?UTM_SOURCE=ad%2Foffer&tracking=1&keep=1');
                    const nonmatching = await fetch('/track?utm_source=other&keep=1');
                    done({
                        matching: {status: matching.status, body: await matching.text()},
                        nonmatching: {status: nonmatching.status, body: await nonmatching.text()},
                    });
                })().catch(error => done({error: String(error)}));
                """,
                "args": [],
            })
            assert negated_regex_get["matching"] == {"status": 200, "body": "GET rewrite reached server"}, negated_regex_get
            assert negated_regex_get["nonmatching"] == {"status": 200, "body": "GET rewrite reached server"}, negated_regex_get
            negated_regex_gets = [(method, path) for method, path, _ in requests[before_negated_regex_get:] if method == "GET" and path.startswith("/track")]
            assert negated_regex_gets == [
                ("GET", "/track?UTM_SOURCE=ad%2Foffer"),
                ("GET", "/track"),
            ], negated_regex_gets

            before_negated_regex_post = len(requests)
            negated_regex_post = command("execute/async", {
                "script": """
                const done = arguments[0];
                fetch('/track?utm_source=other&keep=1', {method: 'POST', body: 'preserve-negated-regex-post-body'})
                    .then(async response => done({status: response.status, body: await response.text()}))
                    .catch(error => done({error: String(error)}));
                """,
                "args": [],
            })
            assert negated_regex_post.get("status") == 200 and negated_regex_post.get("body") == "rewrite reached server", negated_regex_post
            negated_regex_post_requests = [(method, path, body) for method, path, body in requests[before_negated_regex_post:] if method == "POST" and path.startswith("/track")]
            assert negated_regex_post_requests == [("POST", "/track", b"preserve-negated-regex-post-body")], negated_regex_post_requests

            set_filters(rewrite_filter)
            command("url", {"url": f"{base_url}/page"})
            before_named_post = len(requests)
            fetch_result = command("execute/async", {
                "script": """
                const done = arguments[0];
                fetch('/track?utm_source=ad&id=1', {method: 'POST', body: 'preserve-this-body'})
                    .then(async response => done({status: response.status, body: await response.text()}))
                    .catch(error => done({error: String(error)}));
                """,
                "args": [],
            })
            assert fetch_result.get("status") == 200 and fetch_result.get("body") == "rewrite reached server", fetch_result
            rewritten_posts = [(path, body) for method, path, body in requests[before_named_post:] if method == "POST"]
            assert rewritten_posts == [("/track?id=1", b"preserve-this-body")], rewritten_posts

            # fetch() is classified as an XMLHttpRequest by the blocker, even
            # when the HTTP verb is not GET. Keep the resource-type constraint
            # aligned with the actual request classification under test.
            method_filter = f"|{base_url}/method-check|$xmlhttprequest,method=put|patch|delete|options"
            set_filters(method_filter)
            command("url", {"url": f"{base_url}/page"})
            method_results = command("execute/async", {
                "script": """
                const done = arguments[0];
                (async () => {
                    const results = {};
                    for (const method of ['PUT', 'PATCH', 'DELETE', 'OPTIONS']) {
                        try {
                            const response = await fetch('/method-check', {method});
                            results[method] = {status: response.status};
                        } catch (error) {
                            results[method] = {blocked: true};
                        }
                    }
                    const get = await fetch('/method-check');
                    results.GET = {status: get.status, body: await get.text()};
                    done(results);
                })().catch(error => done({error: String(error)}));
                """,
                "args": [],
            })
            assert all(method_results.get(method, {}).get("blocked") for method in ["PUT", "PATCH", "DELETE", "OPTIONS"]), method_results
            assert method_results.get("GET", {}).get("status") == 200, method_results
            method_requests = [(method, path, body) for method, path, body in requests if path == "/method-check"]
            assert method_requests == [("GET", "/method-check", b"")], method_requests

            named_exception_filters = (
                f"|{base_url}/track^$removeparam=utm_source\n"
                f"@@|{base_url}/track^$removeparam=utm_source\n"
                f"|{base_url}/track^$removeparam=fbclid"
            )
            set_filters(named_exception_filters)
            command("url", {"url": f"{base_url}/page"})
            named_exception_result = command("execute/async", {
                "script": """
                const done = arguments[0];
                fetch('/track?utm_source=ad&fbclid=1&keep=2')
                    .then(async response => done({status: response.status, body: await response.text()}))
                    .catch(error => done({error: String(error)}));
                """,
                "args": [],
            })
            assert named_exception_result.get("status") == 200, named_exception_result
            named_exception_gets = [path for method, path, _ in requests if method == "GET" and path.startswith("/track?")]
            assert named_exception_gets[-1] == "/track?utm_source=ad&keep=2", named_exception_gets

            all_exception_filters = (
                f"|{base_url}/track^$removeparam=utm_source\n"
                f"@@|{base_url}/track^$removeparam"
            )
            set_filters(all_exception_filters)
            command("url", {"url": f"{base_url}/page"})
            all_exception_result = command("execute/async", {
                "script": """
                const done = arguments[0];
                fetch('/track?utm_source=ad&keep=2')
                    .then(async response => done({status: response.status, body: await response.text()}))
                    .catch(error => done({error: String(error)}));
                """,
                "args": [],
            })
            assert all_exception_result.get("status") == 200, all_exception_result
            all_exception_gets = [path for method, path, _ in requests if method == "GET" and path.startswith("/track?")]
            assert all_exception_gets[-1] == "/track?utm_source=ad&keep=2", all_exception_gets

            # `$domain=` scopes by the initiating document; `$denyallow=` excludes
            # request destination hosts. The same request URL is blocked when its
            # destination is absent from the deny list and reaches the server when
            # its exact destination host is listed.
            denied_destination_filter = f"|{base_url}/denyallow/probe|$xmlhttprequest,domain=127.0.0.1,denyallow=other.test"
            set_filters(denied_destination_filter)
            command("url", {"url": f"{base_url}/page"})
            before_denyallow = sum(path == "/denyallow/probe" for _, path, _ in requests)
            denied_destination_result = command("execute/async", {
                "script": """
                const done = arguments[0];
                fetch('/denyallow/probe')
                    .then(() => done({outcome: 'resolved'}))
                    .catch(error => done({outcome: 'rejected', error: String(error)}));
                """,
                "args": [],
            })
            assert denied_destination_result.get("outcome") == "rejected", denied_destination_result
            assert sum(path == "/denyallow/probe" for _, path, _ in requests) == before_denyallow, requests

            allowed_destination_filter = f"|{base_url}/denyallow/probe|$xmlhttprequest,domain=127.0.0.1,denyallow=127.0.0.1"
            set_filters(allowed_destination_filter)
            command("url", {"url": f"{base_url}/page"})
            allowed_destination_result = command("execute/async", {
                "script": """
                const done = arguments[0];
                fetch('/denyallow/probe')
                    .then(async response => done({outcome: 'resolved', body: await response.text()}))
                    .catch(error => done({outcome: 'rejected', error: String(error)}));
                """,
                "args": [],
            })
            assert allowed_destination_result.get("outcome") == "resolved", allowed_destination_result
            assert allowed_destination_result.get("body") == "denyallow destination reached server", allowed_destination_result
            assert sum(path == "/denyallow/probe" for _, path, _ in requests) == before_denyallow + 1, requests

            wrong_source_filter = f"|{base_url}/denyallow/probe|$xmlhttprequest,domain=other.test,denyallow=other.test"
            set_filters(wrong_source_filter)
            command("url", {"url": f"{base_url}/page"})
            source_mismatch_result = command("execute/async", {
                "script": """
                const done = arguments[0];
                fetch('/denyallow/probe')
                    .then(async response => done({outcome: 'resolved', body: await response.text()}))
                    .catch(error => done({outcome: 'rejected', error: String(error)}));
                """,
                "args": [],
            })
            assert source_mismatch_result.get("outcome") == "resolved", source_mismatch_result
            assert sum(path == "/denyallow/probe" for _, path, _ in requests) == before_denyallow + 2, requests

            # Entity source terms derive an entity from the initiating document
            # hostname. The loopback IPv4 fixture host derives `127.*`, so the
            # positive entity rule blocks without a server hit and the negative
            # entity rule excludes that same request and reaches the local server.
            positive_entity_filter = f"|{base_url}/denyallow/probe|$xmlhttprequest,domain=127.*"
            set_filters(positive_entity_filter)
            command("url", {"url": f"{base_url}/page"})
            before_entity = sum(path == "/denyallow/probe" for _, path, _ in requests)
            positive_entity_result = command("execute/async", {
                "script": """
                const done = arguments[0];
                fetch('/denyallow/probe')
                    .then(() => done({outcome: 'resolved'}))
                    .catch(error => done({outcome: 'rejected', error: String(error)}));
                """,
                "args": [],
            })
            assert positive_entity_result.get("outcome") == "rejected", positive_entity_result
            assert sum(path == "/denyallow/probe" for _, path, _ in requests) == before_entity, requests

            negative_entity_filter = f"|{base_url}/denyallow/probe|$xmlhttprequest,domain=~127.*"
            set_filters(negative_entity_filter)
            command("url", {"url": f"{base_url}/page"})
            negative_entity_result = command("execute/async", {
                "script": """
                const done = arguments[0];
                fetch('/denyallow/probe')
                    .then(async response => done({outcome: 'resolved', body: await response.text()}))
                    .catch(error => done({outcome: 'rejected', error: String(error)}));
                """,
                "args": [],
            })
            assert negative_entity_result.get("outcome") == "resolved", negative_entity_result
            assert negative_entity_result.get("body") == "denyallow destination reached server", negative_entity_result
            assert sum(path == "/denyallow/probe" for _, path, _ in requests) == before_entity + 1, requests

            # `$to=` is destination-host scoped and does not inherit `domain=`'s
            # source-host meaning. The matching destination is blocked without a
            # server request; a negated destination entry leaves this host allowed.
            to_filter = f"|{base_url}/denyallow/probe|$xmlhttprequest,to=127.0.0.1"
            set_filters(to_filter)
            command("url", {"url": f"{base_url}/page"})
            before_to = sum(path == "/denyallow/probe" for _, path, _ in requests)
            to_blocked = command("execute/async", {
                "script": """
                const done = arguments[0];
                fetch('/denyallow/probe')
                    .then(() => done({outcome: 'resolved'}))
                    .catch(error => done({outcome: 'rejected', error: String(error)}));
                """,
                "args": [],
            })
            assert to_blocked.get("outcome") == "rejected", to_blocked
            assert sum(path == "/denyallow/probe" for _, path, _ in requests) == before_to, requests

            negated_to_filter = f"|{base_url}/denyallow/probe|$xmlhttprequest,to=~127.0.0.1"
            set_filters(negated_to_filter)
            command("url", {"url": f"{base_url}/page"})
            to_allowed = command("execute/async", {
                "script": """
                const done = arguments[0];
                fetch('/denyallow/probe')
                    .then(async response => done({outcome: 'resolved', body: await response.text()}))
                    .catch(error => done({outcome: 'rejected', error: String(error)}));
                """,
                "args": [],
            })
            assert to_allowed.get("outcome") == "resolved", to_allowed
            assert to_allowed.get("body") == "denyallow destination reached server", to_allowed
            assert sum(path == "/denyallow/probe" for _, path, _ in requests) == before_to + 1, requests

            # `$to=` and `$denyallow=` are independent conjunctive destination
            # tests. An included destination blocks unless the same host is in
            # denyallow; a source-domain mismatch still leaves the request alone.
            combined_to_block_filter = f"|{base_url}/denyallow/probe|$xmlhttprequest,domain=127.0.0.1,to=127.0.0.1|other.test,denyallow=other.test"
            set_filters(combined_to_block_filter)
            command("url", {"url": f"{base_url}/page"})
            before_combined = sum(path == "/denyallow/probe" for _, path, _ in requests)
            combined_blocked = command("execute/async", {
                "script": """
                const done = arguments[0];
                fetch('/denyallow/probe')
                    .then(() => done({outcome: 'resolved'}))
                    .catch(error => done({outcome: 'rejected', error: String(error)}));
                """,
                "args": [],
            })
            assert combined_blocked.get("outcome") == "rejected", combined_blocked
            assert sum(path == "/denyallow/probe" for _, path, _ in requests) == before_combined, requests

            combined_excluded_filter = f"|{base_url}/denyallow/probe|$xmlhttprequest,domain=127.0.0.1,to=127.0.0.1|other.test,denyallow=127.0.0.1"
            set_filters(combined_excluded_filter)
            command("url", {"url": f"{base_url}/page"})
            combined_excluded = command("execute/async", {
                "script": """
                const done = arguments[0];
                fetch('/denyallow/probe')
                    .then(async response => done({outcome: 'resolved', body: await response.text()}))
                    .catch(error => done({outcome: 'rejected', error: String(error)}));
                """,
                "args": [],
            })
            assert combined_excluded.get("outcome") == "resolved", combined_excluded
            assert combined_excluded.get("body") == "denyallow destination reached server", combined_excluded
            assert sum(path == "/denyallow/probe" for _, path, _ in requests) == before_combined + 1, requests

            combined_wrong_source_filter = f"|{base_url}/denyallow/probe|$xmlhttprequest,domain=other.test,to=127.0.0.1,denyallow=other.test"
            set_filters(combined_wrong_source_filter)
            command("url", {"url": f"{base_url}/page"})
            combined_source_mismatch = command("execute/async", {
                "script": """
                const done = arguments[0];
                fetch('/denyallow/probe')
                    .then(async response => done({outcome: 'resolved', body: await response.text()}))
                    .catch(error => done({outcome: 'rejected', error: String(error)}));
                """,
                "args": [],
            })
            assert combined_source_mismatch.get("outcome") == "resolved", combined_source_mismatch
            assert sum(path == "/denyallow/probe" for _, path, _ in requests) == before_combined + 2, requests

            # strict1p/strict3p use exact normalized host equality, independent
            # of port/scheme, and compose conjunctively with ordinary party bits.
            command("url", {"url": f"{base_url}/strict/page"})
            strict_same_host_filter = f"|{base_url}/strict/probe.png|$image,strict1p"
            set_filters(strict_same_host_filter)
            command("url", {"url": f"{base_url}/strict/page"})
            before_strict_same = sum(path == "/strict/probe.png" for _, path, _ in requests)
            same_host_blocked = command("execute/async", {
                "script": """
                const done = arguments[0];
                const image = new Image();
                image.onload = () => done({outcome: 'loaded'});
                image.onerror = () => done({outcome: 'blocked'});
                image.src = '/strict/probe.png';
                """,
                "args": [],
            })
            assert same_host_blocked.get("outcome") == "blocked", same_host_blocked
            assert sum(path == "/strict/probe.png" for _, path, _ in requests) == before_strict_same, requests

            # The alias is strict third-party even though it points at a local
            # server; the browser must not resolve or contact it on a match.
            strict_alias_filter = f"|{strict_alias_url}|$image,strict3p"
            set_filters(strict_alias_filter)
            command("url", {"url": f"{base_url}/strict/page"})
            before_strict_alias = len(cross_origin_requests)
            alias_blocked = command("execute/async", {
                "script": """
                const [url, done] = arguments;
                const image = new Image();
                image.onload = () => done({outcome: 'loaded'});
                image.onerror = () => done({outcome: 'blocked'});
                image.src = url;
                """,
                "args": [strict_alias_url],
            })
            assert alias_blocked.get("outcome") == "blocked", alias_blocked
            assert len(cross_origin_requests) == before_strict_alias, cross_origin_requests

            # strict1p must not treat a sibling loopback hostname as same-host;
            # the same request is allowed and reaches the controlled server.
            strict_alias_first_party_filter = f"|{strict_alias_url}|$image,strict-first-party"
            set_filters(strict_alias_first_party_filter)
            command("url", {"url": f"{base_url}/strict/page"})
            before_strict_allowed = len(cross_origin_requests)
            alias_allowed = command("execute/async", {
                "script": """
                const [url, done] = arguments;
                const image = new Image();
                image.onload = () => done({outcome: 'loaded'});
                image.onerror = () => done({outcome: 'blocked'});
                image.src = url;
                """,
                "args": [strict_alias_url],
            })
            assert alias_allowed.get("outcome") == "loaded", alias_allowed
            assert len(cross_origin_requests) == before_strict_allowed + 1, cross_origin_requests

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
            server.shutdown()
            server.server_close()
            cross_origin_server.shutdown()
            cross_origin_server.server_close()
        if process.returncode not in (0, -15):
            raise RuntimeError(f"WebDriver exited with status {process.returncode}")


def main():
    parser = argparse.ArgumentParser(description="Verify redirect resources and URL rewrites in headless Ladybird")
    parser.add_argument("webdriver_binary")
    args = parser.parse_args()
    run_test(args.webdriver_binary)


if __name__ == "__main__":
    main()
