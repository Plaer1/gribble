#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

import http.server
import importlib
import json
import os
import runpy
import sys
import tempfile
import threading
import time

from pathlib import Path

network = importlib.import_module("test-webdriver-bidi")
helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-delete-session.py")))
request = helpers["request"]
hits = []
release_downloads = threading.Event()
release_stall = threading.Event()
mutable_rule = b"||127.0.0.1^*/ads/pixel.png$image\n||127.0.0.1^*/worker-script.js|$script\n||replace.example^$replace=/before/after/\n"
payload_overrides = {}
hold_batch_source = threading.Event()
batch_source_entered = threading.Event()
release_batch_source = threading.Event()
status_overrides = {}


class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        hits.append(self.path)
        if self.path == "/favicon.ico":
            self.send_error(404)
            return
        if self.path.partition("?")[0] in ("/page", "/intercept"):
            self.send_response(200)
            self.send_header("Content-Type", "text/html")
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(b"<!doctype html><body><img id=probe src='/ads/pixel.png'>")
            return
        if self.path.split("?", 1)[0] == "/ads/pixel.png":
            image = b"\x89PNG\r\n\x1a\n"
            self.send_response(200)
            self.send_header("Content-Type", "image/png")
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(image)))
            self.end_headers()
            self.wfile.write(image)
            return
        if self.path == "/worker-script.js":
            body = b"postMessage('imported')"
            self.send_response(200)
            self.send_header("Content-Type", "text/javascript")
            self.send_header("Cache-Control", "no-store")
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)
            return
        if self.path == "/external.js":
            self.send_response(200)
            self.send_header("Content-Type", "text/javascript")
            self.end_headers()
            self.wfile.write(b"document.body.append('external')")
            return
        if self.path.partition("?")[0] == "/policy/import.js":
            self.send_response(200)
            self.send_header("Content-Type", "text/javascript")
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            return
        if self.path.partition("?")[0] == "/policy/worker.js":
            self.send_response(200)
            self.send_header("Content-Type", "text/javascript")
            self.end_headers()
            self.wfile.write(
                b"""importScripts("/policy/import.js?version=2");
                self.addEventListener("fetch", event => {
                    if (new URL(event.request.url).pathname === "/policy/forward") {
                        event.respondWith(fetch(event.request).then(response =>
                            response.headers.has("Content-Security-Policy") ? new Response("already filtered") : response
                        ));
                    } else if (event.request.mode === "navigate") {
                        const html = "<!doctype html><body>worker<script>document.body.append('inline')</script>";
                        event.respondWith(new Response(html, { headers: { "Content-Type": "text/html" } }));
                    }
                });"""
            )
            return
        if self.path.startswith("/policy/"):
            self.send_response(200)
            self.send_header("Content-Type", "text/html")
            self.send_header("Cache-Control", "no-store")
            if self.path == "/policy/combined":
                self.send_header("Content-Security-Policy", "script-src 'self'")
            self.end_headers()
            self.wfile.write(
                b"<!doctype html><body>loaded<script>document.body.append('inline')</script>"
                b"<script src='/external.js'></script>"
            )
            if self.path == "/policy/main":
                self.wfile.write(b"<iframe src='/policy/frame'></iframe>")
            return
        if self.path.startswith("/source/"):
            content_type, body = {
                "image": ("image/svg+xml", b"<svg xmlns='http://www.w3.org/2000/svg'/>"),
                "frame": ("text/html", b"<!doctype html>"),
                "worker": ("text/javascript", b"postMessage('running')"),
                "nested-worker": ("text/javascript", b"postMessage('running')"),
                "shared-worker": ("text/javascript", b"onconnect = event => event.ports[0].postMessage('running')"),
            }[self.path.split("/")[3]]
            self.send_response(200)
            self.send_header("Content-Type", content_type)
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)
            return
        if self.path == "/before-stall":
            release_downloads.wait()
        if self.path == "/stall":
            self.send_response(200)
            self.send_header("Content-Length", "5")
            self.end_headers()
            self.wfile.write(b"!")
            self.wfile.flush()
            release_stall.wait()
            return
        if self.path in ("/mutable", "/empty", "/partial"):
            if self.path == "/empty" and hold_batch_source.is_set():
                batch_source_entered.set()
                release_batch_source.wait(timeout=10)
            payload = payload_overrides.get(self.path, mutable_rule if self.path == "/mutable" else b"!list")
            self.send_response(status_overrides.get(self.path, 200))
            self.send_header("Content-Type", "text/plain")
            self.send_header("Content-Length", str(len(payload)))
            self.end_headers()
            self.wfile.write(payload)
            return
        status = int(self.path.rsplit("/", 1)[1]) if self.path.startswith("/redirect/") else 302
        self.send_response(200 if self.path in ("/list", "/before-stall", "/after-stall") else status)
        if self.path != "/missing":
            self.send_header(
                "Location",
                "file:///not-a-filter-list"
                if self.path == "/unsafe"
                else f"http://user:pass@127.0.0.1:{self.server.server_port}/list"
                if self.path == "/credentials"
                else "../list"
                if self.path.startswith("/redirect/")
                else "/loop",
            )
        self.send_header("Content-Length", "5")
        self.end_headers()
        self.wfile.write(b"!list")

    def log_message(self, format, *args):
        pass


with tempfile.TemporaryDirectory() as directory:
    profile = Path(directory)
    (profile / "config").mkdir()
    (profile / "config" / "Settings.json").write_text(
        json.dumps(
            {
                # External list updates can race the fixture and block loopback requests from opaque frames.
                "backgroundNetworking": {"features": {"contentBlockerSubscriptionUpdates": False}},
                "contentBlockers": {"enabled": True, "builtInLists": {"easyList": False}},
            }
        )
    )
    server = helpers["LocalHTTPServer"](("127.0.0.1", 0), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    process, port = helpers["launch_webdriver"](
        sys.argv[1],
        "--headless",
        "--profile-path",
        directory,
        env={**os.environ, "LADYBIRD_CONTENT_BLOCKER_LIST_UPDATE_TIMEOUT_MS": "5000"},
    )
    session = None
    try:
        status, payload, raw = request(
            port,
            "POST",
            "/session",
            {"capabilities": {"alwaysMatch": {"ladybird:headless": True, "webSocketUrl": True}}},
        )
        assert status == 200, raw
        session = payload["value"]["sessionId"]
        websocket_url = payload["value"]["capabilities"]["webSocketUrl"]

        def command(path, body):
            status, payload, raw = request(port, "POST", f"/session/{session}/{path}", body)
            assert status == 200, raw
            return payload["value"]

        def settings(name="loadCurrentSettings", data=None, wait_for_idle=True):
            return command(
                "execute/async",
                {
                    "script": """
                const [name, data, waitForIdle, done] = arguments;
                const receive = event => {
                    if (event.detail.name !== 'loadSettings') return;
                    // Wait for the requested full snapshot rather than a partial broadcast.
                    if (!Object.hasOwn(event.detail.data, 'firstRunComplete')) return;
                    // Custom rules are published asynchronously to each renderer, independently of list downloads.
                    const blockers = event.detail.data.contentBlockers;
                    const applyingFilters = name === 'setCustomContentBlockerFilters'
                        && (blockers.customFilters !== data || blockers.proceduralCosmeticsStatus === 'updating');
                    if (waitForIdle && (event.detail.data.contentBlockerListUpdateInProgress || applyingFilters)) {
                        setTimeout(() => ladybird.sendMessage('loadCurrentSettings'), 50);
                        return;
                    }
                    document.removeEventListener('WebUIMessage', receive);
                    done(event.detail.data);
                };
                document.addEventListener('WebUIMessage', receive);
                ladybird.sendMessage(name, data);
                if (name !== 'loadCurrentSettings') ladybird.sendMessage('loadCurrentSettings');
            """,
                    "args": [name, data, wait_for_idle],
                },
            )

        command("timeouts", {"script": 60000})
        status, payload, raw = request(port, "GET", f"/session/{session}/window")
        assert status == 200, raw
        settings_window = payload["value"]
        command("window", {"handle": settings_window})
        command("url", {"url": "about:about"})
        command("url", {"url": "about:settings"})
        settings()
        command("back", {})
        assert command("execute/sync", {"script": "return location.href", "args": []}) == "about:about"
        command("url", {"url": "about:settings#blocking"})
        state = settings()

        # Manual batch refreshes must also stay on the local fixture regardless of catalog defaults.
        for identifier, enabled in state["contentBlockers"]["builtInLists"].items():
            if enabled:
                settings("setContentBlockerListEnabled", {"identifier": identifier, "enabled": False})
        assert not any(settings()["contentBlockers"]["builtInLists"].values())
        # With only the settings WebContent client live, queue a policy change
        # immediately after importing. The in-flight candidate must be rejected
        # against the new revision, without writing its cache or settings row.
        lists_directory = profile / "data" / "ContentBlocking" / "Lists"
        lists_directory.mkdir(parents=True, exist_ok=True)
        state_before_stale_candidate = settings()
        filenames_before_stale_candidate = {path.name for path in lists_directory.glob("*.txt")}
        stale_candidate_result = command("execute/async", {
            "script": """
                const done = arguments[0];
                const receive = event => {
                    if (event.detail.name !== 'contentBlockerResult' || event.detail.data.operation !== 'import') return;
                    document.removeEventListener('WebUIMessage', receive);
                    done(event.detail.data.message);
                };
                document.addEventListener('WebUIMessage', receive);
                ladybird.sendMessage('importLocalContentBlockerList', {
                    name: 'stale-candidate.txt',
                    contents: '||127.0.0.1^*/ads/stale-candidate.png$image\\n',
                });
                ladybird.sendMessage('setCustomContentBlockerFilters', '! changed during candidate validation\\n');
            """,
            "args": [],
        })
        assert "settings changed during candidate validation" in stale_candidate_result, stale_candidate_result
        state_after_stale_candidate = settings()
        assert state_after_stale_candidate["contentBlockerLists"] == state_before_stale_candidate["contentBlockerLists"]
        assert not any(item["name"] == "stale-candidate.txt" for item in state_after_stale_candidate["contentBlockerLists"])
        assert {path.name for path in lists_directory.glob("*.txt")} == filenames_before_stale_candidate
        command("execute/sync", {"script": "ladybird.sendMessage('setCustomContentBlockerFilters', ''); return true", "args": []})
        state = settings()

        page_window = command("window/new", {"type": "tab"})["handle"]
        command("window", {"handle": page_window})
        command("url", {"url": f"http://127.0.0.1:{server.server_port}/page"})
        command(
            "execute/sync",
            {
                "script": """
                window.popup = window.open('about:blank');
                for (const page of [window, popup]) {
                    const advertisement = page.document.createElement('div');
                    advertisement.className = 'advertisement';
                    page.document.body.append(advertisement);
                }
            """,
                "args": [],
            },
        )
        command("window", {"handle": settings_window})
        command("url", {"url": "about:about"})
        command("url", {"url": "about:settings#privacy"})
        settings()
        command("back", {})
        assert command("execute/sync", {"script": "return location.href", "args": []}) == "about:about"
        command("url", {"url": "about:settings#blocking"})
        state = settings()
        assert command(
            "execute/sync",
            {
                "script": """
                const tab = document.querySelector('[aria-selected="true"]');
                const panel = document.querySelector('#tab-blocking');
                const lists = panel.querySelector('#content-blocker-lists');
                const heading = panel.querySelector('.list-section .list-heading');
                const details = lists.querySelector('.item-name .description');
                const form = panel.querySelector('#add-filter-list-form');
                return location.hash === '#blocking' && tab.textContent.trim() === 'Content blocking'
                    && heading.getBoundingClientRect().left === lists.getBoundingClientRect().left
                    && getComputedStyle(details).fontSize === '12px' && !details.textContent.includes('easylist.to')
                    && form.hidden
                    && ['label', 'summary', 'textarea'].every(selector =>
                        getComputedStyle(panel.querySelector(selector)).fontSize === getComputedStyle(panel).fontSize);
            """,
                "args": [],
            },
        )
        for enabled in (False, True):
            settings("setServicesNetworkAccessEnabled", enabled)
            assert command(
                "execute/sync",
                {
                    "script": """
                    const toggle = document.querySelector('#filter-list-updates');
                    const label = document.querySelector('label[for="filter-list-updates"]');
                    return toggle.disabled === !arguments[0]
                        && getComputedStyle(label).opacity === (arguments[0] ? '1' : '0.5')
                        && getComputedStyle(toggle).opacity === '1';
                """,
                    "args": [enabled],
                },
            )
        for rules, display in [("##.advertisement", "none"), ("", "block")]:
            settings("setCustomContentBlockerFilters", rules)
            command("window", {"handle": page_window})
            assert command(
                "execute/sync",
                {
                    "script": "return [window, popup].map(page => page.getComputedStyle(page.document.querySelector('.advertisement')).display)",
                    "args": [],
                },
            ) == [display, display]
            command("window", {"handle": settings_window})
        command("window", {"handle": page_window})
        command("execute/sync", {"script": "popup.close()", "args": []})
        command("window", {"handle": settings_window})
        settings("setCustomContentBlockerFilters", "/page$removeparam=ref_campaign\n/page?blocked$xhr")
        command("window", {"handle": page_window})
        command("url", {"url": f"http://127.0.0.1:{server.server_port}/page?ref_campaign=x&a=1#section"})
        assert "/page?a=1" in hits and "/page?ref_campaign=x&a=1" not in hits
        assert (
            command("execute/sync", {"script": "return location.search + location.hash", "args": []}) == "?a=1#section"
        )
        bidi = network.BiDiConnection(websocket_url)
        try:
            origin = f"http://127.0.0.1:{server.server_port}"
            start = origin + "/intercept"
            contexts = bidi.command("browsingContext.getTree", {})["contexts"]
            context = next(item["context"] for item in contexts if item["url"].startswith(origin))
            bidi.command("session.subscribe", {"events": ["network.beforeRequestSent", "network.responseCompleted"]})
            intercept = bidi.command(
                "network.addIntercept",
                {"phases": ["beforeRequestSent"], "urlPatterns": [{"type": "string", "pattern": start}]},
            )["intercept"]
            for query in ["blocked", "ref_campaign=x&blocked"]:
                pending = network.send_fetch(bidi, context, start)
                event = network.intercepted_event(bidi, "network.beforeRequestSent", start)
                target = "/page?" + query
                bidi.command(
                    "network.continueRequest", {"request": event["request"]["request"], "url": origin + target}
                )
                result = bidi.response(pending)
                assert result["result"]["type"] == "exception", result
                assert target not in hits and "/page?blocked" not in hits, hits
            pending = bidi.send("browsingContext.navigate", {"context": context, "url": start, "wait": "complete"})
            event = network.intercepted_event(bidi, "network.beforeRequestSent", start)
            target = "/page?ref_campaign=x&navigation=1"
            bidi.command("network.continueRequest", {"request": event["request"]["request"], "url": origin + target})
            assert bidi.response(pending)["type"] == "success"
            assert target not in hits and "/page?navigation=1" in hits, hits
            assert bidi.evaluate(context, "location.search")["result"]["value"] == "?navigation=1"
            completed = bidi.event("network.responseCompleted")
            while completed["request"]["request"] != event["request"]["request"]:
                completed = bidi.event("network.responseCompleted")
            assert completed["request"]["url"] == origin + "/page?navigation=1", completed
            pending = network.send_fetch(bidi, context, start)
            event = network.intercepted_event(bidi, "network.beforeRequestSent", start)
            command("window", {"handle": settings_window})
            settings("setCustomContentBlockerFilters", "/intercept$xhr")
            bidi.command("network.continueRequest", {"request": event["request"]["request"]})
            result = bidi.response(pending)
            assert result["result"]["type"] == "exception", result
            assert "/intercept" not in hits, hits
            bidi.command("network.removeIntercept", {"intercept": intercept})
        finally:
            bidi.close()
        command("window", {"handle": settings_window})
        settings(
            "setCustomContentBlockerFilters",
            "/policy/blocked.js$script,redirect=noopjs\n"
            "/policy/$script,removeparam=version\n"
            "/policy/forward$csp=script-src 'none'\n"
            "/policy/synthetic$csp=script-src 'none'\n"
            "/policy/main$csp=script-src 'none'\n"
            "/policy/frame$csp=script-src 'self' data:\n"
            "/policy/combined$csp=script-src 'unsafe-inline'\n"
            "/policy/except$csp=script-src 'none'\n"
            "@@/policy/except$csp\n"
            "/policy/control$domain=example.com,csp=script-src 'none'",
        )
        command("window", {"handle": page_window})
        for path, expected in [
            ("main", "loaded"),
            ("combined", "loaded"),
            ("except", "loadedinlineexternal"),
            ("control", "loadedinlineexternal"),
        ]:
            command("url", {"url": f"http://127.0.0.1:{server.server_port}/policy/{path}"})
            text = command("execute/sync", {"script": "return document.body.innerText", "args": []})
            assert text.strip() == expected, (path, text)
            if path == "main":
                assert "/external.js" in hits
                frame_text = command("execute/sync", {"script": "return frames[0].document.body.innerText", "args": []})
                assert frame_text == "loadedexternal", frame_text
        assert (
            command(
                "execute/async",
                {
                    "script": """
                    const done = arguments[0];
                    navigator.serviceWorker.register("/policy/blocked.js")
                        .then(registration => registration.unregister().then(() => done("registered")),
                              () => done("blocked"));
                """,
                    "args": [],
                },
            )
            == "blocked"
        )
        assert "/policy/blocked.js" not in hits
        assert (
            command(
                "execute/async",
                {
                    "script": """
                    const done = arguments[0];
                    navigator.serviceWorker.register("/policy/worker.js?version=2")
                        .then(() => navigator.serviceWorker.ready)
                        .then(registration => registration.update())
                        .then(() => done(true), error => done(String(error)));
                """,
                    "args": [],
                },
            )
            is True
        )
        for script in ["/policy/worker.js", "/policy/import.js"]:
            assert hits.count(script + "?version=2") >= 2 and script not in hits, hits
        for path, expected in [("unrestricted", "workerinline"), ("forward", "loaded"), ("synthetic", "worker")]:
            command("url", {"url": f"http://127.0.0.1:{server.server_port}/policy/{path}"})
            text = command("execute/sync", {"script": "return document.body.innerText", "args": []})
            assert text.strip() == expected, (path, text)
        command(
            "execute/async",
            {
                "script": "navigator.serviceWorker.ready.then(r => r.unregister()).then(arguments[0])",
                "args": [],
            },
        )
        command("window", {"handle": settings_window})
        settings("setCustomContentBlockerFilters", "/policy/frame$frame,redirect=noopframe")
        frame_hits = hits.count("/policy/frame")
        command("window", {"handle": page_window})
        command("url", {"url": f"http://127.0.0.1:{server.server_port}/policy/main"})
        assert hits.count("/policy/frame") == frame_hits
        assert command(
            "execute/sync",
            {"script": "return [frames[0].document.contentType, frames[0].document.body.innerText]", "args": []},
        ) == ["text/html", ""]
        command("window", {"handle": settings_window})
        settings(
            "setCustomContentBlockerFilters",
            "/source/any/\n/source/third-party/$third-party\n/source/domain/$domain=localhost",
        )
        command("window", {"handle": page_window})
        command("url", {"url": f"http://localhost:{server.server_port}/page"})
        assert (
            command(
                "execute/async",
                {
                    "script": """
                const done = arguments[0];
                const requests = kind => ["any", "third-party", "domain"].map(rule => {
                    const url = type => `${location.origin}/source/${rule}/${type}/${kind}`;
                    return `<img src="${url("image")}"><iframe src="${url("frame")}"></iframe>`;
                }).join("");
                const dataURL = html => `data:text/html,${encodeURIComponent(html)}`;
                const kinds = {
                    page: null,
                    data: { src: dataURL(requests("data")) },
                    blob: {
                        src: dataURL(`<!doctype html><body><script>
                            const frame = document.createElement("iframe");
                            const html = ${JSON.stringify(requests("blob"))};
                            frame.src = URL.createObjectURL(new Blob([html], { type: "text/html" }));
                            document.body.append(frame);
                        <\\/script>`),
                    },
                    srcdoc: { srcdoc: requests("srcdoc") },
                    sandboxed: { sandbox: "", srcdoc: requests("sandboxed") },
                    nested: { srcdoc: `<!doctype html><iframe srcdoc='${requests("nested")}'></iframe>` },
                    blank: {
                        srcdoc: `<!doctype html><iframe></iframe><script>
                            const { body } = frames[0].document;
                            body.innerHTML = ${JSON.stringify(requests("blank"))};
                            const loads = [...body.children].map(child => new Promise(resolve => {
                                child.onload = child.onerror = resolve;
                            }));
                            parent.blankFrameLoaded = Promise.all(loads);
                        <\\/script>`,
                    },
                };
                const loads = [];
                for (const [kind, attributes] of Object.entries(kinds)) {
                    const container = document.createElement("div");
                    if (attributes) {
                        const frame = Object.assign(document.createElement("iframe"), attributes);
                        attributes.element = frame;
                        container.append(frame);
                    } else
                        container.innerHTML = requests(kind);
                    for (const child of container.children)
                        loads.push(new Promise(resolve => (child.onload = child.onerror = resolve)));
                    document.body.append(container);
                }
                Promise.all(loads).then(() => window.blankFrameLoaded).then(() => {
                    const windows = {
                        srcdoc: kinds.srcdoc.element.contentWindow,
                        blank: kinds.blank.element.contentWindow[0],
                    };
                    const results = [];
                    for (const [kind, { Worker, SharedWorker, Blob, URL }] of Object.entries(windows)) {
                        for (const rule of ["any", "third-party", "domain"]) {
                            const url = type => `${location.origin}/source/${rule}/${type}/${kind}`;
                            const outerScript = `const worker = new Worker("${url("nested-worker")}");
                                worker.onmessage = worker.onerror = () => postMessage("done");`;
                            const shared = new SharedWorker(url("shared-worker"));
                            const workers = [
                                new Worker(url("worker")),
                                new Worker(URL.createObjectURL(new Blob([outerScript]))),
                            ];
                            results.push(new Promise(resolve => (shared.onerror = shared.port.onmessage = resolve)));
                            for (const worker of workers)
                                results.push(new Promise(resolve => (worker.onmessage = worker.onerror = resolve)));
                        }
                    }
                    return Promise.all(results);
                }).then(() => done(true));
            """,
                    "args": [],
                },
            )
            is True
        )
        # A frame's document that has no host is third-party to every request it makes.
        expected = {
            f"/source/{rule}/{type}/{kind}"
            for rule, kinds in [
                ("third-party", ["page", "srcdoc", "sandboxed", "nested", "blank"]),
                ("domain", ["data", "blob"]),
            ]
            for kind in kinds
            for type in ["image", "frame"]
        } | {
            f"/source/third-party/{type}/{kind}"
            for kind in ["srcdoc", "blank"]
            for type in ["worker", "nested-worker", "shared-worker"]
        }
        requested = {path for path in hits if path.startswith("/source/")}
        assert requested == expected, sorted(requested ^ expected)
        command("window", {"handle": settings_window})
        settings("setCustomContentBlockerFilters", "")
        command(
            "execute/sync",
            {
                "script": """
            const editor = document.querySelector('#custom-content-blocker-filters');
            editor.value = 'unsaved rules';
            editor.dispatchEvent(new Event('input', {bubbles: true}));
            document.querySelector('#tab-button-privacy').click();
        """,
                "args": [],
            },
        )
        settings("setContentBlockerListEnabled", {"identifier": "easyPrivacy", "enabled": False})
        assert (
            command(
                "execute/sync",
                {"script": "return document.querySelector('#custom-content-blocker-filters').value", "args": []},
            )
            == "unsaved rules"
        )
        command(
            "execute/sync",
            {
                "script": """
                document.querySelector('#save-custom-content-blocker-filters').click();
                const editor = document.querySelector('#custom-content-blocker-filters');
                editor.value = 'edits made while saving';
                editor.dispatchEvent(new Event('input', {bubbles: true}));
            """,
                "args": [],
            },
        )
        assert settings()["contentBlockers"]["customFilters"] == "unsaved rules"

        for path in [f"/redirect/{status}" for status in (301, 302, 303, 307, 308)] + ["/loop", "/unsafe", "/credentials", "/missing"]:
            url = f"http://127.0.0.1:{server.server_port}{path}"
            state = settings("addCustomContentBlockerSubscription", url)
            identifier = next(item["identifier"] for item in state["contentBlockerLists"] if item["url"] == url)
            cached = profile / "data" / "ContentBlocking" / "Lists" / f"{identifier}.txt"
            if path.startswith("/redirect/"):
                assert cached.read_text() == "!list"
            else:
                assert not cached.exists(), path
        assert hits.count("/loop") == 21, hits
        duplicate = settings("addCustomContentBlockerSubscription", f"http://127.0.0.1:{server.server_port}/missing")
        assert len(duplicate["contentBlockerLists"]) == len(state["contentBlockerLists"])
        assert (
            command(
                "execute/sync",
                {
                    "script": "return document.querySelector('#custom-content-blocker-subscription-status').textContent",
                    "args": [],
                },
            )
            == "Subscription already added."
        )
        for path in ("/before-stall", "/stall", "/after-stall"):
            settings("addCustomContentBlockerSubscription", f"http://127.0.0.1:{server.server_port}{path}", False)
        release_downloads.set()
        state = settings()
        for item in state["contentBlockerLists"]:
            if item["url"] and item["url"].endswith(("/before-stall", "/stall", "/after-stall")):
                cached = profile / "data" / "ContentBlocking" / "Lists" / f"{item['identifier']}.txt"
                assert cached.exists() == (not item["url"].endswith("/stall"))

        # Keep a worker alive across a remote list update so the test exercises
        # the worker policy channel, not just a newly launched worker.
        command("window", {"handle": page_window})
        command("url", {"url": f"http://127.0.0.1:{server.server_port}/page"})
        worker_ready = command("execute/async", {
            "script": """
                const [done] = arguments;
                const source = `onmessage = event => { try { importScripts(event.data); } catch (_) { postMessage('error'); } }; postMessage('ready');`;
                window.__remoteListWorker = new Worker(URL.createObjectURL(new Blob([source], {type:'text/javascript'})));
                const timer = setTimeout(() => done('timeout'), 10000);
                window.__remoteListWorker.onmessage = event => { if (event.data !== 'ready') return; clearTimeout(timer); done('ready'); };
            """,
            "args": [],
        })
        assert worker_ready == "ready", worker_ready

        def import_from_live_worker():
            command("window", {"handle": page_window})
            result = command("execute/async", {
                "script": """
                    const [url, done] = arguments;
                    const worker = window.__remoteListWorker;
                    const timer = setTimeout(() => done('timeout'), 10000);
                    worker.onmessage = event => { clearTimeout(timer); done(event.data); };
                    worker.postMessage(url);
                """,
                "args": [f"http://127.0.0.1:{server.server_port}/worker-script.js"],
            })
            command("window", {"handle": settings_window})
            return result

        def wait_for_live_worker_import(expected):
            import time

            deadline = time.monotonic() + 10
            observed = []
            while time.monotonic() < deadline:
                result = import_from_live_worker()
                observed.append(result)
                if result == expected:
                    return observed
                time.sleep(0.1)
            raise AssertionError(f"Live worker did not reach imported-script result {expected!r}: {observed}")

        worker_script_hits_before = hits.count("/worker-script.js")
        assert import_from_live_worker() == "imported", "Worker script control did not load before the list update"
        assert hits.count("/worker-script.js") == worker_script_hits_before + 1, hits

        mutable_ids = {}
        for path in ("/mutable", "/empty", "/partial"):
            url = f"http://127.0.0.1:{server.server_port}{path}"
            state = settings("addCustomContentBlockerSubscription", url)
            identifier = next(item["identifier"] for item in state["contentBlockerLists"] if item["url"] == url)
            mutable_ids[path] = identifier
            cached = profile / "data" / "ContentBlocking" / "Lists" / f"{identifier}.txt"
            expected = mutable_rule if path == "/mutable" else b"!list"
            assert cached.read_bytes() == expected
            if path == "/mutable":
                item = next(item for item in state["contentBlockerLists"] if item["identifier"] == identifier)
                assert not item["lastUpdateError"], item
                assert "Recognized unsupported-pattern sightings: 1 line(s)" in item["compatibilityWarning"], item
                assert "replace= option tokens (response rewriting unavailable): 1" in item["compatibilityWarning"], item

        # A successful validator reply commits the exact candidate bytes and makes
        # the accepted filter visible to live requests without a browser rebuild.
        pixel_hits_before_filter = hits.count("/ads/pixel.png?candidate=accepted")
        command("window", {"handle": page_window})
        image_result = command("execute/async", {
            "script": """
                const done = arguments[0];
                const image = document.querySelector('#probe');
                image.src = '/ads/pixel.png?candidate=accepted';
                const started = Date.now();
                const poll = () => {
                    if (image?.complete) return done({complete: true, width: image.naturalWidth});
                    if (Date.now() - started > 5000) return done({timeout: true});
                    setTimeout(poll, 25);
                };
                poll();
            """,
            "args": [],
        })
        assert image_result.get("complete"), image_result
        assert image_result.get("width") == 0, image_result
        assert hits.count("/ads/pixel.png?candidate=accepted") == pixel_hits_before_filter, f"Validated candidate did not reach the live blocker: {hits}"
        wait_for_live_worker_import("error")
        worker_script_hits_before = hits.count("/worker-script.js")
        assert import_from_live_worker() == "error", "Accepted remote list did not update the running worker"
        assert hits.count("/worker-script.js") == worker_script_hits_before, "Blocked worker import reached the server"
        command("window", {"handle": settings_window})

        refreshed_rule = mutable_rule + b"\n@@||127.0.0.1^*/ads/pixel.png?candidate=refreshed$image\n"
        payload_overrides["/mutable"] = refreshed_rule
        sibling_hits = {path: hits.count(path) for path in ("/empty", "/partial")}
        settings("updateContentBlockerLists", {"identifier": mutable_ids["/mutable"]})
        refreshed_cache = lists_directory / f"{mutable_ids['/mutable']}.txt"
        assert refreshed_cache.read_bytes() == refreshed_rule
        assert all(hits.count(path) == count for path, count in sibling_hits.items()), hits
        command("window", {"handle": page_window})
        command("execute/async", {
            "script": """
                const [done] = arguments;
                const image = document.querySelector('#probe');
                image.addEventListener('load', () => done(), {once: true});
                image.addEventListener('error', () => done(), {once: true});
                image.src = '/ads/pixel.png?candidate=refreshed';
            """,
            "args": [],
        })
        assert "/ads/pixel.png?candidate=refreshed" in hits, "Refreshed exception never reached the open tab"
        command("window", {"handle": settings_window})

        # Hold the second list after accepting changed bytes for the first. The live policy
        # must keep the old decision until the batch publishes both successful updates.
        batch_rule = refreshed_rule + b"\n@@||127.0.0.1^*/ads/pixel.png?candidate=batch-first$image\n"
        batch_second = b"@@||127.0.0.1^*/ads/pixel.png?candidate=batch-second$image\n"
        payload_overrides["/mutable"] = batch_rule
        payload_overrides["/empty"] = batch_second
        hold_batch_source.set()

        def request_batch_image(name):
            command("window", {"handle": page_window})
            path = f"/ads/pixel.png?candidate={name}"
            count_before = hits.count(path)
            command("execute/async", {
                "script": """
                    const [path, done] = arguments;
                    const image = new Image();
                    image.onload = image.onerror = () => done();
                    image.src = path;
                """,
                "args": [path],
            })
            command("window", {"handle": settings_window})
            return hits.count(path) > count_before

        try:
            settings("updateContentBlockerLists", wait_for_idle=False)
            assert batch_source_entered.wait(timeout=30), "Second batch source never started"
            assert refreshed_cache.read_bytes() == batch_rule
            assert not request_batch_image("batch-first"), "First list published before batch completed"
        finally:
            release_batch_source.set()
        settings()
        deadline = time.monotonic() + 10
        # Use a fresh URL so a cached failed image cannot mask publication.
        while not request_batch_image(f"batch-first&probe={time.monotonic_ns()}"):
            assert time.monotonic() < deadline, "First batch exception not installed"
            time.sleep(0.05)
        assert request_batch_image("batch-second"), "Second batch exception missing from the accepted policy"
        assert (lists_directory / f"{mutable_ids['/empty']}.txt").read_bytes() == batch_second
        payload_overrides["/mutable"] = refreshed_rule
        payload_overrides["/empty"] = b"!list"
        settings("updateContentBlockerLists")

        payload_overrides["/mutable"] = b"\xef\xbb\xbf  <!DOCTYPE html><html>error</html>"
        payload_overrides["/empty"] = b""
        payload_overrides["/partial"] = b"!incomplete"
        status_overrides["/partial"] = 206
        settings("updateContentBlockerLists")
        failed_state = settings()
        for path, identifier in mutable_ids.items():
            cached = profile / "data" / "ContentBlocking" / "Lists" / f"{identifier}.txt"
            expected = refreshed_rule if path == "/mutable" else b"!list"
            assert cached.read_bytes() == expected, path
            item = next(item for item in failed_state["contentBlockerLists"] if item["identifier"] == identifier)
            assert item["lastUpdateError"], path
            if path == "/mutable":
                assert "Recognized unsupported-pattern sightings: 1 line(s)" in item["compatibilityWarning"], item
                assert "replace= option tokens (response rewriting unavailable): 1" in item["compatibilityWarning"], item

        wait_for_live_worker_import("error")
        worker_script_hits_before = hits.count("/worker-script.js")
        assert import_from_live_worker() == "error", "Rejected update replaced the worker's last accepted rules"
        assert hits.count("/worker-script.js") == worker_script_hits_before, "Worker used a rejected list candidate"

        for character, count in (
            ("a", 64 * 1024 * 1024),
            ("\0", 11 * 1024 * 1024),
            ("\r", 11 * 1024 * 1024),
            ("\f", 11 * 1024 * 1024),
            ("!", 1),
        ):
            status = command(
                "execute/async",
                {
                    "script": """
                const [character, count, done] = arguments;
                const status = document.querySelector('#local-content-blocker-list-status');
                status.textContent = '';
                const observer = new MutationObserver(() => {
                    observer.disconnect();
                    done(status.textContent);
                });
                observer.observe(status, {childList: true, characterData: true, subtree: true});
                const files = new DataTransfer();
                files.items.add(new File([character.repeat(count)], 'import.txt'));
                const picker = document.querySelector('#local-content-blocker-list-picker');
                picker.files = files.files;
                picker.dispatchEvent(new Event('change'));
            """,
                    "args": [character, count],
                },
            )
            assert status == ("import.txt imported." if count == 1 else "The encoded list is too large to import."), (
                status
            )
            settings()

        # Exercise the real local-import path's aggregate-size rejection without
        # allocating or sending hundreds of MiB. The accepted remote rule is
        # already live in WebContent; sparsify its cached source after acceptance
        # so candidate composition sees a near-limit existing input without
        # materializing hundreds of MiB.
        aggregate_cached_list = profile / "data" / "ContentBlocking" / "Lists" / f"{mutable_ids['/mutable']}.txt"
        with aggregate_cached_list.open("wb") as cached:
            cached.truncate(256 * 1024 * 1024 - 1)
        before_aggregate_import = settings()
        cached_filenames_before = {path.name for path in aggregate_cached_list.parent.glob("*.txt")}
        rejected_import_state = settings(
            "importLocalContentBlockerList",
            {"name": "aggregate-rejected.txt", "contents": "!"},
        )
        import_status = command(
            "execute/sync",
            {"script": "return document.querySelector('#local-content-blocker-list-status').textContent", "args": []},
        )
        assert "Unable to compose candidate policy: Combined content blocker lists are too large" in import_status, import_status
        assert rejected_import_state["contentBlockerLists"] == before_aggregate_import["contentBlockerLists"]
        assert not any(item["name"] == "aggregate-rejected.txt" for item in rejected_import_state["contentBlockerLists"])
        assert {path.name for path in aggregate_cached_list.parent.glob("*.txt")} == cached_filenames_before

        # The pre-existing accepted policy still blocks the same request; the
        # rejected import neither replaces the engine nor reaches the server.
        command("window", {"handle": page_window})
        retained_hits = hits.count("/ads/pixel.png?candidate=after-aggregate-rejection")
        retained_result = command("execute/async", {
            "script": """
                const done = arguments[0];
                const image = document.querySelector('#probe');
                image.src = '/ads/pixel.png?candidate=after-aggregate-rejection';
                const started = Date.now();
                const poll = () => {
                    if (image?.complete) return done({complete: true, width: image.naturalWidth});
                    if (Date.now() - started > 5000) return done({timeout: true});
                    setTimeout(poll, 25);
                };
                poll();
            """,
            "args": [],
        })
        assert retained_result == {"complete": True, "width": 0}, retained_result
        assert hits.count("/ads/pixel.png?candidate=after-aggregate-rejection") == retained_hits, hits
        # Restore the sparse test input before later successful imports. Keeping
        # it near the aggregate limit would correctly make those imports fail
        # admission and leave their status waiting for a success message.
        aggregate_cached_list.write_bytes(mutable_rule)
        command("window", {"handle": settings_window})

        lists_directory = profile / "data" / "ContentBlocking" / "Lists"
        backup_directory = lists_directory.with_name("Lists-backup")
        lists_directory.rename(backup_directory)
        lists_directory.write_text("Not a directory")
        try:
            settings("importLocalContentBlockerList", {"name": "failed-import.txt", "contents": "!"})
            assert command(
                "execute/sync",
                {
                    "script": "return document.querySelector('#local-content-blocker-list-status').textContent",
                    "args": [],
                },
            ).startswith("Unable to import list:")
        finally:
            lists_directory.unlink()
            backup_directory.rename(lists_directory)
        assert (
            command(
                "execute/sync",
                {"script": "return document.querySelector('#custom-content-blocker-filters').value", "args": []},
            )
            == "edits made while saving"
        )

        # Internal WebUI messages can bypass the file picker, so enforce a
        # bounded persisted name at the Application boundary as well.
        state_before_long_name = settings()
        filenames_before_long_name = {path.name for path in lists_directory.glob("*.txt")}
        overlong_name = "n" * 256
        long_name_result = command("execute/async", {
            "script": """
                const [name, done] = arguments;
                const receive = event => {
                    if (event.detail.name !== 'contentBlockerResult' || event.detail.data.operation !== 'import') return;
                    document.removeEventListener('WebUIMessage', receive);
                    done(event.detail.data.message);
                };
                document.addEventListener('WebUIMessage', receive);
                ladybird.sendMessage('importLocalContentBlockerList', {name, contents: '!'});
            """,
            "args": [overlong_name],
        })
        assert long_name_result == "Unable to import list: Content blocker list name must be between 1 and 255 UTF-8 bytes", long_name_result
        state_after_long_name = settings()
        assert state_after_long_name["contentBlockerLists"] == state_before_long_name["contentBlockerLists"]
        assert {path.name for path in lists_directory.glob("*.txt")} == filenames_before_long_name

        # Supported cosmetic exception modifiers are not warned about. Recognizable
        # unsupported patterns receive a bounded token-sighting warning, not a claim
        # that these lines were parsed or rejected.
        compatibility_contents = (
            "||127.0.0.1^*/ads/local-import.png$image\n"
            "||compat.example^$generichide\n"
            "||mixed.example^$ghide,shide\n"
            "@@||specific.example^$specifichide\n"
            "example.test##^script\n"
            "example.test##.ad:has(:xpath(//div))\n"
            "example.test##.ad:has-text(/track.*/)\n"
            "example.test##+js(trusted-set-constant, foo, true)\n"
            "||replace.example^$replace=/before/after/\n"
        )
        import_status = command(
            "execute/async",
            {
                "script": """
                const [name, contents, done] = arguments;
                const status = document.querySelector('#local-content-blocker-list-status');
                status.textContent = '';
                const observer = new MutationObserver(() => {
                    if (!status.textContent.includes(' imported.')) return;
                    observer.disconnect();
                    done(status.textContent);
                });
                observer.observe(status, {childList: true, characterData: true, subtree: true});
                const files = new DataTransfer();
                files.items.add(new File([contents], name));
                const picker = document.querySelector('#local-content-blocker-list-picker');
                picker.files = files.files;
                picker.dispatchEvent(new Event('change'));
            """,
                "args": ["compatibility-fixture.txt", compatibility_contents],
            },
        )
        assert "compatibility-fixture.txt imported." in import_status, import_status
        assert "Compatibility:" in import_status and "Recognized unsupported-pattern sightings: 5 line(s)" in import_status, import_status
        assert "replace= option tokens (response rewriting unavailable): 1" in import_status, import_status
        assert "Token sightings only" in import_status, import_status
        state = settings()
        imported = next(item for item in state["contentBlockerLists"] if item["name"] == "compatibility-fixture.txt")
        assert "Recognized unsupported-pattern sightings: 5 line(s)" in imported["compatibilityWarning"], imported
        assert "replace= option tokens (response rewriting unavailable): 1" in imported["compatibilityWarning"], imported
        assert "Token sightings only" in imported["compatibilityWarning"], imported
        imported_cache = profile / "data" / "ContentBlocking" / "Lists" / f"{imported['identifier']}.txt"
        assert imported_cache.read_bytes() == compatibility_contents.encode("utf-8")
        assert command(
            "execute/sync",
            {
                "script": "const row = document.getElementById('content-blocker-list-' + arguments[0])?.closest('.filter-list-row'); return row?.querySelector('.description')?.textContent.includes('Compatibility:') ?? true",
                "args": [imported["identifier"]],
            },
        ), "Recognizable unsupported patterns were not shown in the list row"

        # The validated byte snapshot is installed as active policy as well as
        # persisted. The unique rule must block before the local server sees it.
        command("window", {"handle": page_window})
        local_import_hits = hits.count("/ads/local-import.png")
        local_import_result = command("execute/async", {
            "script": """
                const done = arguments[0];
                const image = document.querySelector('#probe');
                image.src = '/ads/local-import.png';
                const started = Date.now();
                const poll = () => {
                    if (image?.complete) return done({complete: true, width: image.naturalWidth});
                    if (Date.now() - started > 5000) return done({timeout: true});
                    setTimeout(poll, 25);
                };
                poll();
            """,
            "args": [],
        })
        assert local_import_result == {"complete": True, "width": 0}, local_import_result
        assert hits.count("/ads/local-import.png") == local_import_hits, hits
        command("window", {"handle": settings_window})

        # Force the metadata commit to fail after candidate validation and cache
        # staging: rename Settings.json aside and make its destination a
        # directory. The transaction must remove the staged cache and keep the
        # previously accepted policy active.
        settings_file = profile / "config" / "Settings.json"
        settings_backup = profile / "config" / "Settings-backup.json"
        settings_file.rename(settings_backup)
        settings_file.mkdir()
        state_before_persist_failure = settings()
        filenames_before_persist_failure = {path.name for path in lists_directory.glob("*.txt")}
        persist_failure_result = command("execute/async", {
            "script": """
                const done = arguments[0];
                const receive = event => {
                    if (event.detail.name !== 'contentBlockerResult' || event.detail.data.operation !== 'import') return;
                    document.removeEventListener('WebUIMessage', receive);
                    done(event.detail.data.message);
                };
                document.addEventListener('WebUIMessage', receive);
                ladybird.sendMessage('importLocalContentBlockerList', {
                    name: 'persistence-failure.txt',
                    contents: '||127.0.0.1^*/ads/should-not-commit.png$image\\n',
                });
            """,
            "args": [],
        })
        assert persist_failure_result.startswith("Unable to import list: Unable to persist imported list settings:"), persist_failure_result
        state_after_persist_failure = settings()
        assert state_after_persist_failure["contentBlockerLists"] == state_before_persist_failure["contentBlockerLists"]
        assert not any(item["name"] == "persistence-failure.txt" for item in state_after_persist_failure["contentBlockerLists"])
        assert {path.name for path in lists_directory.glob("*.txt")} == filenames_before_persist_failure
        assert not any(path.name.startswith("Settings.json.tmp.") for path in settings_file.parent.glob("Settings.json.tmp.*"))
        command("window", {"handle": page_window})
        prior_rule_hits = hits.count("/ads/local-import.png")
        prior_rule_result = command("execute/async", {
            "script": """
                const done = arguments[0];
                const image = document.querySelector('#probe');
                image.src = '/ads/local-import.png?after-persistence-failure';
                const started = Date.now();
                const poll = () => {
                    if (image?.complete) return done({complete: true, width: image.naturalWidth});
                    if (Date.now() - started > 5000) return done({timeout: true});
                    setTimeout(poll, 25);
                };
                poll();
            """,
            "args": [],
        })
        assert prior_rule_result == {"complete": True, "width": 0}, prior_rule_result
        assert hits.count("/ads/local-import.png") == prior_rule_hits, hits
        settings_file.rmdir()
        settings_backup.rename(settings_file)
        command("window", {"handle": settings_window})

        # Restart with the same isolated profile: the warning is recomputed
        # from the cached imported list.
        request(port, "DELETE", f"/session/{session}")
        session = None
        process.terminate()
        process.wait(timeout=10)
        process, port = helpers["launch_webdriver"](
            sys.argv[1], "--headless", "--profile-path", directory,
            env={**os.environ, "LADYBIRD_CONTENT_BLOCKER_LIST_UPDATE_TIMEOUT_MS": "1000"},
        )
        session = helpers["create_session"](port)
        command("url", {"url": "about:settings#blocking"})
        restarted_state = settings()
        restarted_import = next(item for item in restarted_state["contentBlockerLists"] if item["name"] == "compatibility-fixture.txt")
        assert "Recognized unsupported-pattern sightings: 5 line(s)" in restarted_import["compatibilityWarning"], restarted_import
        assert "replace= option tokens (response rewriting unavailable): 1" in restarted_import["compatibilityWarning"], restarted_import
        assert command(
            "execute/sync",
            {
                "script": "const row = document.getElementById('content-blocker-list-' + arguments[0])?.closest('.filter-list-row'); return row?.querySelector('.description')?.textContent.includes('Compatibility:') ?? true",
                "args": [restarted_import["identifier"]],
            },
        ), "The restarted list row did not show the recomputed compatibility warning"
    finally:
        release_downloads.set()
        release_stall.set()
        if session:
            request(port, "DELETE", f"/session/{session}")
        process.terminate()
        process.wait(timeout=10)
        server.shutdown()
