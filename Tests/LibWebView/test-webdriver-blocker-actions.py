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

    cross_origin_server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), CrossOriginHandler)
    threading.Thread(target=cross_origin_server.serve_forever, daemon=True).start()
    cross_origin_url = f"http://127.0.0.1:{cross_origin_server.server_port}/cors/target.png"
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

            rewrite_filter = f"|{base_url}/track^$removeparam=utm_source"
            set_filters(rewrite_filter)
            command("url", {"url": f"{base_url}/page"})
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
            rewritten_posts = [(path, body) for method, path, body in requests if method == "POST"]
            assert rewritten_posts == [("/track?id=1", b"preserve-this-body")], rewritten_posts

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
