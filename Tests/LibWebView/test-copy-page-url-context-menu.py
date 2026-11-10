#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

import http.server
import os
import socket
import subprocess
import sys
import tempfile
import threading
from pathlib import Path
from urllib.parse import parse_qs, urlsplit


ONE_PIXEL_PNG = bytes.fromhex(
    "89504e470d0a1a0a0000000d49484452000000010000000108060000001f15c489"
    "0000000b49444154789c636000020000050001a5f645400000000049454e44ae426082"
)
CONTEXTS = (
    ("blank", "page"),
    ("selection", "page"),
    ("link", "page"),
    ("link", "link"),
    ("image", "page"),
    ("frame", "page"),
)


def page_body(context, run, port):
    link_url = f"/link-target?run={run}&different=1"
    image_url = f"http://127.0.0.1:{port}/image-target.png?run={run}&different=2"
    frame_url = f"http://localhost:{port}/frame-target?run={run}&different=3"
    target = ""
    setup = ""
    if context == "selection":
        target = '<p id="selection-target">Distinct selected text for the context menu.</p>'
        setup = """
            const range = document.createRange();
            range.selectNodeContents(document.getElementById('selection-target'));
            const selection = window.getSelection();
            selection.removeAllRanges();
            selection.addRange(range);
        """
    elif context == "link":
        target = f'<a id="link-target" href="{link_url}">Distinct link target</a>'
    elif context == "image":
        target = f'<img id="image-target" src="{image_url}" alt="Distinct image target">'
    elif context == "frame":
        target = f'<iframe id="child-frame" title="Cross-origin child frame" src="{frame_url}"></iframe>'
    return f"""<!doctype html>
<meta charset=utf-8>
<title>Copy Page URL {context} fixture</title>
<style>
    html, body {{ margin:0; width:100%; height:100%; }}
    #selection-target, #link-target, #image-target, #child-frame {{ position:fixed; left:20px; top:20px; }}
    #selection-target {{ width:340px; font:24px sans-serif; }}
    #link-target {{ display:block; width:320px; height:100px; padding:12px; font:24px sans-serif; }}
    #image-target {{ width:120px; height:100px; }}
    #child-frame {{ width:360px; height:220px; border:0; }}
</style>
<body>{target}<script>{setup}</script></body>""".encode()


class PageHandler(http.server.BaseHTTPRequestHandler):
    protocol_version = "HTTP/1.1"

    def respond(self, body, content_type="text/html; charset=utf-8"):
        encoded = body if isinstance(body, bytes) else body.encode()
        self.send_response(200)
        self.send_header("Content-Type", content_type)
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(encoded)))
        self.end_headers()
        self.wfile.write(encoded)

    def do_GET(self):
        with self.server.requests_lock:
            self.server.requests.append({"host": self.headers.get("Host", ""), "path": self.path, "accept": self.headers.get("Accept", "")})
        path = urlsplit(self.path).path
        query = parse_qs(urlsplit(self.path).query)
        run = query.get("run", [""])[0]
        if path == "/page":
            self.respond(page_body(query.get("context", ["blank"])[0], run, self.server.server_port))
        elif path == "/frame-target":
            run = parse_qs(urlsplit(self.path).query).get("run", [""])[0]
            self.respond(f"""<!doctype html><meta charset=utf-8><title>Frame target</title>
<style>html,body,a {{ margin:0;width:100%;height:100%;display:block; }}</style>
<a href='/link-target?run={run}&different=4'>Cross-origin frame link target</a>""")
        elif path == "/link-target":
            self.respond("<!doctype html><meta charset=utf-8><title>Link target</title>")
        elif path == "/image-target.png":
            self.respond(ONE_PIXEL_PNG, "image/png")
        else:
            self.send_error(404)

    def log_message(self, format, *args):
        pass


class IPv6LoopbackServer(http.server.ThreadingHTTPServer):
    address_family = socket.AF_INET6

    def server_bind(self):
        self.socket.setsockopt(socket.IPPROTO_IPV6, socket.IPV6_V6ONLY, 1)
        super().server_bind()


def start_servers():
    requests = []
    requests_lock = threading.Lock()
    ipv4 = http.server.ThreadingHTTPServer(("127.0.0.1", 0), PageHandler)
    ipv4.daemon_threads = True
    ipv4.requests = requests
    ipv4.requests_lock = requests_lock
    port = ipv4.server_port
    ipv6 = IPv6LoopbackServer(("::1", port), PageHandler)
    ipv6.daemon_threads = True
    ipv6.requests = requests
    ipv6.requests_lock = requests_lock
    for server in (ipv4, ipv6):
        threading.Thread(target=server.serve_forever, daemon=True).start()
    return ipv4, ipv6, requests, requests_lock, port


def run_case(browser_harness, requests, requests_lock, port, index, context, action):
    run = f"c01-{index}"
    page_url = f"http://127.0.0.1:{port}/page?context={context}&run={run}#top-level-fragment"
    link_url = f"http://127.0.0.1:{port}/link-target?run={run}&different=1"
    expected = link_url if action == "link" else page_url
    with tempfile.TemporaryDirectory(prefix=f"ladybird-copy-page-url-{context}-") as temporary_directory:
        profile = Path(temporary_directory) / "profile"
        profile.mkdir()
        environment = os.environ.copy()
        environment["QT_QPA_PLATFORM"] = os.environ.get("LADYBIRD_COPY_PAGE_QPA_PLATFORM", "offscreen")
        environment["LADYBIRD_COPY_PAGE_URL"] = page_url
        environment["LADYBIRD_COPY_PAGE_URL_CONTEXT"] = context
        environment["LADYBIRD_COPY_PAGE_URL_ACTION"] = action
        environment["LADYBIRD_COPY_EXPECTED_CLIPBOARD"] = expected
        process = subprocess.run(
            [browser_harness, f"--profile-path={profile}"],
            env=environment,
            capture_output=True,
            text=True,
            timeout=90,
        )
        if process.stdout:
            print(process.stdout, end="")
        if process.stderr:
            print(process.stderr, file=sys.stderr, end="")
        assert process.returncode == 0, f"{context}/{action} clipboard fixture exited {process.returncode}"
        assert f"PASS: actual '{context}' context menu '{action}' copied:" in process.stdout

    with requests_lock:
        case_requests = [request for request in requests if f"run={run}" in request["path"]]
    assert any(request["path"].startswith(f"/page?context={context}") for request in case_requests), f"Top-level page did not load: {case_requests}"
    link_requests = [request for request in case_requests if urlsplit(request["path"]).path == "/link-target"]
    image_requests = [request for request in case_requests if urlsplit(request["path"]).path == "/image-target.png"]
    frame_requests = [request for request in case_requests if urlsplit(request["path"]).path == "/frame-target"]
    assert not link_requests, f"Copying unexpectedly navigated to the link target: {link_requests}"
    assert len(image_requests) == (1 if context == "image" else 0), f"Image target was navigated or failed to load exactly once: {image_requests}"
    assert len(frame_requests) == (1 if context == "frame" else 0), f"Cross-origin child target was navigated or failed to load exactly once: {frame_requests}"
    print(f"PASS: {context}/{action} used only the expected loopback target requests")


def main():
    if len(sys.argv) != 2:
        raise SystemExit(f"Usage: {Path(sys.argv[0]).name} TEST_COPY_PAGE_URL_CONTEXT_MENU")

    browser_harness = sys.argv[1]
    ipv4, ipv6, requests, requests_lock, port = start_servers()
    try:
        for index, (context, action) in enumerate(CONTEXTS, start=1):
            run_case(browser_harness, requests, requests_lock, port, index, context, action)
        platform = os.environ.get("LADYBIRD_COPY_PAGE_QPA_PLATFORM", "offscreen")
        print(f"PASS: all six isolated context cases used Qt platform {platform}")
    finally:
        for server in (ipv4, ipv6):
            server.shutdown()
            server.server_close()


if __name__ == "__main__":
    main()
