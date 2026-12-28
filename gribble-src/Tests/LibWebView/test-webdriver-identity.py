#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

# Checks that the identity the user's identity policy chooses is the one every request and every navigator of a page
# presents: the User-Agent and Sec-CH-UA* headers of the document, iframe, fetch and worker script requests, and
# navigator.userAgent/platform/appVersion/vendor/oscpu/userAgentData in the page, an iframe, a dedicated worker and a
# shared worker. It covers a global default profile, a per-site rule, a per-tab override, and the partitioning of a
# shared worker between two tabs of one site presenting different identities.

import argparse
import json
import runpy
import subprocess
import tempfile
import threading
import uuid
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import urlsplit

helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-delete-session.py")))

CHROME_WINDOWS_UA = "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/159.0.0.0 Safari/537.36"
FIREFOX_WINDOWS_UA = "Mozilla/5.0 (Windows NT 10.0; Win64; x64; rv:162.0) Gecko/20100101 Firefox/162.0"

NAVIGATOR_SNAPSHOT = """
async function navigatorSnapshot(n) {
    const highEntropy = n.userAgentData ? await n.userAgentData.getHighEntropyValues(["formFactors"]) : null;
    return {
        userAgent: n.userAgent,
        platform: n.platform,
        appVersion: n.appVersion,
        vendor: n.vendor,
        oscpu: n.oscpu,
        hasUserAgentData: "userAgentData" in n,
        userAgentData: n.userAgentData ? {
            platform: n.userAgentData.platform,
            mobile: n.userAgentData.mobile,
            brands: n.userAgentData.brands.map(b => `${b.brand};${b.version}`),
            formFactors: highEntropy.formFactors,
        } : null,
    };
}
"""

PAGE = """<!doctype html><meta charset=utf-8><title>Identity fixture</title>
<iframe id=frame src="/frame?run=RUN"></iframe>
<script>
NAVIGATOR_SNAPSHOT
window.collectIdentity = async () => {
    await new Promise(resolve => {
        const frame = document.getElementById("frame");
        if (frame.contentDocument && frame.contentDocument.readyState === "complete") resolve();
        else frame.addEventListener("load", resolve, { once: true });
    });
    const echo = await (await fetch("/echo?run=RUN&from=page")).json();
    const dedicated = await new Promise((resolve, reject) => {
        const worker = new Worker("/worker.js?run=RUN");
        worker.onmessage = event => resolve(event.data);
        worker.onerror = () => reject(new Error("dedicated worker failed"));
        worker.postMessage("go");
    });
    const shared = await new Promise((resolve, reject) => {
        const worker = new SharedWorker("/shared.js", "identity-fixture");
        worker.port.onmessage = event => resolve(event.data);
        worker.onerror = () => reject(new Error("shared worker failed"));
        worker.port.postMessage("go");
    });
    let highEntropy = null;
    if (navigator.userAgentData)
        highEntropy = await navigator.userAgentData.getHighEntropyValues(["platformVersion", "fullVersionList", "formFactors"]);
    return {
        page: await navigatorSnapshot(navigator),
        frame: await navigatorSnapshot(document.getElementById("frame").contentWindow.navigator),
        echo,
        dedicated,
        shared,
        highEntropy,
    };
};
</script>"""

CACHE_IDENTITY_URL = "/cache-identity"
CACHE_HOLDER_URL = "/cache-holder"
IDENTITY_REDIRECT_CHROME_START = "/identity-redirect-chrome-start"
IDENTITY_REDIRECT_FIREFOX_TARGET = "/identity-redirect-firefox-target"
IDENTITY_REDIRECT_NATIVE_START = "/identity-redirect-native-start"
IDENTITY_REDIRECT_CHROME_TARGET = "/identity-redirect-chrome-target"
IDENTITY_POLICY_EDIT_START = "/identity-policy-edit-start"
IDENTITY_POLICY_EDIT_TARGET = "/identity-policy-edit-target"
IDENTITY_CANCEL_START = "/identity-cancel-start"
IDENTITY_CANCEL_TARGET = "/identity-cancel-target"
IDENTITY_CANCEL_SURVIVOR = "/identity-cancel-survivor"
UA_CH_POLICY_URL = "/ua-ch-policy"
UA_CH_POLICY_ALLOWED_CHILD_URL = "/ua-ch-policy-allowed-child"

WORKER = """NAVIGATOR_SNAPSHOT
onmessage = async () => {
    const workerUrl = new URL(location.href);
    const run = workerUrl.searchParams.get("run");
    const echo = await (await fetch("/echo?from=dedicated-worker&run=" + run)).json();
    let nested = null;
    if (workerUrl.searchParams.get("nested") === "1") {
        nested = await new Promise((resolve, reject) => {
            const worker = new Worker("/nested-worker.js?run=" + run);
            worker.onmessage = event => resolve(event.data);
            worker.onerror = () => reject(new Error("nested dedicated worker failed"));
            worker.postMessage("go");
        });
    }
    postMessage({ navigator: await navigatorSnapshot(navigator), echo, nested });
};"""

NESTED_WORKER = """NAVIGATOR_SNAPSHOT
onmessage = async () => {
    const run = new URL(location.href).searchParams.get("run");
    const echo = await (await fetch("/echo?from=nested-dedicated-worker&run=" + run)).json();
    postMessage({ navigator: await navigatorSnapshot(navigator), echo });
};"""

SHARED_WORKER = """NAVIGATOR_SNAPSHOT
onconnect = event => {
    const port = event.ports[0];
    port.onmessage = async () => {
        const echo = await (await fetch("/echo?from=shared-worker")).json();
        port.postMessage({ navigator: await navigatorSnapshot(navigator), echo });
    };
};"""


def run_test(webdriver_binary, form_factors_only=False, ua_promise_only=False):
    requests = []
    lock = threading.Lock()
    policy_edit_started = threading.Event()
    release_policy_edit = threading.Event()
    cancel_navigation_started = threading.Event()
    release_cancel_navigation = threading.Event()

    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def headers_record(self):
            return {
                "host": self.headers.get("Host", "").split(":")[0],
                "path": self.path,
                "userAgent": self.headers.get("User-Agent"),
                "secChUa": self.headers.get("Sec-CH-UA"),
                "secChUaPlatform": self.headers.get("Sec-CH-UA-Platform"),
                "secChUaMobile": self.headers.get("Sec-CH-UA-Mobile"),
            }

        def send(self, body, content_type, extra_headers=()):
            body = body.encode()
            self.send_response(200)
            self.send_header("Content-Type", content_type)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            for name, value in extra_headers:
                self.send_header(name, value)
            self.end_headers()
            self.wfile.write(body)

        def do_GET(self):
            record = self.headers_record()
            with lock:
                requests.append(record)
            path = urlsplit(self.path).path
            run = dict(part.split("=", 1) for part in urlsplit(self.path).query.split("&") if "=" in part).get("run", "")
            if path in (IDENTITY_REDIRECT_CHROME_START, IDENTITY_REDIRECT_NATIVE_START):
                target = IDENTITY_REDIRECT_FIREFOX_TARGET if path == IDENTITY_REDIRECT_CHROME_START else IDENTITY_REDIRECT_CHROME_TARGET
                self.send_response(302)
                self.send_header("Location", f"{target}?run={run}")
                self.send_header("Content-Length", "0")
                self.end_headers()
            elif path == IDENTITY_POLICY_EDIT_START:
                policy_edit_started.set()
                release_policy_edit.wait(timeout=10)
                self.send_response(302)
                self.send_header("Location", f"{IDENTITY_POLICY_EDIT_TARGET}?run={run}")
                self.send_header("Content-Length", "0")
                self.end_headers()
            elif path == IDENTITY_CANCEL_START:
                cancel_navigation_started.set()
                release_cancel_navigation.wait(timeout=10)
                self.send_response(302)
                self.send_header("Location", f"{IDENTITY_CANCEL_TARGET}?run={run}")
                self.send_header("Content-Length", "0")
                self.end_headers()
            elif path in (IDENTITY_REDIRECT_FIREFOX_TARGET, IDENTITY_REDIRECT_CHROME_TARGET, IDENTITY_POLICY_EDIT_TARGET, IDENTITY_CANCEL_TARGET, IDENTITY_CANCEL_SURVIVOR):
                body = f"""<!doctype html><meta charset=utf-8><title>Identity target</title>
                    <script>
                    fetch('/echo?run={run}&from=committed-document').then(r => r.json()).then(value => window.committedIdentity = value);
                    window.collectLateWorkers = async () => {{
                        const dedicated = await new Promise((resolve, reject) => {{
                            const worker = new Worker('/worker.js?run={run}&late=1&nested=1');
                            worker.onmessage = event => resolve(event.data);
                            worker.onerror = () => reject(new Error('late dedicated worker failed'));
                            worker.postMessage('go');
                        }});
                        const shared = await new Promise((resolve, reject) => {{
                            const worker = new SharedWorker('/shared.js', 'identity-fixture');
                            worker.port.onmessage = event => resolve(event.data);
                            worker.onerror = () => reject(new Error('late shared worker failed'));
                            worker.port.postMessage('go');
                        }});
                        return {{ dedicated, shared }};
                    }};
                    </script>"""
                self.send(body, "text/html; charset=utf-8")
            elif path == "/page":
                self.send(PAGE.replace("NAVIGATOR_SNAPSHOT", NAVIGATOR_SNAPSHOT).replace("RUN", run), "text/html; charset=utf-8")
            elif path in ("/ua-ch-worker-policy-denied", "/ua-ch-worker-policy-allowed"):
                policy = "ch-ua-high-entropy-values=()" if path.endswith("denied") else "ch-ua-high-entropy-values=*"
                self.send("<!doctype html><meta charset=utf-8><title>UA-CH worker policy</title>", "text/html; charset=utf-8", [("Permissions-Policy", policy)])
            elif path == "/ua-ch-policy-dedicated.js":
                self.send("""onmessage = async event => {
                    const high = await navigator.userAgentData.getHighEntropyValues(['platformVersion', 'formFactors']);
                    let nested = null;
                    if (new URL(location.href).searchParams.get('nested') === '1') {
                        nested = await new Promise((resolve, reject) => {
                            const worker = new Worker('/ua-ch-policy-dedicated.js?nested=0');
                            worker.onmessage = event => resolve(event.data);
                            worker.onerror = () => reject(new Error('nested policy worker failed'));
                            worker.postMessage('probe');
                        });
                    }
                    postMessage({
                        hasPlatformVersion: Object.prototype.hasOwnProperty.call(high, 'platformVersion'),
                        hasFormFactors: Object.prototype.hasOwnProperty.call(high, 'formFactors'),
                        lowEntropy: ['brands', 'mobile', 'platform'].every(key => Object.prototype.hasOwnProperty.call(high, key)),
                        nested,
                    });
                };""", "text/javascript; charset=utf-8")
            elif path == "/ua-ch-policy-shared.js":
                self.send("""onconnect = event => {
                    const port = event.ports[0];
                    port.onmessage = async () => {
                        const high = await navigator.userAgentData.getHighEntropyValues(['platformVersion', 'formFactors']);
                        port.postMessage({
                            hasPlatformVersion: Object.prototype.hasOwnProperty.call(high, 'platformVersion'),
                            hasFormFactors: Object.prototype.hasOwnProperty.call(high, 'formFactors'),
                            lowEntropy: ['brands', 'mobile', 'platform'].every(key => Object.prototype.hasOwnProperty.call(high, key)),
                        });
                    };
                };""", "text/javascript; charset=utf-8")
            elif path == CACHE_IDENTITY_URL:
                # Deliberately omit Vary: User-Agent and Client Hints. The browser must not reuse a response fetched
                # under another selected identity just because the server failed to vary its cache key.
                body = json.dumps({
                    "userAgent": record["userAgent"],
                    "secChUa": record["secChUa"],
                    "secChUaPlatform": record["secChUaPlatform"],
                    "secChUaMobile": record["secChUaMobile"],
                })
                body_bytes = body.encode()
                self.send_response(200)
                self.send_header("Content-Type", "application/json; charset=utf-8")
                self.send_header("Content-Length", str(len(body_bytes)))
                self.send_header("Cache-Control", "public, max-age=3600")
                self.end_headers()
                self.wfile.write(body_bytes)
            elif path == CACHE_HOLDER_URL:
                self.send("""<!doctype html><meta charset=utf-8><script>
                    fetch('/cache-identity').then(response => response.json()).then(value => {
                        document.body.textContent = JSON.stringify(value);
                    });
                </script>""", "text/html; charset=utf-8")
            elif path == UA_CH_POLICY_URL:
                body = f"""<!doctype html><meta charset=utf-8><title>UA-CH policy</title>
                    <script>
                    window.addEventListener('message', event => {{
                        if (event.data !== 'probe-ua-ch') return;
                        let microtaskRan = false;
                        const promise = navigator.userAgentData.getHighEntropyValues(['platformVersion']);
                        promise.then(values => {{
                            event.source.postMessage({{ type: 'ua-ch-result', frame: location.hash.slice(1),
                                hasPlatformVersion: Object.prototype.hasOwnProperty.call(values, 'platformVersion'),
                                hasLowEntropy: ['brands', 'mobile', 'platform'].every(key => Object.prototype.hasOwnProperty.call(values, key)),
                                microtaskBeforeResolution: microtaskRan }}, '*');
                        }});
                        queueMicrotask(() => microtaskRan = true);
                    }});
                    </script>
                    <iframe id=same src="http://127.0.0.1:{server_port}/ua-ch-policy-check#same"></iframe>
                    <iframe id=restricted-cross src="http://localhost:{server_port}/ua-ch-policy-check#restricted-cross"></iframe>
                    <iframe id=restricted-cross-with-allow allow="ch-ua-high-entropy-values" src="http://localhost:{server_port}/ua-ch-policy-check#restricted-cross-with-allow"></iframe>"""
                self.send(body, "text/html; charset=utf-8", [("Permissions-Policy", "ch-ua-high-entropy-values=self")])
            elif path == UA_CH_POLICY_ALLOWED_CHILD_URL:
                body = f"""<!doctype html><meta charset=utf-8><title>UA-CH explicitly allowed child</title>
                    <script>
                    window.addEventListener('message', event => {{
                        if (event.data !== 'probe-ua-ch') return;
                        let microtaskRan = false;
                        const promise = navigator.userAgentData.getHighEntropyValues(['platformVersion']);
                        promise.then(values => {{
                            event.source.postMessage({{ type: 'ua-ch-result', frame: location.hash.slice(1),
                                hasPlatformVersion: Object.prototype.hasOwnProperty.call(values, 'platformVersion'),
                                hasLowEntropy: ['brands', 'mobile', 'platform'].every(key => Object.prototype.hasOwnProperty.call(values, key)),
                                microtaskBeforeResolution: microtaskRan }}, '*');
                        }});
                        queueMicrotask(() => microtaskRan = true);
                    }});
                    </script>
                    <iframe id=explicitly-allowed-child allow="ch-ua-high-entropy-values" src="http://localhost:{server_port}/ua-ch-policy-check#explicitly-allowed-child"></iframe>"""
                allowed_origins = f'ch-ua-high-entropy-values=("http://127.0.0.1:{server_port}" "http://localhost:{server_port}")'
                self.send(body, "text/html; charset=utf-8", [("Permissions-Policy", allowed_origins)])
            elif path == "/ua-ch-policy-check":
                self.send("""<!doctype html><meta charset=utf-8><title>UA-CH child</title><script>
                    window.addEventListener('message', event => {
                        if (event.data !== 'probe-ua-ch') return;
                        let microtaskRan = false;
                        const promise = navigator.userAgentData.getHighEntropyValues(['platformVersion']);
                        promise.then(values => {
                            event.source.postMessage({ type: 'ua-ch-result', frame: location.hash.slice(1),
                                hasPlatformVersion: Object.prototype.hasOwnProperty.call(values, 'platformVersion'),
                                hasLowEntropy: ['brands', 'mobile', 'platform'].every(key => Object.prototype.hasOwnProperty.call(values, key)),
                                microtaskBeforeResolution: microtaskRan }, '*');
                        });
                        queueMicrotask(() => microtaskRan = true);
                    });
                </script>""", "text/html; charset=utf-8")
            elif path == "/frame":
                self.send("<!doctype html><title>frame</title>", "text/html; charset=utf-8")
            elif path == "/echo":
                self.send(json.dumps(record), "application/json")
            elif path == "/worker.js":
                self.send(WORKER.replace("NAVIGATOR_SNAPSHOT", NAVIGATOR_SNAPSHOT), "text/javascript")
            elif path == "/nested-worker.js":
                self.send(NESTED_WORKER.replace("NAVIGATOR_SNAPSHOT", NAVIGATOR_SNAPSHOT), "text/javascript")
            elif path == "/shared.js":
                self.send(SHARED_WORKER.replace("NAVIGATOR_SNAPSHOT", NAVIGATOR_SNAPSHOT), "text/javascript")
            else:
                self.send_error(404)

        def log_message(self, format, *args):
            pass

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    server_port = server.server_port

    with tempfile.TemporaryDirectory(prefix="ladybird-identity-") as directory:
        (Path(directory) / "config").mkdir()
        process, port = helpers["launch_webdriver"](webdriver_binary, "--headless", "--profile-path", directory)
        session = None
        try:
            session = helpers["create_session"](port)

            def command(path, body=None, method="POST"):
                status, payload, raw = helpers["request"](port, method, f"/session/{session}/{path}", body)
                assert status == 200, f"WebDriver {path} failed with HTTP {status}: {raw}"
                return payload["value"]

            command("timeouts", {"script": 30000})
            test_tab = command("window", method="GET")
            control_tab = command("window/new", {"type": "tab"})["handle"]

            def switch(handle):
                command("window", {"handle": handle})

            def identity_message(send_name, send_data, expect, accept="true"):
                """Sends a message to about:identity in the control tab and waits for the state it answers with."""
                switch(control_tab)
                command("url", {"url": "about:identity"})
                return command("execute/async", {
                    "script": """
                    const [sendName, sendData, expect, accept, done] = arguments;
                    const accepts = new Function("data", `return (${accept});`);
                    const receive = event => {
                        const { name, data } = event.detail;
                        if (name === "identityError") {
                            document.removeEventListener("WebUIMessage", receive);
                            done({ error: data });
                            return;
                        }
                        if (name !== expect || !accepts(data)) return;
                        document.removeEventListener("WebUIMessage", receive);
                        done(data);
                    };
                    document.addEventListener("WebUIMessage", receive);
                    const send = () => ladybird.sendMessage(sendName, sendData);
                    if (window.ladybird) send(); else document.addEventListener("WebUILoaded", send, { once: true });
                    """,
                    "args": [send_name, send_data, expect, accept],
                })

            def state():
                result = identity_message("loadIdentity", {}, "identityState")
                assert "error" not in result, result
                return result

            def collect(host, label):
                run = uuid.uuid4().hex[:8]
                switch(test_tab)
                command("url", {"url": f"http://{host}:{server_port}/page?run={run}"})
                result = command("execute/async", {
                    "script": "const done = arguments[0]; window.collectIdentity().then(done, error => done({ error: String(error) }));",
                    "args": [],
                })
                assert "error" not in result, f"{label}: {result}"
                with lock:
                    result["requests"] = [request for request in requests if f"run={run}" in request["path"] and request["host"] == host]
                return result

            def expect_identity(result, label, user_agent, chromium, platform="Win32", form_factors=("Desktop", "Tablet")):
                navigators = {
                    "page": result["page"],
                    "frame": result["frame"],
                    "dedicated worker": result["dedicated"]["navigator"],
                    "shared worker": result["shared"]["navigator"],
                }
                for where, nav in navigators.items():
                    assert nav["userAgent"] == user_agent, f"{label} {where} navigator.userAgent: {nav['userAgent']!r}"
                    assert nav["platform"] == platform, f"{label} {where} navigator.platform: {nav['platform']!r}"
                    assert nav["appVersion"] == (user_agent[len("Mozilla/"):] if chromium else "5.0 (Windows)"), f"{label} {where} appVersion: {nav['appVersion']!r}"
                    assert nav["hasUserAgentData"] == chromium, f"{label} {where} userAgentData presence: {nav}"
                    if chromium:
                        assert nav["userAgentData"]["platform"] == "Windows", f"{label} {where} userAgentData: {nav['userAgentData']}"
                        assert any(brand.startswith("Chromium;159") for brand in nav["userAgentData"]["brands"]), f"{label} {where} brands: {nav['userAgentData']}"
                        assert nav["userAgentData"]["formFactors"] == list(form_factors), f"{label} {where} formFactors: {nav['userAgentData']}"
                for where in ("page", "frame"):
                    nav = navigators[where]
                    assert nav["vendor"] == ("Google Inc." if chromium else ""), f"{label} {where} vendor: {nav['vendor']!r}"
                    if chromium:
                        assert nav.get("oscpu") is None, f"{label} {where} oscpu should be absent: {nav['oscpu']!r}"
                    else:
                        assert nav.get("oscpu") == "Windows NT 10.0; Win64; x64", f"{label} {where} oscpu: {nav['oscpu']!r}"

                header_records = list(result["requests"]) + [result["echo"], result["dedicated"]["echo"], result["shared"]["echo"]]
                paths = {urlsplit(record["path"]).path for record in header_records}
                for required in ("/page", "/frame", "/echo", "/worker.js"):
                    assert required in paths, f"{label}: no {required} request seen in {sorted(paths)}"
                for record in header_records:
                    assert record["userAgent"] == user_agent, f"{label} {record['path']} User-Agent: {record['userAgent']!r}"
                    if chromium:
                        assert record["secChUa"] and '"Chromium";v="159"' in record["secChUa"], f"{label} {record['path']} Sec-CH-UA: {record['secChUa']!r}"
                        assert record["secChUaPlatform"] == '"Windows"', f"{label} {record['path']} Sec-CH-UA-Platform: {record['secChUaPlatform']!r}"
                        assert record["secChUaMobile"] == "?0", f"{label} {record['path']} Sec-CH-UA-Mobile: {record['secChUaMobile']!r}"
                    else:
                        assert record["secChUa"] is None and record["secChUaPlatform"] is None, f"{label} {record['path']} sent client hints: {record}"
                if chromium:
                    assert result["highEntropy"]["platformVersion"] == "10.0.0", result["highEntropy"]
                    assert result["highEntropy"]["formFactors"] == list(form_factors), result["highEntropy"]

            if ua_promise_only:
                initial = state()
                configuration = initial["configuration"]
                configuration["defaultProfileId"] = "chrome-windows-desktop"
                saved = identity_message(
                    "saveIdentityConfiguration",
                    {"configuration": configuration, "expectedRevision": initial["revision"]},
                    "identityState",
                    "data.configuration.defaultProfileId === 'chrome-windows-desktop'",
                )
                assert "error" not in saved, saved
                switch(test_tab)
                for path, allowed in (("/frame", True), ("/ua-ch-worker-policy-denied", False)):
                    command("url", {"url": f"http://127.0.0.1:{server_port}{path}"})
                    result = command("execute/async", {
                        "script": """
                            const done = arguments[0];
                            async function report() {
                                if (!isSecureContext || typeof navigator.userAgentData?.getHighEntropyValues !== 'function')
                                    throw new Error('The secure UA client hints binding is missing');
                                const frame = document.createElement('iframe');
                                document.body.append(frame);
                                const child = frame.contentWindow;
                                function settle(realm, hints) {
                                    const data = realm.navigator.userAgentData;
                                    let checkpoint = false;
                                    const result = data.getHighEntropyValues(hints).then(values => ({
                                        checkpoint,
                                        keys: Object.keys(values).sort(),
                                        realm: Object.getPrototypeOf(values) === realm.Object.prototype,
                                        platform: values.platform === data.platform,
                                    }));
                                    queueMicrotask(() => checkpoint = true);
                                    return result;
                                }
                                const values = await Promise.all([
                                    settle(window, []),
                                    settle(window, ['architecture', 'formFactors']),
                                    settle(child, ['architecture']),
                                    settle(child, []),
                                ]);
                                frame.remove();
                                return { values, marker: 6 * 7 };
                            }
                            report().then(done, error => done({ error: String(error) }));
                        """,
                        "args": [],
                    })
                    base = ["brands", "mobile", "platform"]
                    assert result == {
                        "values": [
                            {"checkpoint": True, "keys": sorted(base + (hints if allowed else [])), "realm": True, "platform": True}
                            for hints in ([], ["architecture", "formFactors"], ["architecture"], [])
                        ],
                        "marker": 42,
                    }, result
                print("UA client hints promises settle in their own realms")
                return

            # 1. A fresh profile presents the native identity.
            native = collect("127.0.0.1", "native")
            native_ua = native["page"]["userAgent"]
            assert "Ladybird" in native_ua, f"native identity: {native_ua!r}"
            assert all(record["userAgent"] == native_ua for record in native["requests"]), native["requests"]

            # The UA-CH feature defaults to '*', but this top-level response restricts it to self. Same-origin
            # access remains allowed. A cross-origin child stays denied even when its iframe has an allow attribute:
            # a container policy cannot expand a restriction imposed by the parent's response policy.
            switch(test_tab)
            command("url", {"url": f"http://127.0.0.1:{server_port}{UA_CH_POLICY_URL}"})
            policy_result = command("execute/async", {
                "script": """
                    const done = arguments[0];
                    const expected = new Set(['same', 'restricted-cross', 'restricted-cross-with-allow']);
                    const results = {};
                    let timeout;
                    const finish = () => {
                        if (Object.prototype.hasOwnProperty.call(results, 'top')
                            && [...expected].every(name => Object.prototype.hasOwnProperty.call(results, name))) {
                            clearTimeout(timeout);
                            window.removeEventListener('message', receive);
                            done({ top: results.top, frames: results });
                        }
                    };
                    const receive = event => {
                        if (event.data?.type !== 'ua-ch-result' || !expected.has(event.data.frame)) return;
                        results[event.data.frame] = {
                            hasPlatformVersion: event.data.hasPlatformVersion,
                            hasLowEntropy: event.data.hasLowEntropy,
                            microtaskBeforeResolution: event.data.microtaskBeforeResolution,
                        };
                        finish();
                    };
                    window.addEventListener('message', receive);
                    let microtaskRan = false;
                    navigator.userAgentData.getHighEntropyValues(['platformVersion']).then(values => {
                        results.top = {
                            hasPlatformVersion: Object.prototype.hasOwnProperty.call(values, 'platformVersion'),
                            hasLowEntropy: ['brands', 'mobile', 'platform'].every(key => Object.prototype.hasOwnProperty.call(values, key)),
                            microtaskBeforeResolution: microtaskRan,
                        };
                        finish();
                    });
                    queueMicrotask(() => microtaskRan = true);
                    for (const frame of document.querySelectorAll('iframe'))
                        frame.contentWindow.postMessage('probe-ua-ch', '*');
                    timeout = setTimeout(() => {
                        window.removeEventListener('message', receive);
                        done({ timeout: true, frames: results });
                    }, 5000);
                """,
                "args": [],
            })
            assert not policy_result.get("timeout"), policy_result
            assert policy_result["top"] == {"hasPlatformVersion": True, "hasLowEntropy": True, "microtaskBeforeResolution": True}, policy_result
            assert policy_result["frames"] == {
                "top": {"hasPlatformVersion": True, "hasLowEntropy": True, "microtaskBeforeResolution": True},
                "same": {"hasPlatformVersion": True, "hasLowEntropy": True, "microtaskBeforeResolution": True},
                "restricted-cross": {"hasPlatformVersion": False, "hasLowEntropy": True, "microtaskBeforeResolution": True},
                "restricted-cross-with-allow": {"hasPlatformVersion": False, "hasLowEntropy": True, "microtaskBeforeResolution": True},
            }, policy_result

            # This separate response policy includes both serialized origins. The explicit child allow attribute
            # remains within the parent's policy, so high-entropy and all low-entropy fields are available.
            switch(test_tab)
            command("url", {"url": f"http://127.0.0.1:{server_port}{UA_CH_POLICY_ALLOWED_CHILD_URL}"})
            allowed_child_result = command("execute/async", {
                "script": """
                    const done = arguments[0];
                    let timeout;
                    const receive = event => {
                        if (event.data?.type !== 'ua-ch-result' || event.data.frame !== 'explicitly-allowed-child') return;
                        clearTimeout(timeout);
                        window.removeEventListener('message', receive);
                        done(event.data);
                    };
                    window.addEventListener('message', receive);
                    document.querySelector('iframe').contentWindow.postMessage('probe-ua-ch', '*');
                    timeout = setTimeout(() => { window.removeEventListener('message', receive); done({ timeout: true }); }, 5000);
                """,
                "args": [],
            })
            assert not allowed_child_result.get("timeout"), allowed_child_result
            assert allowed_child_result["hasPlatformVersion"] is True, allowed_child_result
            assert allowed_child_result["hasLowEntropy"] is True, allowed_child_result
            assert allowed_child_result["microtaskBeforeResolution"] is True, allowed_child_result

            # Cache one native response, then request the exact same URL under a profile with a different UA and
            # Client Hints. The endpoint is fresh-cacheable and intentionally has no Vary header.
            switch(test_tab)
            cache_url = f"http://127.0.0.1:{server_port}{CACHE_HOLDER_URL}"

            def load_cached_identity_response():
                command("url", {"url": cache_url})
                return command("execute/async", {
                    "script": "const done = arguments[0]; const check = () => { try { done(JSON.parse(document.body.textContent)); } catch { setTimeout(check, 10); } }; check();",
                    "args": [],
                })

            def cache_request_count():
                with lock:
                    return sum(item["path"].startswith(CACHE_IDENTITY_URL) for item in requests)

            cache_native = load_cached_identity_response()
            cache_hits_after_native = cache_request_count()
            # Ladybird's native identity deliberately emits its own Chromium-like Client Hints. Use the
            # actual native echo as the baseline instead of assuming native means no Sec-CH-UA headers.
            native_cache_baseline = {
                "userAgent": native["echo"]["userAgent"],
                "secChUa": native["echo"]["secChUa"],
                "secChUaPlatform": native["echo"]["secChUaPlatform"],
                "secChUaMobile": native["echo"]["secChUaMobile"],
            }
            assert cache_native == native_cache_baseline, (cache_native, native_cache_baseline)
            cache_native_again = load_cached_identity_response()
            assert cache_native_again == cache_native, cache_native_again
            assert cache_request_count() == cache_hits_after_native, "native cache fixture did not reuse its fresh response"
            cache_tab = next(tab for tab in state()["tabs"] if CACHE_HOLDER_URL in tab["url"])["tabId"]

            # 2. A global default profile, and a site rule giving localhost a Firefox identity.
            initial_identity_state = state()
            configuration = initial_identity_state["configuration"]
            expected_revision = initial_identity_state["revision"]
            profile_ids = {profile["id"] for profile in configuration["profiles"]}
            assert {"chrome-windows-desktop", "firefox-windows-desktop"} <= profile_ids, profile_ids
            configuration["defaultProfileId"] = "chrome-windows-desktop"
            chrome_profile = next(profile for profile in configuration["profiles"] if profile["id"] == "chrome-windows-desktop")
            chrome_profile["clientHints"] = {
                "brands": [
                    {"name": "Not)A;Brand", "version": "99"},
                    {"name": "Chromium", "version": "159"},
                    {"name": "Google Chrome", "version": "159"},
                ],
                "fullVersionList": [
                    {"name": "Not)A;Brand", "version": "99.0.0.0"},
                    {"name": "Chromium", "version": "159.0.0.0"},
                    {"name": "Google Chrome", "version": "159.0.0.0"},
                ],
                "mobile": False,
                "platform": "Windows",
                "platformVersion": "10.0.0",
                "architecture": "x86",
                "bitness": "64",
                "model": "",
                "wow64": False,
                "formFactors": ["Desktop", "Tablet"],
            }
            empty_factors_profile = json.loads(json.dumps(chrome_profile))
            empty_factors_profile["id"] = "chrome-empty-form-factors"
            empty_factors_profile["label"] = "Chrome Empty Form Factors"
            empty_factors_profile["clientHints"]["formFactors"] = []
            configuration["profiles"].append(empty_factors_profile)
            configuration["siteRules"] = [{
                "id": "localhost-firefox",
                "order": 0,
                "enabled": True,
                "hostPattern": "localhost",
                "pathGlob": "*",
                "action": "profile",
                "profileId": "firefox-windows-desktop",
            }, {
                "id": "redirect-start-chrome",
                "order": 1,
                "enabled": True,
                "hostPattern": "127.0.0.1",
                "pathGlob": f"{IDENTITY_REDIRECT_CHROME_START}*",
                "action": "profile",
                "profileId": "chrome-windows-desktop",
            }, {
                "id": "redirect-target-firefox",
                "order": 2,
                "enabled": True,
                "hostPattern": "127.0.0.1",
                "pathGlob": f"{IDENTITY_REDIRECT_FIREFOX_TARGET}*",
                "action": "profile",
                "profileId": "firefox-windows-desktop",
            }, {
                "id": "identity-policy-edit-start",
                "order": 5,
                "enabled": True,
                "hostPattern": "127.0.0.1",
                "pathGlob": f"{IDENTITY_POLICY_EDIT_START}*",
                "action": "profile",
                "profileId": "chrome-windows-desktop",
            }, {
                "id": "identity-policy-edit-target",
                "order": 6,
                "enabled": True,
                "hostPattern": "127.0.0.1",
                "pathGlob": f"{IDENTITY_POLICY_EDIT_TARGET}*",
                "action": "profile",
                "profileId": "firefox-windows-desktop",
            }, {
                "id": "identity-cancel-start",
                "order": 7,
                "enabled": True,
                "hostPattern": "127.0.0.1",
                "pathGlob": f"{IDENTITY_CANCEL_START}*",
                "action": "profile",
                "profileId": "chrome-windows-desktop",
            }, {
                "id": "redirect-start-native",
                "order": 8,
                "enabled": True,
                "hostPattern": "127.0.0.1",
                "pathGlob": f"{IDENTITY_REDIRECT_NATIVE_START}*",
                "action": "native",
            }, {
                "id": "redirect-target-chrome",
                "order": 9,
                "enabled": True,
                "hostPattern": "127.0.0.1",
                "pathGlob": f"{IDENTITY_REDIRECT_CHROME_TARGET}*",
                "action": "profile",
                "profileId": "chrome-windows-desktop",
            }]
            saved = identity_message("saveIdentityConfiguration", {"configuration": configuration, "expectedRevision": expected_revision}, "identityState", "data.configuration.defaultProfileId === 'chrome-windows-desktop'")
            assert "error" not in saved, saved
            assert saved["configuration"]["defaultProfileId"] == "chrome-windows-desktop", saved["configuration"]
            expected_revision = saved["revision"]

            # A second editor loaded the original revision before the first editor's save. Its stale whole-policy
            # write must fail without restoring the old default or changing the accepted revision.
            stale_configuration = json.loads(json.dumps(configuration))
            stale_configuration["defaultProfileId"] = "firefox-windows-desktop"
            stale_save = identity_message(
                "saveIdentityConfiguration",
                {"configuration": stale_configuration, "expectedRevision": initial_identity_state["revision"]},
                "identityError",
                "data.operation === 'save' && data.message.includes('changed in another editor')",
            )
            assert stale_save.get("error", {}).get("operation") == "save", stale_save
            assert "changed in another editor" in stale_save["error"].get("message", ""), stale_save
            after_stale_save = state()
            assert after_stale_save["revision"] == expected_revision, after_stale_save
            assert after_stale_save["configuration"]["defaultProfileId"] == "chrome-windows-desktop", after_stale_save

            def collect_worker_policy(handle, endpoint, shared_run, shared_name):
                switch(handle)
                command("url", {"url": f"http://127.0.0.1:{server_port}{endpoint}"})
                return command("execute/async", {
                    "script": """
                        const [sharedRun, sharedName, done] = arguments;
                        const probeDedicated = url => new Promise((resolve, reject) => {
                            const worker = new Worker(url);
                            worker.onmessage = event => resolve(event.data);
                            worker.onerror = () => reject(new Error('dedicated worker policy probe failed'));
                            worker.postMessage('probe');
                        });
                        const probeShared = (run, name) => new Promise((resolve, reject) => {
                            const worker = new SharedWorker(`/ua-ch-policy-shared.js?run=${encodeURIComponent(run)}`, name);
                            worker.port.onmessage = event => resolve(event.data);
                            worker.onerror = () => reject(new Error('shared worker policy probe failed'));
                            worker.port.postMessage('probe');
                        });
                        (async () => ({
                            dedicated: await probeDedicated('/ua-ch-policy-dedicated.js?nested=1'),
                            shared: await probeShared(sharedRun, sharedName),
                        }))().then(done, error => done({ error: String(error) }));
                    """,
                    "args": [shared_run, shared_name],
                })

            # WorkerNavigator exposes the same high-entropy API, but access must follow the owner's effective document
            # policy. A dedicated worker and its nested child inherit a denied owner policy. A later allowed owner of
            # the same SharedWorker cannot broaden access; all registered owners must allow. A separate shared worker
            # with only an allowed owner remains allowed.
            mixed_shared_run = uuid.uuid4().hex
            denied_workers = collect_worker_policy(test_tab, "/ua-ch-worker-policy-denied", mixed_shared_run, "ua-ch-mixed-owner-policy")
            assert "error" not in denied_workers, denied_workers
            assert denied_workers["dedicated"]["hasPlatformVersion"] is False, denied_workers
            assert denied_workers["dedicated"]["hasFormFactors"] is False, denied_workers
            assert denied_workers["dedicated"]["lowEntropy"] is True, denied_workers
            assert denied_workers["dedicated"]["nested"]["hasPlatformVersion"] is False, denied_workers
            assert denied_workers["dedicated"]["nested"]["hasFormFactors"] is False, denied_workers
            assert denied_workers["dedicated"]["nested"]["lowEntropy"] is True, denied_workers
            assert denied_workers["shared"] == {"hasPlatformVersion": False, "hasFormFactors": False, "lowEntropy": True}, denied_workers

            allowed_workers = collect_worker_policy(control_tab, "/ua-ch-worker-policy-allowed", mixed_shared_run, "ua-ch-mixed-owner-policy")
            assert "error" not in allowed_workers, allowed_workers
            assert allowed_workers["dedicated"]["hasPlatformVersion"] is True, allowed_workers
            assert allowed_workers["dedicated"]["hasFormFactors"] is True, allowed_workers
            assert allowed_workers["dedicated"]["lowEntropy"] is True, allowed_workers
            assert allowed_workers["dedicated"]["nested"]["hasPlatformVersion"] is True, allowed_workers
            assert allowed_workers["dedicated"]["nested"]["hasFormFactors"] is True, allowed_workers
            assert allowed_workers["dedicated"]["nested"]["lowEntropy"] is True, allowed_workers
            assert allowed_workers["shared"] == {"hasPlatformVersion": False, "hasFormFactors": False, "lowEntropy": True}, allowed_workers

            # Also cover the inverse connection order: a worker that was initially allowed must
            # become denied once a disallowed owner joins. Data already returned to the first
            # owner cannot be revoked, but subsequent calls use the conservative owner intersection.
            reverse_shared_run = uuid.uuid4().hex
            allowed_first = collect_worker_policy(control_tab, "/ua-ch-worker-policy-allowed", reverse_shared_run, "ua-ch-reverse-owner-policy")
            assert "error" not in allowed_first, allowed_first
            assert allowed_first["shared"] == {"hasPlatformVersion": True, "hasFormFactors": True, "lowEntropy": True}, allowed_first
            denied_second = collect_worker_policy(test_tab, "/ua-ch-worker-policy-denied", reverse_shared_run, "ua-ch-reverse-owner-policy")
            assert "error" not in denied_second, denied_second
            assert denied_second["shared"] == {"hasPlatformVersion": False, "hasFormFactors": False, "lowEntropy": True}, denied_second

            allowed_only_run = uuid.uuid4().hex
            allowed_only_workers = collect_worker_policy(control_tab, "/ua-ch-worker-policy-allowed", allowed_only_run, "ua-ch-allowed-only-policy")
            assert "error" not in allowed_only_workers, allowed_only_workers
            assert allowed_only_workers["shared"] == {"hasPlatformVersion": True, "hasFormFactors": True, "lowEntropy": True}, allowed_only_workers

            if form_factors_only:
                multi_value = collect("127.0.0.1", "explicit formFactors")
                expect_identity(multi_value, "explicit formFactors", CHROME_WINDOWS_UA, chromium=True)

                page_tab = next((tab for tab in state()["tabs"] if "/page?run=" in tab["url"] and "127.0.0.1" in tab["url"]), None)
                assert page_tab is not None, f"formFactors page tab was not present in identity state: {state()['tabs']}"
                page_tab_id = page_tab["tabId"]
                empty_factors_override = identity_message("setTabIdentity", {"tabId": page_tab_id, "action": "profile", "profileId": "chrome-empty-form-factors", "reload": False}, "identityState", f"data.tabs.some(tab => tab.tabId === {page_tab_id} && tab.override === 'profile')")
                assert "error" not in empty_factors_override, empty_factors_override
                explicit_empty = collect("127.0.0.1", "explicit empty formFactors")
                expect_identity(explicit_empty, "explicit empty formFactors", CHROME_WINDOWS_UA, chromium=True, form_factors=())
                reset_override = identity_message("setTabIdentity", {"tabId": page_tab_id, "action": "default", "reload": False}, "identityState", f"data.tabs.some(tab => tab.tabId === {page_tab_id} && tab.override === undefined)")
                assert "error" not in reset_override, reset_override

                status, payload, raw = helpers["request"](port, "DELETE", f"/session/{session}")
                assert status == 200, f"Delete Session failed: {raw}"
                session = None
                print("PASS: explicit and empty formFactors match across document, frame, dedicated worker, and shared worker")
                return

            # Google JSON import is a read-only preview followed by an explicit append. Unsupported rows and
            # sections are visible before confirmation; the apply handler reparses the original JSON and appends
            # against the current policy revision instead of accepting renderer-built profiles.
            google_source = json.dumps({
                "UserAgents": [
                    {"title": "Imported preview profile", "ua_string": "Mozilla/5.0 (Fixture)"},
                    {"title": "Imported spaced suffix", "ua_string": "FixtureSuffix/1", "append_to_default_ua": True},
                    {"title": "Managed row", "ua_string": "Ignored/1", "is_managed": True},
                ],
                "PermanentSpoofs": [{"domain": "example.test"}],
                "OtherSettings": {"spoof_per_tab": True},
            })
            before_google_import = state()
            switch(control_tab)
            command("url", {"url": "about:identity"})
            google_apply = command("execute/async", {
                "script": """
                const [source, done] = arguments;
                const deadline = Date.now() + 15000;
                const waitForPolicy = () => {
                    if (document.getElementById('identity-controls')?.disabled) {
                        if (Date.now() >= deadline) return done({ error: 'identity policy controls did not finish loading' });
                        setTimeout(waitForPolicy, 20);
                        return;
                    }
                    const textarea = document.getElementById('transfer');
                    textarea.value = source;
                    textarea.dispatchEvent(new Event('input', { bubbles: true }));
                    window.confirm = () => true;
                    const finishPreview = () => {
                        const preview = document.getElementById('google-import-preview-result').textContent;
                        const apply = document.getElementById('google-import-apply');
                        if (!preview.includes('replacement or space-separated suffix profile') || !preview.includes('Space-separated suffix') || apply.disabled) {
                            if (Date.now() >= deadline) return done({ error: 'Google preview did not become applicable', preview });
                            setTimeout(finishPreview, 10);
                            return;
                        }
                        if (!preview.includes('explicitly marked managed') || !preview.includes('PermanentSpoofs')) {
                            done({ error: 'preview did not show supported-profile omissions', preview });
                            return;
                        }
                        const receive = event => {
                            if (event.detail.name !== 'identityState') return;
                            const data = event.detail.data;
                            if (!data.configuration?.profiles?.some(profile => profile.label === 'Imported preview profile')) return;
                            document.removeEventListener('WebUIMessage', receive);
                            done({ preview, data });
                        };
                        document.addEventListener('WebUIMessage', receive);
                        apply.click();
                    };
                    document.getElementById('google-import-preview').click();
                    finishPreview();
                };
                waitForPolicy();
                """,
                "args": [google_source],
            })
            assert "error" not in google_apply, google_apply
            imported_state = google_apply["data"]
            assert imported_state["revision"] == before_google_import["revision"] + 1, imported_state
            assert imported_state["configuration"]["defaultProfileId"] == before_google_import["configuration"]["defaultProfileId"], imported_state
            assert imported_state["configuration"]["siteRules"] == before_google_import["configuration"]["siteRules"], imported_state
            imported = [profile for profile in imported_state["configuration"]["profiles"] if profile["label"] == "Imported preview profile"]
            assert len(imported) == 1 and imported[0]["mode"] == "replace" and imported[0]["userAgent"] == "Mozilla/5.0 (Fixture)", imported
            imported_suffix = [profile for profile in imported_state["configuration"]["profiles"] if profile["label"] == "Imported spaced suffix"]
            assert len(imported_suffix) == 1 and imported_suffix[0]["mode"] == "append" and imported_suffix[0]["userAgent"] == "FixtureSuffix/1" and imported_suffix[0]["appendWithSpace"] is True, imported_suffix
            assert not any(profile["label"] == "Managed row" for profile in imported_state["configuration"]["profiles"]), imported_state

            # The native editor must preserve the imported separator through an explicit save and policy reload.
            edit_suffix = command("execute/async", {
                "script": """
                const [label, done] = arguments;
                const row = [...document.querySelectorAll('#profiles tr')].find(row => row.cells[1]?.textContent === label);
                if (!row) return done({ error: 'imported suffix row was not rendered' });
                row.querySelector('button')?.click();
                const mode = document.getElementById('profile-mode');
                const spaced = document.getElementById('profile-append-space');
                if (mode.value !== 'append' || !spaced.checked) return done({ error: 'editor did not restore the append-space selection' });
                const receive = event => {
                    if (event.detail.name !== 'identityState') return;
                    const profile = event.detail.data.configuration?.profiles?.find(item => item.label === label);
                    if (!profile) return;
                    clearTimeout(timeout);
                    document.removeEventListener('WebUIMessage', receive);
                    done({ profile });
                };
                const timeout = setTimeout(() => {
                    document.removeEventListener('WebUIMessage', receive);
                    done({ error: 'saving edited suffix timed out' });
                }, 15000);
                document.addEventListener('WebUIMessage', receive);
                document.getElementById('profile-save').click();
                """,
                "args": ["Imported spaced suffix"],
            })
            assert "error" not in edit_suffix and edit_suffix["profile"].get("appendWithSpace") is True, edit_suffix
            reloaded_suffix = command("execute/async", {
                "script": """
                const [label, done] = arguments;
                const receive = event => {
                    if (event.detail.name !== 'identityState') return;
                    const profile = event.detail.data.configuration?.profiles?.find(item => item.label === label);
                    if (!profile) return;
                    document.removeEventListener('WebUIMessage', receive);
                    done({ profile });
                };
                document.addEventListener('WebUIMessage', receive);
                document.getElementById('reload-policy').click();
                """,
                "args": ["Imported spaced suffix"],
            })
            assert reloaded_suffix["profile"].get("appendWithSpace") is True, reloaded_suffix

            # Select the imported profile using the real tab UI, then observe both the actual loopback request and
            # page navigator value. Applying to this tab does not alter the browser-wide default.
            suffix_tab = next((tab for tab in imported_state["tabs"] if f"127.0.0.1:{server_port}" in tab["url"]), None)
            assert suffix_tab is not None, imported_state["tabs"]
            select_suffix = command("execute/async", {
                "script": """
                const [tabId, profileId, done] = arguments;
                const deadline = Date.now() + 15000;
                let applied = false;
                const receive = event => {
                    if (event.detail.name !== 'identityState') return;
                    const tab = event.detail.data.tabs?.find(item => item.tabId === tabId);
                    if (!tab || tab.override !== 'profile' || tab.overrideProfileId !== profileId) return;
                    clearTimeout(timeout);
                    document.removeEventListener('WebUIMessage', receive);
                    done({ tab });
                };
                const timeout = setTimeout(() => {
                    document.removeEventListener('WebUIMessage', receive);
                    done({ error: 'tab profile apply did not return an updated identity state' });
                }, 15000);
                document.addEventListener('WebUIMessage', receive);
                const selectProfile = () => {
                    if (applied) return;
                    const tabSelect = document.getElementById('tab-select');
                    const profileSelect = document.getElementById('tab-profile');
                    if (document.getElementById('identity-controls').disabled || ![...tabSelect.options].some(option => option.value === String(tabId)) || ![...profileSelect.options].some(option => option.value === `profile:${profileId}`)) {
                        if (Date.now() >= deadline) {
                            document.removeEventListener('WebUIMessage', receive);
                            return done({ error: 'tab/profile selectors did not become ready' });
                        }
                        setTimeout(selectProfile, 20);
                        return;
                    }
                    if (tabSelect.value !== String(tabId)) {
                        tabSelect.value = String(tabId);
                        tabSelect.dispatchEvent(new Event('change', { bubbles: true }));
                        setTimeout(selectProfile, 20);
                        return;
                    }
                    profileSelect.value = `profile:${profileId}`;
                    applied = true;
                    document.getElementById('tab-apply').click();
                };
                selectProfile();
                """,
                "args": [suffix_tab["tabId"], imported_suffix[0]["id"]],
            })
            assert "error" not in select_suffix, select_suffix
            imported_suffix_result = collect("127.0.0.1", "Google spaced suffix")
            expected_suffix_ua = f"{native_ua} FixtureSuffix/1"
            assert imported_suffix_result["page"]["userAgent"] == expected_suffix_ua, imported_suffix_result["page"]
            assert imported_suffix_result["frame"]["userAgent"] == expected_suffix_ua, imported_suffix_result["frame"]
            assert all(record["userAgent"] == expected_suffix_ua for record in imported_suffix_result["requests"]), imported_suffix_result["requests"]
            assert imported_suffix_result["echo"]["userAgent"] == expected_suffix_ua, imported_suffix_result["echo"]

            # Restore the target tab's pre-import identity so the later redirect/site-rule cases keep their own
            # original precedence conditions. The already committed suffix document is left untouched.
            original_override = suffix_tab.get("override")
            original_override_profile_id = suffix_tab.get("overrideProfileId")
            if original_override == "profile":
                restore_action = "profile"
                restore_data = {"tabId": suffix_tab["tabId"], "action": "profile", "profileId": original_override_profile_id, "reload": False}
                restore_accept = f"data.tabs.some(tab => tab.tabId === {suffix_tab['tabId']} && tab.override === 'profile' && tab.overrideProfileId === {json.dumps(original_override_profile_id)})"
            elif original_override == "native":
                restore_action = "native"
                restore_data = {"tabId": suffix_tab["tabId"], "action": "native", "reload": False}
                restore_accept = f"data.tabs.some(tab => tab.tabId === {suffix_tab['tabId']} && tab.override === 'native')"
            else:
                restore_action = "default"
                restore_data = {"tabId": suffix_tab["tabId"], "action": "default", "reload": False}
                restore_accept = f"data.tabs.some(tab => tab.tabId === {suffix_tab['tabId']} && tab.override === undefined)"
            restored_identity = identity_message("setTabIdentity", restore_data, "identityState", restore_accept)
            assert "error" not in restored_identity, {"action": restore_action, "result": restored_identity}

            # An apply using the pre-preview revision is rejected and cannot append a duplicate or undo settings.
            before_stale_google = state()
            assert before_stale_google["revision"] > before_google_import["revision"], before_stale_google
            stale_google_apply = identity_message(
                "applyGoogleIdentityImport",
                {"json": google_source, "expectedRevision": before_google_import["revision"]},
                "identityError",
                "data.operation === 'Google import' && data.currentRevision !== undefined",
            )
            assert "error" in stale_google_apply, stale_google_apply
            after_stale_google = state()
            assert after_stale_google["revision"] == before_stale_google["revision"], after_stale_google
            assert after_stale_google["configuration"] == before_stale_google["configuration"], after_stale_google
            before_tab_overrides = sorted((tab["tabId"], tab.get("override"), tab.get("overrideProfileId")) for tab in before_stale_google["tabs"])
            after_tab_overrides = sorted((tab["tabId"], tab.get("override"), tab.get("overrideProfileId")) for tab in after_stale_google["tabs"])
            assert after_tab_overrides == before_tab_overrides, {"before": before_tab_overrides, "after": after_tab_overrides}
            assert sum(profile["label"] == "Imported preview profile" for profile in after_stale_google["configuration"]["profiles"]) == 1, after_stale_google
            assert sum(profile["label"] == "Imported spaced suffix" for profile in after_stale_google["configuration"]["profiles"]) == 1, after_stale_google

            # Google-format export is deliberately a profile-only subset. Round-trip its generated UserAgents
            # through the real native preview importer and verify that an imported literal Replace profile survives.
            switch(control_tab)
            command("url", {"url": "about:identity"})
            google_export_roundtrip = command("execute/async", {
                "script": """
                    const done = arguments[0];
                    const deadline = Date.now() + 10000;
                    const fail = message => done({ error: message });
                    const waitFor = (predicate, label) => new Promise((resolve, reject) => {
                        const poll = () => {
                            if (predicate()) return resolve();
                            if (Date.now() >= deadline) return reject(new Error(`Timed out waiting for ${label}`));
                            setTimeout(poll, 20);
                        };
                        poll();
                    });
                    const setField = (id, value) => {
                        const field = document.getElementById(id);
                        field.value = value;
                        field.dispatchEvent(new Event('input', { bubbles: true }));
                    };
                    const poll = () => {
                        const button = document.getElementById('google-export');
                        if (!button || !document.getElementById('transfer')) {
                            if (Date.now() >= deadline) return fail('identity UI did not load');
                            return setTimeout(poll, 20);
                        }
                        (async () => {
                            try {
                                await waitFor(() => !!document.getElementById('profile-save')
                                    && [...document.querySelectorAll('#profiles tr')].some(row => row.textContent.includes('Imported preview profile')),
                                    'loaded identity policy');
                                setField('profile-label', 'Duplicate Google export profile');
                                setField('profile-group', 'Custom');
                                setField('profile-mode', 'replace');
                                setField('profile-ua', 'Mozilla/5.0 (Fixture)');
                                document.getElementById('profile-save').click();
                                await waitFor(() => document.getElementById('status').textContent.includes('Saved Duplicate Google export profile'), 'duplicate profile save');

                                // A rejected form save leaves a local draft in the page model. Export must validate
                                // that draft again instead of trusting that it was accepted by the native store.
                                setField('profile-label', 'Invalid Google export profile');
                                setField('profile-group', 'Custom');
                                setField('profile-mode', 'replace');
                                setField('profile-ua', 'Bad' + String.fromCharCode(1) + 'Agent');
                                document.getElementById('profile-save').click();
                                await waitFor(() => document.getElementById('status').textContent.includes('Could not save'), 'invalid profile rejection');

                                button.click();
                                const exportText = document.getElementById('transfer').value;
                                const details = document.getElementById('google-export-result').textContent;
                                let parsed;
                                try { parsed = JSON.parse(exportText); } catch { return fail('Google export was not JSON'); }
                                const matchingRows = parsed.UserAgents?.filter(profile => profile.ua_string === 'Mozilla/5.0 (Fixture)') || [];
                                if (!parsed.UserAgents?.some(profile => profile.title === 'Imported preview profile'))
                                    return fail(`imported literal profile missing from export: ${details}`);
                                if (matchingRows.length !== 1 || matchingRows[0].title !== 'Imported preview profile')
                                    return fail(`duplicate User-Agent was not collapsed in first-profile order: ${JSON.stringify(matchingRows)}`);
                                if (parsed.PermanentSpoofs !== undefined)
                                    return fail('site rules were unexpectedly exported as Google permanent spoofs');
                                if (parsed.UserAgents.some(profile => !profile.title || !profile.ua_string || !profile.badge))
                                    return fail('export contains a row rejected by the target import schema');
                                if (parsed.UserAgents.some(profile => profile.title === 'Invalid Google export profile'))
                                    return fail('invalid rejected local draft leaked into the export');
                                if (!details.includes('Invalid Google export profile') || !details.includes('collapses duplicate User-Agent'))
                                    return fail(`export omission summary did not identify invalid and duplicate drafts: ${details}`);
                                done({ details, rows: parsed.UserAgents.length, exportText });
                            } catch (error) { fail(String(error)); }
                        })();
                    };
                    poll();
                """,
                "args": [],
            })
            assert "error" not in google_export_roundtrip, google_export_roundtrip
            assert google_export_roundtrip["rows"] > 0, google_export_roundtrip
            exported_google = json.loads(google_export_roundtrip["exportText"])
            duplicate_index = next(index for index, profile in enumerate(exported_google["UserAgents"]) if profile["title"] == "Imported preview profile")
            exported_user_agent = exported_google["UserAgents"][duplicate_index]["ua_string"]
            before_export_preview = state()
            native_export_preview = command("execute/async", {
                "script": """
                const [source, duplicateIndex, userAgent, done] = arguments;
                const originalSend = ladybird.sendMessage;
                let requestId = null;
                let completed = false;
                const finish = (value, error = false) => {
                    if (completed) return;
                    completed = true;
                    clearTimeout(timeout);
                    document.removeEventListener('WebUIMessage', receive);
                    ladybird.sendMessage = originalSend;
                    done(error ? { error: value } : value);
                };
                const receive = event => {
                    if (event.detail.name !== 'identityGoogleImportPreview' || requestId === null || event.detail.data.requestId !== requestId) return;
                    const preview = event.detail.data;
                    if (preview.profiles.some(profile => profile.userAgent === userAgent))
                        return finish('native preview proposed an already installed literal profile again', true);
                    if (!preview.diagnostics.some(item => item.path === `UserAgents[${duplicateIndex}]` && item.kind === 'skipped-profile' && item.message.includes('equivalent profile')))
                        return finish(`fresh native preview did not diagnose the installed literal row as a duplicate: ${JSON.stringify(preview.diagnostics)}`, true);
                    finish({ preview });
                };
                const timeout = setTimeout(() => finish('fresh native Google preview response timed out', true), 10000);
                document.addEventListener('WebUIMessage', receive);
                ladybird.sendMessage = function(name, data) {
                    if (name === 'previewGoogleIdentityImport') requestId = data.requestId;
                    return originalSend.call(ladybird, name, data);
                };
                const field = document.getElementById('transfer');
                field.value = source;
                field.dispatchEvent(new Event('input', { bubbles: true }));
                document.getElementById('google-import-preview').click();
                """,
                "args": [google_export_roundtrip["exportText"], duplicate_index, exported_user_agent],
            })
            assert "error" not in native_export_preview, native_export_preview
            after_export_preview = state()
            assert after_export_preview["revision"] == before_export_preview["revision"], after_export_preview
            assert after_export_preview["configuration"] == before_export_preview["configuration"], after_export_preview
            before_export_overrides = sorted((tab["tabId"], tab.get("override"), tab.get("overrideProfileId")) for tab in before_export_preview["tabs"])
            after_export_overrides = sorted((tab["tabId"], tab.get("override"), tab.get("overrideProfileId")) for tab in after_export_preview["tabs"])
            assert after_export_overrides == before_export_overrides, {"before": before_export_overrides, "after": after_export_overrides}

            # A navigation resolves its identity at the starting URL. Conflicting target rules must not change
            # redirect-hop headers; a new direct navigation to that target resolves the target's current rule.
            def navigate_and_get_run_records(path):
                run = uuid.uuid4().hex[:8]
                switch(test_tab)
                command("url", {"url": f"http://127.0.0.1:{server_port}{path}?run={run}"})
                with lock:
                    records = [item for item in requests if f"run={run}" in item["path"] and item["host"] == "127.0.0.1"]
                return records

            def committed_identity():
                return command("execute/async", {
                    "script": "const done = arguments[0]; const check = () => window.committedIdentity ? done(window.committedIdentity) : setTimeout(check, 10); check();",
                    "args": [],
                })

            def paths_for(records):
                return [urlsplit(item["path"]).path for item in records if urlsplit(item["path"]).path != "/echo"]

            chrome_redirect = navigate_and_get_run_records(IDENTITY_REDIRECT_CHROME_START)
            assert paths_for(chrome_redirect) == [IDENTITY_REDIRECT_CHROME_START, IDENTITY_REDIRECT_FIREFOX_TARGET], chrome_redirect
            for record in chrome_redirect:
                assert record["userAgent"] == CHROME_WINDOWS_UA, chrome_redirect
                assert '"Chromium";v="159"' in (record["secChUa"] or ""), chrome_redirect
                assert record["secChUaPlatform"] == '"Windows"' and record["secChUaMobile"] == "?0", chrome_redirect
            assert committed_identity()["userAgent"] == CHROME_WINDOWS_UA, "committed document did not retain the navigation's starting identity"

            direct_firefox = navigate_and_get_run_records(IDENTITY_REDIRECT_FIREFOX_TARGET)
            assert paths_for(direct_firefox) == [IDENTITY_REDIRECT_FIREFOX_TARGET], direct_firefox
            direct_firefox_request = next(item for item in direct_firefox if urlsplit(item["path"]).path == IDENTITY_REDIRECT_FIREFOX_TARGET)
            assert direct_firefox_request["userAgent"] == FIREFOX_WINDOWS_UA, direct_firefox
            assert direct_firefox_request["secChUa"] is None and direct_firefox_request["secChUaPlatform"] is None and direct_firefox_request["secChUaMobile"] is None, direct_firefox
            assert committed_identity()["userAgent"] == FIREFOX_WINDOWS_UA, "direct navigation did not commit its newly resolved identity"

            # Explicit native at the starting URL must also be frozen across the redirect, even though the target
            # selects Chrome. A later direct navigation to that target gets Chrome as a fresh resolution.
            native_redirect = navigate_and_get_run_records(IDENTITY_REDIRECT_NATIVE_START)
            assert paths_for(native_redirect) == [IDENTITY_REDIRECT_NATIVE_START, IDENTITY_REDIRECT_CHROME_TARGET], native_redirect
            for record in native_redirect:
                assert record["userAgent"] == native_cache_baseline["userAgent"] and record["secChUa"] == native_cache_baseline["secChUa"], native_redirect
            committed_native = committed_identity()
            assert committed_native["userAgent"] == native_cache_baseline["userAgent"], "explicit native identity was lost at document commit"

            # A browser-issued snapshot survives policy edits that happen while the initial response is pending.
            policy_edit_run = uuid.uuid4().hex[:8]
            policy_edit_started.clear()
            release_policy_edit.clear()
            switch(test_tab)
            command("execute/sync", {
                "script": "window.location.href = arguments[0]; return true;",
                "args": [f"http://127.0.0.1:{server_port}{IDENTITY_POLICY_EDIT_START}?run={policy_edit_run}"],
            })
            assert policy_edit_started.wait(timeout=5), "policy-edit navigation did not reach its held initial response"
            policy_edit_snapshot = state()
            policy_edit_configuration = json.loads(json.dumps(policy_edit_snapshot["configuration"]))
            policy_edit_configuration["siteRules"] = [
                {**rule, "profileId": "firefox-windows-desktop"} if rule["id"] == "identity-policy-edit-start" else rule
                for rule in policy_edit_configuration["siteRules"]
            ]
            saved = identity_message("saveIdentityConfiguration", {"configuration": policy_edit_configuration, "expectedRevision": policy_edit_snapshot["revision"]}, "identityState", "data.configuration.siteRules.some(rule => rule.id === 'identity-policy-edit-start' && rule.profileId === 'firefox-windows-desktop')")
            assert "error" not in saved, saved
            preserved_suffix = next((profile for profile in saved["configuration"]["profiles"] if profile["label"] == "Imported spaced suffix"), None)
            assert preserved_suffix is not None and preserved_suffix["mode"] == "append" and preserved_suffix.get("appendWithSpace") is True, saved["configuration"]
            expected_revision = saved["revision"]
            # identity_message switches WebDriver to the control tab; return to the navigating tab before checking
            # its URL, otherwise this reads about:identity and mistakes the fixture's selected window for a canceled
            # navigation.
            switch(test_tab)
            release_policy_edit.set()
            for _ in range(100):
                current_url = command("url", method="GET")
                if IDENTITY_POLICY_EDIT_TARGET in current_url:
                    break
                threading.Event().wait(0.05)
            else:
                raise AssertionError(f"held navigation did not commit its redirect target: {current_url}")
            with lock:
                policy_edit_records = [item for item in requests if f"run={policy_edit_run}" in item["path"]]
            assert paths_for(policy_edit_records) == [IDENTITY_POLICY_EDIT_START, IDENTITY_POLICY_EDIT_TARGET], policy_edit_records
            assert all(item["userAgent"] == CHROME_WINDOWS_UA for item in policy_edit_records), policy_edit_records
            assert committed_identity()["userAgent"] == CHROME_WINDOWS_UA, "policy edit changed the in-flight document identity"
            second_policy_edit_snapshot = state()
            second_policy_edit_configuration = json.loads(json.dumps(second_policy_edit_snapshot["configuration"]))
            second_policy_edit_configuration["siteRules"] = [
                {**rule, "profileId": "chrome-windows-desktop"} if rule["id"] == "identity-policy-edit-start" else rule
                for rule in second_policy_edit_configuration["siteRules"]
            ]
            saved = identity_message("saveIdentityConfiguration", {"configuration": second_policy_edit_configuration, "expectedRevision": second_policy_edit_snapshot["revision"]}, "identityState", "data.configuration.siteRules.some(rule => rule.id === 'identity-policy-edit-start' && rule.profileId === 'chrome-windows-desktop')")
            assert "error" not in saved, saved
            preserved_suffix = next((profile for profile in saved["configuration"]["profiles"] if profile["label"] == "Imported spaced suffix"), None)
            assert preserved_suffix is not None and preserved_suffix["mode"] == "append" and preserved_suffix.get("appendWithSpace") is True, saved["configuration"]
            expected_revision = saved["revision"]

            # The redirect document committed as Chrome even though policy now says Firefox for its final URL.
            # Workers created after that edit must inherit the committed document snapshot, not re-resolve policy.
            # Saving through identity_message selects the control tab, so return to the committed document first.
            switch(test_tab)
            late_workers_from_committed_document = command("execute/async", {
                "script": "const done = arguments[0]; try { if (typeof window.collectLateWorkers !== 'function') { done({ error: 'collectLateWorkers missing', href: location.href, readyState: document.readyState }); return; } window.collectLateWorkers().then(done, error => done({ error: String(error), href: location.href })); } catch (error) { done({ error: String(error), href: location.href }); }",
                "args": [],
            })
            assert "error" not in late_workers_from_committed_document, late_workers_from_committed_document
            for worker_kind in ("dedicated", "shared"):
                late_worker = late_workers_from_committed_document[worker_kind]
                assert late_worker["navigator"]["userAgent"] == CHROME_WINDOWS_UA, late_workers_from_committed_document
                assert late_worker["echo"]["userAgent"] == CHROME_WINDOWS_UA, late_workers_from_committed_document
            nested_late_worker = late_workers_from_committed_document["dedicated"]["nested"]
            assert nested_late_worker["navigator"]["userAgent"] == CHROME_WINDOWS_UA, late_workers_from_committed_document
            assert nested_late_worker["echo"]["userAgent"] == CHROME_WINDOWS_UA, late_workers_from_committed_document

            # A fresh navigation to that same final URL resolves the current Firefox rule. Its same-named shared
            # worker must be partitioned away from the Chrome worker owned by the prior committed document.
            fresh_target_navigation = navigate_and_get_run_records(IDENTITY_POLICY_EDIT_TARGET)
            fresh_target_request = next(item for item in fresh_target_navigation if urlsplit(item["path"]).path == IDENTITY_POLICY_EDIT_TARGET)
            assert fresh_target_request["userAgent"] == FIREFOX_WINDOWS_UA, fresh_target_navigation
            fresh_target_document_echo = committed_identity()
            assert fresh_target_document_echo["userAgent"] == FIREFOX_WINDOWS_UA, fresh_target_document_echo
            fresh_target_workers = command("execute/async", {
                "script": "const done = arguments[0]; try { if (typeof window.collectLateWorkers !== 'function') { done({ error: 'collectLateWorkers missing', href: location.href, readyState: document.readyState }); return; } window.collectLateWorkers().then(done, error => done({ error: String(error), href: location.href })); } catch (error) { done({ error: String(error), href: location.href }); }",
                "args": [],
            })
            assert "error" not in fresh_target_workers, fresh_target_workers
            for worker_kind in ("dedicated", "shared"):
                fresh_worker = fresh_target_workers[worker_kind]
                assert fresh_worker["navigator"]["userAgent"] == FIREFOX_WINDOWS_UA, fresh_target_workers
                assert fresh_worker["echo"]["userAgent"] == FIREFOX_WINDOWS_UA, fresh_target_workers
            nested_fresh_worker = fresh_target_workers["dedicated"]["nested"]
            assert nested_fresh_worker["navigator"]["userAgent"] == FIREFOX_WINDOWS_UA, fresh_target_workers
            assert nested_fresh_worker["echo"]["userAgent"] == FIREFOX_WINDOWS_UA, fresh_target_workers

            # Superseding a held navigation cannot commit its old document snapshot over the replacement navigation.
            cancel_run = uuid.uuid4().hex[:8]
            cancel_navigation_started.clear()
            release_cancel_navigation.clear()
            # The tab registry reports committed URLs, not a navigation's pending destination. Capture the browser
            # tab ID from the committed target page before starting the held cancellation navigation.
            cancel_pre_navigation_state = state()
            test_tab_entry = next((tab for tab in cancel_pre_navigation_state["tabs"] if IDENTITY_POLICY_EDIT_TARGET in tab["url"]), None)
            assert test_tab_entry is not None, f"test tab missing before cancellation navigation: {cancel_pre_navigation_state['tabs']}"
            test_tab_id = test_tab_entry["tabId"]
            empty_factors_override = identity_message("setTabIdentity", {"tabId": test_tab_id, "action": "profile", "profileId": "chrome-empty-form-factors", "reload": False}, "identityState", f"data.tabs.some(tab => tab.tabId === {test_tab_id} && tab.override === 'profile')")
            assert "error" not in empty_factors_override, empty_factors_override
            switch(test_tab)
            empty_factors_result = collect("127.0.0.1", "explicit empty formFactors")
            expect_identity(empty_factors_result, "explicit empty formFactors", CHROME_WINDOWS_UA, chromium=True, form_factors=())
            reset_empty_factors_override = identity_message("setTabIdentity", {"tabId": test_tab_id, "action": "default", "reload": False}, "identityState", f"data.tabs.some(tab => tab.tabId === {test_tab_id} && tab.override === undefined)")
            assert "error" not in reset_empty_factors_override, reset_empty_factors_override
            switch(test_tab)
            command("execute/sync", {
                "script": "window.location.href = arguments[0]; return true;",
                "args": [f"http://127.0.0.1:{server_port}{IDENTITY_CANCEL_START}?run={cancel_run}"],
            })
            assert cancel_navigation_started.wait(timeout=5), "cancel fixture did not reach its held response"
            tab_override = identity_message("setTabIdentity", {"tabId": test_tab_id, "action": "profile", "profileId": "firefox-windows-desktop", "reload": False}, "identityState", f"data.tabs.some(tab => tab.tabId === {test_tab_id} && tab.override === 'profile')")
            assert "error" not in tab_override, tab_override
            survivor_run = uuid.uuid4().hex[:8]
            switch(test_tab)
            command("url", {"url": f"http://127.0.0.1:{server_port}{IDENTITY_CANCEL_SURVIVOR}?run={survivor_run}"})
            survivor_identity = committed_identity()
            assert survivor_identity["userAgent"] == FIREFOX_WINDOWS_UA, survivor_identity
            release_cancel_navigation.set()
            threading.Event().wait(0.2)
            current_url = command("url", method="GET")
            assert IDENTITY_CANCEL_SURVIVOR in current_url, f"canceled navigation committed after its replacement: {current_url}"
            with lock:
                assert not any(urlsplit(item["path"]).path == IDENTITY_CANCEL_TARGET and f"run={cancel_run}" in item["path"] for item in requests), requests
            reset_tab = identity_message("setTabIdentity", {"tabId": test_tab_id, "action": "default", "reload": False}, "identityState", f"data.tabs.some(tab => tab.tabId === {test_tab_id} && tab.override === undefined)")
            assert "error" not in reset_tab, reset_tab

            direct_chrome = navigate_and_get_run_records(IDENTITY_REDIRECT_CHROME_TARGET)
            assert paths_for(direct_chrome) == [IDENTITY_REDIRECT_CHROME_TARGET], direct_chrome
            direct_chrome_navigation = next(item for item in direct_chrome if urlsplit(item["path"]).path == IDENTITY_REDIRECT_CHROME_TARGET)
            assert direct_chrome_navigation["userAgent"] == CHROME_WINDOWS_UA, direct_chrome
            assert '"Chromium";v="159"' in (direct_chrome_navigation["secChUa"] or ""), direct_chrome
            assert direct_chrome_navigation["secChUaPlatform"] == '"Windows"' and direct_chrome_navigation["secChUaMobile"] == "?0", direct_chrome
            committed_document_echo = next(item for item in direct_chrome if "from=committed-document" in item["path"])
            assert committed_document_echo["userAgent"] == CHROME_WINDOWS_UA, committed_document_echo

            # The same cacheable URL must go to the server under a distinct identity even though the native cache
            # entry is still fresh. The identity-specific result must not replace the native cache entry either.
            switch(test_tab)
            cache_chrome = load_cached_identity_response()
            assert cache_chrome["userAgent"] == CHROME_WINDOWS_UA and cache_chrome["secChUa"], cache_chrome
            cache_hits_after_chrome = cache_request_count()
            assert cache_hits_after_chrome == cache_hits_after_native + 1, f"identity request incorrectly reused or stored a cross-identity response: {requests}"
            native_override = identity_message("setTabIdentity", {"tabId": cache_tab, "action": "native", "reload": False}, "identityState", f"data.tabs.some(tab => tab.tabId === {cache_tab} && tab.override === 'native')")
            assert "error" not in native_override, native_override
            switch(test_tab)
            cache_native_after_profile = load_cached_identity_response()
            assert cache_native_after_profile == cache_native, cache_native_after_profile
            assert cache_request_count() == cache_hits_after_chrome, "profile response contaminated the native cached representation"
            reset_cache_tab = identity_message("setTabIdentity", {"tabId": cache_tab, "action": "default", "reload": False}, "identityState", f"data.tabs.some(tab => tab.tabId === {cache_tab} && tab.override === undefined)")
            assert "error" not in reset_cache_tab, reset_cache_tab

            expect_identity(collect("127.0.0.1", "global profile"), "global profile", CHROME_WINDOWS_UA, chromium=True)
            expect_identity(collect("localhost", "site rule"), "site rule", FIREFOX_WINDOWS_UA, chromium=False)

            # 3. The policy persisted to the profile.
            stored = json.loads((Path(directory) / "config" / "Identity.json").read_text())
            assert stored["defaultProfileId"] == "chrome-windows-desktop" and stored["siteRules"][0]["id"] == "localhost-firefox", stored

            # 4. Diagnostics of the test tab name the winning rule.
            switch(test_tab)
            command("url", {"url": f"http://localhost:{server_port}/frame?diagnostics"})
            tabs = state()["tabs"]
            test_tab_entry = next(tab for tab in tabs if "/frame?diagnostics" in tab["url"])
            tab_id = test_tab_entry["tabId"]
            diagnostics = identity_message("loadIdentity", {"tabId": tab_id}, "identityState", "data.diagnostics !== undefined")["diagnostics"]
            assert diagnostics["provenance"] == "siteRule" and diagnostics["matchedRuleId"] == "localhost-firefox", diagnostics
            assert diagnostics["userAgent"] == FIREFOX_WINDOWS_UA and diagnostics["profileId"] == "firefox-windows-desktop", diagnostics
            preview = identity_message("previewIdentity", {"url": "https://example.com/"}, "identityPreview")
            assert preview["provenance"] == "profileDefault" and preview["userAgent"] == CHROME_WINDOWS_UA, preview

            # 5. A tab override wins over the default for that tab only, and shared workers are partitioned by identity.
            switched = identity_message("setTabIdentity", {"tabId": tab_id, "action": "profile", "profileId": "firefox-windows-desktop", "reload": False}, "identityState", f"data.tabs.some(tab => tab.tabId === {tab_id} && tab.override === 'profile')")
            assert "error" not in switched, switched
            overridden = collect("127.0.0.1", "tab override")
            expect_identity(overridden, "tab override", FIREFOX_WINDOWS_UA, chromium=False)

            other_tab = command("window/new", {"type": "tab"})["handle"]
            switch(other_tab)
            run = uuid.uuid4().hex[:8]
            command("url", {"url": f"http://127.0.0.1:{server_port}/page?run={run}"})
            other = command("execute/async", {
                "script": "const done = arguments[0]; window.collectIdentity().then(done, error => done({ error: String(error) }));",
                "args": [],
            })
            assert "error" not in other, other
            assert other["shared"]["navigator"]["userAgent"] == CHROME_WINDOWS_UA, f"shared worker of the default tab: {other['shared']}"
            assert other["shared"]["echo"]["userAgent"] == CHROME_WINDOWS_UA, other["shared"]["echo"]

            # 6. Clearing the override returns the tab to the policy.
            cleared = identity_message("setTabIdentity", {"tabId": tab_id, "action": "default", "reload": False}, "identityState", f"data.tabs.some(tab => tab.tabId === {tab_id} && tab.override === undefined)")
            assert "error" not in cleared, cleared
            expect_identity(collect("127.0.0.1", "cleared override"), "cleared override", CHROME_WINDOWS_UA, chromium=True)

            # Exercise out-of-order responses deterministically in the real about:identity UI. Intercept only this
            # fixture's outbound requests, synthesize an older state after a newer edit, and prove the newer select
            # and unsaved profile-form text survive both the stale response and the current request's old draft.
            switch(control_tab)
            command("url", {"url": "about:identity"})
            ui_race = command("execute/async", {
                "script": """
                const done = arguments[0];
                const originalSend = ladybird.sendMessage;
                let refreshRequestId = null;
                const startRace = () => {
                    const select = document.getElementById('default-profile');
                    if (!select || select.value !== 'profile:chrome-windows-desktop') { done({ error: 'identity UI did not refresh to expected persisted profile', href: location.href, value: select ? select.value : null }); return; }
                    const controls = document.getElementById('identity-controls');
                    let failedLoadRequestId = null;
                    ladybird.sendMessage = (name, data) => {
                        if (name === 'loadIdentity') failedLoadRequestId = data.requestId;
                    };
                    document.getElementById('reload-policy').click();
                    const disabledWhileLoading = controls.disabled;
                    document.dispatchEvent(new CustomEvent('WebUIMessage', { detail: {
                        name: 'identityError',
                        data: { requestId: failedLoadRequestId, operation: 'load', message: 'fixture load failure' },
                    } }));
                    const loadFailureRemainsDisabled = controls.disabled;
                    const loadFailureMessage = document.getElementById('status').textContent;
                    ladybird.sendMessage = originalSend;
                    if (!disabledWhileLoading || !loadFailureRemainsDisabled || !loadFailureMessage.includes('Reload policy and discard local edits')) {
                        done({ error: 'identity controls were not safely disabled across load failure', disabledWhileLoading, loadFailureRemainsDisabled, loadFailureMessage });
                        return;
                    }
                    const sent = [];
                    ladybird.sendMessage = (name, data) => sent.push({ name, data });
                    const deliver = (requestId, revision, defaultProfileId) => document.dispatchEvent(new CustomEvent('WebUIMessage', { detail: {
                        name: 'identityState',
                        data: {
                            requestId,
                            revision,
                            configuration: {
                                profiles: [
                                    { id: 'chrome-windows-desktop', label: 'Chrome fixture', group: 'Chrome', mode: 'replace', userAgent: 'ChromeFixture' },
                                    { id: 'firefox-windows-desktop', label: 'Firefox fixture', group: 'Firefox', mode: 'replace', userAgent: 'FirefoxFixture' },
                                ],
                                defaultProfileId,
                                googleSiteRulesOverrideContext: false,
                                siteRules: [],
                            },
                            tabs: [],
                        },
                    } }));
                    try {
                        select.value = 'profile:firefox-windows-desktop';
                        select.dispatchEvent(new Event('change', { bubbles: true }));
                        const first = sent[sent.length - 1];
                        select.value = 'profile:chrome-windows-desktop';
                        select.dispatchEvent(new Event('change', { bubbles: true }));
                        const second = sent[sent.length - 1];
                        const expectedRevision = first.data.expectedRevision;
                        deliver(first.data.requestId, expectedRevision + 100, 'firefox-windows-desktop');
                        const afterOldResponse = select.value;

                        const label = document.getElementById('profile-label');
                        label.value = 'unsaved local profile draft';
                        label.dispatchEvent(new Event('input', { bubbles: true }));
                        deliver(second.data.requestId, expectedRevision, 'firefox-windows-desktop');
                        const afterCurrentOldDraft = { selected: select.value, label: label.value };

                        select.value = 'profile:firefox-windows-desktop';
                        select.dispatchEvent(new Event('change', { bubbles: true }));
                        const third = sent[sent.length - 1];
                        ladybird.sendMessage = originalSend;
                        document.getElementById('reload-policy').click();
                        const finishReload = () => {
                            if (select.value === 'profile:chrome-windows-desktop' && label.value === '') {
                                done({ afterOldResponse, afterCurrentOldDraft, expectedRevision, thirdExpectedRevision: third.data.expectedRevision, loadFailureRemainsDisabled, loadFailureMessage });
                                return;
                            }
                            setTimeout(finishReload, 10);
                        };
                        finishReload();
                    } catch (error) {
                        ladybird.sendMessage = originalSend;
                        done({ error: String(error), href: location.href });
                    }
                };
                const onRefresh = event => {
                    if (event.detail.name !== 'identityState' || event.detail.data.requestId !== refreshRequestId) return;
                    document.removeEventListener('WebUIMessage', onRefresh);
                    ladybird.sendMessage = originalSend;
                    startRace();
                };
                document.addEventListener('WebUIMessage', onRefresh);
                ladybird.sendMessage = (name, data) => {
                    if (name === 'loadIdentity') refreshRequestId = data.requestId;
                    return originalSend.call(ladybird, name, data);
                };
                document.getElementById('reload-policy').click();
                """,
                "args": [],
            })
            assert "error" not in ui_race, ui_race
            assert ui_race["afterOldResponse"] == "profile:chrome-windows-desktop", ui_race
            assert ui_race["afterCurrentOldDraft"] == {"selected": "profile:chrome-windows-desktop", "label": "unsaved local profile draft"}, ui_race
            assert ui_race["thirdExpectedRevision"] == ui_race["expectedRevision"], ui_race
            assert ui_race["loadFailureRemainsDisabled"] is True and "Reload policy and discard local edits" in ui_race["loadFailureMessage"], ui_race

            # Persist the imported spaced suffix as the default only after the rest of the identity matrix, then
            # restart WebDriver against the same temporary profile and verify it is still selected and effective.
            switch(control_tab)
            command("url", {"url": "about:identity"})
            persisted_default = command("execute/async", {
                "script": """
                const [profileId, done] = arguments;
                const deadline = Date.now() + 15000;
                const fail = message => done({ error: message });
                const select = () => {
                    const controls = document.getElementById('identity-controls');
                    const chooser = document.getElementById('default-profile');
                    if (controls.disabled || ![...chooser.options].some(option => option.value === `profile:${profileId}`)) {
                        if (Date.now() >= deadline) return fail('imported suffix was not available for default selection');
                        setTimeout(select, 20);
                        return;
                    }
                    const receive = event => {
                        if (event.detail.name !== 'identityState' || event.detail.data.configuration?.defaultProfileId !== profileId) return;
                        clearTimeout(timeout);
                        document.removeEventListener('WebUIMessage', receive);
                        done({ configuration: event.detail.data.configuration });
                    };
                    const timeout = setTimeout(() => {
                        document.removeEventListener('WebUIMessage', receive);
                        fail('saving imported suffix as default timed out');
                    }, 15000);
                    document.addEventListener('WebUIMessage', receive);
                    chooser.value = `profile:${profileId}`;
                    chooser.dispatchEvent(new Event('change', { bubbles: true }));
                };
                select();
                """,
                "args": [imported_suffix[0]["id"]],
            })
            assert "error" not in persisted_default, persisted_default

            status, payload, raw = helpers["request"](port, "DELETE", f"/session/{session}")
            assert status == 200, f"Delete Session before restart failed: {raw}"
            session = None
            process.terminate()
            try:
                process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait(timeout=5)
            process, port = helpers["launch_webdriver"](webdriver_binary, "--headless", "--profile-path", directory)
            session = helpers["create_session"](port)

            def command(path, body=None, method="POST"):
                status, payload, raw = helpers["request"](port, method, f"/session/{session}/{path}", body)
                assert status == 200, f"Restarted WebDriver {path} failed with HTTP {status}: {raw}"
                return payload["value"]

            command("timeouts", {"script": 30000})
            test_tab = command("window", method="GET")
            control_tab = command("window/new", {"type": "tab"})["handle"]
            restarted_state = state()
            saved_suffix = next((profile for profile in restarted_state["configuration"]["profiles"] if profile["id"] == imported_suffix[0]["id"]), None)
            assert saved_suffix is not None and saved_suffix["mode"] == "append" and saved_suffix.get("appendWithSpace") is True, restarted_state["configuration"]
            assert restarted_state["configuration"]["defaultProfileId"] == imported_suffix[0]["id"], restarted_state["configuration"]
            editor_state = command("execute/async", {
                "script": """
                const [label, done] = arguments;
                const deadline = Date.now() + 15000;
                const inspect = () => {
                    if (!document.getElementById('identity-controls') || document.getElementById('identity-controls').disabled) {
                        if (Date.now() >= deadline) return done({ error: 'identity editor did not load after restart' });
                        setTimeout(inspect, 20);
                        return;
                    }
                    const row = [...document.querySelectorAll('#profiles tr')].find(item => item.cells[1]?.textContent === label);
                    if (!row) {
                        if (Date.now() >= deadline) return done({ error: 'persisted suffix row was not rendered after restart' });
                        setTimeout(inspect, 20);
                        return;
                    }
                    row.querySelector('button')?.click();
                    done({ mode: document.getElementById('profile-mode').value, checked: document.getElementById('profile-append-space').checked });
                };
                inspect();
                """,
                "args": ["Imported spaced suffix"],
            })
            assert editor_state == {"mode": "append", "checked": True}, editor_state

            restarted_effect = collect("127.0.0.1", "restarted Google spaced suffix")
            expected_restarted_ua = f"{native_ua} FixtureSuffix/1"
            assert restarted_effect["page"]["userAgent"] == expected_restarted_ua, restarted_effect["page"]
            assert restarted_effect["frame"]["userAgent"] == expected_restarted_ua, restarted_effect["frame"]
            assert restarted_effect["echo"]["userAgent"] == expected_restarted_ua, restarted_effect["echo"]
            assert restarted_effect["dedicated"]["echo"]["userAgent"] == expected_restarted_ua, restarted_effect["dedicated"]
            assert restarted_effect["shared"]["echo"]["userAgent"] == expected_restarted_ua, restarted_effect["shared"]
            assert all(record["userAgent"] == expected_restarted_ua for record in restarted_effect["requests"]), restarted_effect["requests"]

            # Google PermanentSpoofs use a distinct review/apply path from the persona-only append action.
            # This checks native hostname boundaries, canonical exact-URL export, ignore-case regex resolution,
            # and stale-revision rejection without mutating the existing persona import flow.
            selector_source = json.dumps({
                "OtherSettings": {"spoof_override": True},
                "PermanentSpoofs": [
                    {"domain": "selector.example.test", "user_agent": {"title": "Host selector persona", "ua_string": "HostSelector/1"}},
                    {"domain": f"http://user:secret@127.0.0.1:{server_port}/Exact/Case?Query=Yes#ignored", "user_agent": {"title": "Exact selector persona", "ua_string": "ExactSelector/1"}},
                    {"domain": f"^http://127\\.0\\.0\\.1:{server_port}/regex/.*$", "user_agent": {"title": "Regex selector persona", "ua_string": "RegexSelector/1"}},
                ],
            })
            before_selectors = state()
            selector_apply = command("execute/async", {
                "script": """
                const [source, expectedRevision, done] = arguments;
                const deadline = Date.now() + 15000;
                const waitForPolicy = () => {
                    if (document.getElementById('identity-controls')?.disabled) {
                        if (Date.now() >= deadline) return done({ error: 'identity controls did not load for selector import' });
                        setTimeout(waitForPolicy, 20);
                        return;
                    }
                    const textarea = document.getElementById('transfer');
                    textarea.value = source;
                    textarea.dispatchEvent(new Event('input', { bubbles: true }));
                    window.confirm = () => true;
                    const waitForPreview = () => {
                        const text = document.getElementById('google-selector-import-preview-result').textContent;
                        const button = document.getElementById('google-selector-import-apply');
                        if (!text.includes('3 site selector(s)') || !text.includes('credentials and fragment are ignored') || button.disabled) {
                            if (Date.now() >= deadline) return done({ error: 'selector preview did not become applicable', text });
                            setTimeout(waitForPreview, 20);
                            return;
                        }
                        const receive = event => {
                            if (event.detail.name !== 'identityState') return;
                            const data = event.detail.data;
                            if (data.revision !== expectedRevision + 1) return;
                            if (!data.configuration?.siteRules?.some(rule => rule.matchKind === 'regex' && rule.selector?.includes('/regex/'))) return;
                            document.removeEventListener('WebUIMessage', receive);
                            done({ text, data });
                        };
                        document.addEventListener('WebUIMessage', receive);
                        button.click();
                    };
                    document.getElementById('google-selector-import-preview').click();
                    waitForPreview();
                };
                waitForPolicy();
                """,
                "args": [selector_source, before_selectors["revision"]],
            })
            assert "error" not in selector_apply, selector_apply
            selector_state = selector_apply["data"]
            assert selector_state["revision"] == before_selectors["revision"] + 1, selector_state
            assert len(selector_state["configuration"]["siteRules"]) == len(before_selectors["configuration"]["siteRules"]) + 3, selector_state["configuration"]["siteRules"]
            host_rule = next(rule for rule in selector_state["configuration"]["siteRules"] if rule.get("profileId") == "google-permanent-spoof-0")
            exact_rule = next(rule for rule in selector_state["configuration"]["siteRules"] if rule.get("profileId") == "google-permanent-spoof-1")
            regex_rule = next(rule for rule in selector_state["configuration"]["siteRules"] if rule.get("profileId") == "google-permanent-spoof-2")
            assert host_rule["matchKind"] == "hostPath" and host_rule["hostPattern"] == "*.selector.example.test", host_rule
            assert exact_rule["matchKind"] == "exactUrl" and exact_rule["selector"] == f"http://127.0.0.1:{server_port}/Exact/Case?Query=Yes", exact_rule
            assert regex_rule["matchKind"] == "regex", regex_rule

            # Editing a typed imported rule must keep its selector family, imported priority,
            # enabled state, and identity action while changing only the requested selector.
            edited_exact_selector = f"http://127.0.0.1:{server_port}/Exact/Edited?Query=Yes"
            edit_selector_result = command("execute/async", {
                "script": """
                const [ruleId, selector, expectedRevision, done] = arguments;
                const deadline = Date.now() + 15000;
                const row = [...document.querySelectorAll('#rules tr')].find(item => item.textContent.includes(selector));
                if (!row) return done(JSON.stringify({ error: `typed rule row for ${selector} was not rendered` }));
                row.querySelector('button').click();
                const kind = document.getElementById('rule-match-kind');
                const field = document.getElementById('rule-selector');
                if (kind.value !== 'exactUrl' || field.value !== selector) return done(JSON.stringify({ error: 'typed rule editor did not load its exact selector', kind: kind.value, selector: field.value }));
                field.value = selector.replace('/Exact/Case', '/Exact/Edited');
                field.dispatchEvent(new Event('input', { bubbles: true }));
                let timeout = null;
                let settled = false;
                const receive = event => {
                    if (settled || event.detail.name !== 'identityState' || event.detail.data.revision !== expectedRevision + 1) return;
                    const saved = event.detail.data.configuration?.siteRules?.find(rule => rule.id === ruleId);
                    if (!saved) return;
                    settled = true;
                    document.removeEventListener('WebUIMessage', receive);
                    clearTimeout(timeout);
                    done(JSON.stringify({ data: event.detail.data, saved, revision: event.detail.data.revision }));
                };
                document.addEventListener('WebUIMessage', receive);
                timeout = setTimeout(() => {
                    settled = true;
                    document.removeEventListener('WebUIMessage', receive);
                    done(JSON.stringify({ error: 'typed rule edit did not receive the saved policy' }));
                }, Math.max(0, deadline - Date.now()));
                document.getElementById('rule-save').click();
                """,
                "args": [exact_rule["id"], exact_rule["selector"], selector_state["revision"]],
            })
            edit_selector_result = json.loads(edit_selector_result)
            assert "error" not in edit_selector_result, edit_selector_result
            edited_rule = edit_selector_result["saved"]
            assert edited_rule["matchKind"] == "exactUrl" and edited_rule["selector"] == edited_exact_selector, edited_rule
            assert edited_rule["ordering"] == "importedSourceOrder" and edited_rule["enabled"] == exact_rule["enabled"], edited_rule
            assert edited_rule["order"] == exact_rule["order"] and edited_rule["profileId"] == exact_rule["profileId"], edited_rule
            selector_state = edit_selector_result["data"]
            exact_rule = edited_rule

            exact_resolution = identity_message("previewIdentity", {"url": edited_exact_selector}, "identityPreview")
            assert exact_resolution.get("profileId") == "google-permanent-spoof-1", exact_resolution
            wrong_case_resolution = identity_message("previewIdentity", {"url": f"http://127.0.0.1:{server_port}/Exact/Edited?Query=no"}, "identityPreview")
            assert wrong_case_resolution.get("profileId") != "google-permanent-spoof-1", wrong_case_resolution
            regex_resolution = identity_message("previewIdentity", {"url": f"http://127.0.0.1:{server_port}/REGEX/path"}, "identityPreview")
            assert regex_resolution.get("profileId") == "google-permanent-spoof-2", regex_resolution
            host_resolution = identity_message("previewIdentity", {"url": "https://sub.selector.example.test/"}, "identityPreview")
            assert host_resolution.get("profileId") == "google-permanent-spoof-0", host_resolution
            prefix_resolution = identity_message("previewIdentity", {"url": "https://badselector.example.test/"}, "identityPreview")
            assert prefix_resolution.get("profileId") != "google-permanent-spoof-0", prefix_resolution

            exported_policy = identity_message("exportIdentityConfiguration", {}, "identityExport")
            native_export = json.loads(exported_policy["json"])
            assert native_export["version"] == 2, native_export
            exported_selector_rules = {rule["matchKind"]: rule for rule in native_export["siteRules"] if rule.get("id") in {host_rule["id"], exact_rule["id"], regex_rule["id"]}}
            assert exported_selector_rules["hostPath"]["hostPattern"] == "*.selector.example.test", exported_selector_rules
            assert exported_selector_rules["exactUrl"]["selector"] == exact_rule["selector"], exported_selector_rules
            assert exported_selector_rules["regex"]["selector"] == regex_rule["selector"], exported_selector_rules
            assert all(rule.get("ordering") == "importedSourceOrder" for rule in exported_selector_rules.values()), exported_selector_rules

            supported_google_ui = command("execute/async", {
                "script": """
                const done = arguments[0];
                const deadline = Date.now() + 10000;
                const check = () => {
                    const result = document.getElementById('google-supported-export-result').textContent;
                    const source = document.getElementById('transfer').value;
                    if (result.includes('3 permanent selector(s)')) return done(JSON.stringify({ json: source, summary: result }));
                    if (Date.now() >= deadline) return done(JSON.stringify({ error: `native Google export UI did not complete: ${result}` }));
                    setTimeout(check, 25);
                };
                document.getElementById('google-supported-export').click();
                check();
                """,
                "args": [],
            })
            supported_google_ui = json.loads(supported_google_ui)
            assert "error" not in supported_google_ui, supported_google_ui
            assert "3 permanent selector(s)" in supported_google_ui["summary"], supported_google_ui
            supported_google = json.loads(supported_google_ui["json"])
            assert supported_google["OtherSettings"]["spoof_override"] is True, supported_google
            assert [item["domain"] for item in supported_google["PermanentSpoofs"]] == [
                "selector.example.test",
                exact_rule["selector"],
                regex_rule["selector"],
            ], supported_google
            assert len(supported_google["PermanentSpoofs"]) == 3, supported_google

            stale_selector = identity_message("applyGoogleSelectorImport", {"json": selector_source, "expectedRevision": before_selectors["revision"]}, "identityError")
            assert "error" in stale_selector and stale_selector["error"]["operation"] == "Google selector import", stale_selector
            after_stale_selectors = state()
            assert after_stale_selectors["configuration"] == selector_state["configuration"], after_stale_selectors

            status, payload, raw = helpers["request"](port, "DELETE", f"/session/{session}")
            assert status == 200, f"Delete Session failed: {raw}"
            session = None
            print("PASS: identity applies to headers, client hints and navigators in page, iframe and workers")
        finally:
            release_policy_edit.set()
            release_cancel_navigation.set()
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
            server.shutdown()
            server.server_close()


def run_managed_identity_smoke(webdriver_binary):
    """Exercise the explicit managed startup file through WebDriver and a real loopback navigation."""
    requests = []
    request_lock = threading.Lock()

    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def do_GET(self):
            with request_lock:
                requests.append({"path": self.path, "user_agent": self.headers.get("User-Agent")})
            body = b"<!doctype html><title>Managed identity</title><script>window.__firstManagedUserAgent = navigator.userAgent;</script>"
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, format, *args):
            pass

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    server_thread = threading.Thread(target=server.serve_forever, daemon=True)
    server_thread.start()
    port = server.server_port

    def stop_process(process):
        if process.poll() is None:
            process.terminate()
        try:
            process.wait(timeout=10)
        except subprocess.TimeoutExpired:
            process.kill()
            process.wait(timeout=5)

    try:
        with tempfile.TemporaryDirectory(prefix="ladybird-managed-identity-") as directory:
            root = Path(directory)
            profile = root / "profile"
            profile.mkdir()
            (profile / "config").mkdir()

            # Obtain a real native configuration object from the current UI/schema instead of hand-writing its fields.
            bootstrap, bootstrap_port = helpers["launch_webdriver"](webdriver_binary, "--headless", "--profile-path", str(profile))
            bootstrap_session = None
            try:
                bootstrap_session = helpers["create_session"](bootstrap_port)

                def bootstrap_command(path, body=None, method="POST"):
                    status, payload, raw = helpers["request"](bootstrap_port, method, f"/session/{bootstrap_session}/{path}", body)
                    assert status == 200, f"Managed-policy schema bootstrap {path} failed with HTTP {status}: {raw}"
                    return payload["value"]

                bootstrap_command("url", {"url": "about:identity"})
                native_state = bootstrap_command("execute/async", {
                    "script": """
                    const done = arguments[0];
                    const receive = event => {
                        if (event.detail.name !== 'identityState') return;
                        document.removeEventListener('WebUIMessage', receive);
                        done(event.detail.data);
                    };
                    document.addEventListener('WebUIMessage', receive);
                    const send = () => window.ladybird.sendMessage('loadIdentity', {});
                    if (window.ladybird) send(); else document.addEventListener('WebUILoaded', send, { once: true });
                    """,
                    "args": [],
                })
                assert native_state.get("configuration", {}).get("profiles"), native_state
                configuration = json.loads(json.dumps(native_state["configuration"]))
            finally:
                try:
                    if bootstrap_session is not None:
                        helpers["request"](bootstrap_port, "DELETE", f"/session/{bootstrap_session}")
                except OSError:
                    pass
                finally:
                    stop_process(bootstrap)

            profile_definition = json.loads(json.dumps(configuration["profiles"][0]))
            profile_definition.update(id="managed-smoke-profile", label="Managed smoke profile", group="Managed", mode="replace", userAgent="Managed-HTTP-UA/1.0", compatibilityMode="chrome")
            profile_definition["navigator"] = {"userAgent": "Managed-JS-UA/1.0"}
            profile_definition.pop("clientHints", None)
            profile_definition.pop("appendWithSpace", None)
            configuration["profiles"] = [profile_definition]
            configuration["defaultProfileId"] = profile_definition["id"]
            configuration["windowOverrides"] = []
            configuration["tabOverrides"] = []
            configuration["siteRules"] = [{
                "id": "managed-smoke-rule",
                "order": 0,
                "enabled": True,
                "hostPattern": "127.0.0.1",
                "pathGlob": "/managed-policy*",
                "action": "profile",
                "profileId": profile_definition["id"],
            }]
            configuration["selectorMode"] = "structured"
            configuration["blacklistHosts"] = []
            configuration["whitelistHosts"] = []
            configuration["customPools"] = []
            configuration["customFallbackProfileIds"] = []
            configuration["googleSiteRulesOverrideContext"] = False
            configuration["revision"] = 1
            policy_path = root / "managed-identity-policy.json"
            policy_bytes = json.dumps({"version": 1, "enforceDefault": False, "configuration": configuration}).encode("utf-8")
            policy_path.write_bytes(policy_bytes)
            original_policy_bytes = policy_path.read_bytes()

            process, webdriver_port = helpers["launch_webdriver"](
                webdriver_binary,
                "--headless",
                "--profile-path",
                str(profile),
                "--managed-identity-policy",
                str(policy_path),
            )
            session = None
            try:
                session = helpers["create_session"](webdriver_port)

                def command(path, body=None, method="POST"):
                    status, payload, raw = helpers["request"](webdriver_port, method, f"/session/{session}/{path}", body)
                    assert status == 200, f"Managed-policy WebDriver {path} failed with HTTP {status}: {raw}"
                    return payload["value"]

                command("timeouts", {"script": 20000})
                page_tab = command("window", method="GET")
                first_run = uuid.uuid4().hex[:12]
                command("url", {"url": f"http://127.0.0.1:{port}/managed-policy?run={first_run}"})
                first_script_ua = command("execute/sync", {"script": "return window.__firstManagedUserAgent", "args": []})
                assert first_script_ua == "Managed-JS-UA/1.0", first_script_ua
                with request_lock:
                    first_requests = [request for request in requests if request["path"] == f"/managed-policy?run={first_run}"]
                assert len(first_requests) == 1 and first_requests[0]["user_agent"] == "Managed-HTTP-UA/1.0", first_requests

                control_tab = command("window/new", {"type": "tab"})["handle"]
                def identity_message(name, data, accept="true"):
                    command("window", {"handle": control_tab})
                    command("url", {"url": "about:identity"})
                    return command("execute/async", {
                        "script": """
                        const [sendName, sendData, accept, done] = arguments;
                        const accepts = new Function('data', `return (${accept});`);
                        const receive = event => {
                            const { name, data } = event.detail;
                            if (name === 'identityError') {
                                document.removeEventListener('WebUIMessage', receive);
                                done({ error: data });
                                return;
                            }
                            if (name !== 'identityState' || !accepts(data)) return;
                            document.removeEventListener('WebUIMessage', receive);
                            done(data);
                        };
                        document.addEventListener('WebUIMessage', receive);
                        const send = () => window.ladybird.sendMessage(sendName, sendData);
                        if (window.ladybird) send(); else document.addEventListener('WebUILoaded', send, { once: true });
                        """,
                        "args": [name, data, accept],
                    })

                state = identity_message("loadIdentity", {}, "!!data.managedPolicy && data.managedPolicy.source.endsWith('managed-identity-policy.json')")
                assert "error" not in state, state
                assert state["managedPolicy"]["enforceDefault"] is False, state["managedPolicy"]
                visible_policy = command("execute/sync", {"script": "return {hidden: document.getElementById('managed-policy-panel').hidden, summary: document.getElementById('managed-policy-summary').textContent, entries: [...document.querySelectorAll('#managed-policy-entries li')].map(item => item.textContent)}", "args": []})
                assert visible_policy["hidden"] is False, visible_policy
                assert "Managed smoke profile" in visible_policy["entries"][0] and "127.0.0.1/managed-policy*" in visible_policy["entries"][0], visible_policy

                page = next((tab for tab in state["tabs"] if f"127.0.0.1:{port}/managed-policy?run={first_run}" in tab["url"]), None)
                assert page is not None, state["tabs"]
                user_profile_id = next(profile["id"] for profile in state["configuration"]["profiles"] if profile["id"] != "managed-smoke-profile")
                override = identity_message("setTabIdentity", {"tabId": page["tabId"], "action": "profile", "profileId": user_profile_id, "reload": False}, f"data.tabs.some(tab => tab.tabId === {page['tabId']} && tab.override === 'profile')")
                assert "error" not in override, override
                command("window", {"handle": page_tab})
                second_run = uuid.uuid4().hex[:12]
                command("url", {"url": f"http://127.0.0.1:{port}/managed-policy?run={second_run}"})
                second_script_ua = command("execute/sync", {"script": "return window.__firstManagedUserAgent", "args": []})
                assert second_script_ua == "Managed-JS-UA/1.0", second_script_ua
                with request_lock:
                    second_requests = [request for request in requests if request["path"] == f"/managed-policy?run={second_run}"]
                assert len(second_requests) == 1 and second_requests[0]["user_agent"] == "Managed-HTTP-UA/1.0", second_requests

                status, payload, raw = helpers["request"](webdriver_port, "DELETE", f"/session/{session}")
                assert status == 200, f"Delete managed-policy session failed: {raw}"
                session = None
            finally:
                try:
                    if session is not None:
                        helpers["request"](webdriver_port, "DELETE", f"/session/{session}")
                except OSError:
                    pass
                finally:
                    stop_process(process)

            assert policy_path.read_bytes() == original_policy_bytes, "managed identity policy file was modified by the browser"

            browser_binary = Path(webdriver_binary).resolve().with_name("ladybird")
            if not browser_binary.exists():
                browser_binary = browser_binary.with_suffix(".exe")
            assert browser_binary.is_file(), f"Could not locate native browser beside WebDriver: {browser_binary}"
            for invalid_kind in ("missing", "invalid"):
                invalid_policy_path = root / f"{invalid_kind}-managed-policy.json"
                if invalid_kind == "invalid":
                    invalid_policy_path.write_text("{ not valid JSON", encoding="utf-8")
                invalid_profile = root / f"{invalid_kind}-profile"
                invalid_profile.mkdir()
                (invalid_profile / "config").mkdir()
                result = subprocess.run([
                    str(browser_binary),
                    "--headless",
                    "--profile-path",
                    str(invalid_profile),
                    "--managed-identity-policy",
                    str(invalid_policy_path),
                    "about:blank",
                ], stdout=subprocess.PIPE, stderr=subprocess.STDOUT, timeout=15, check=False)
                output = result.stdout.decode("utf-8", errors="replace")
                assert result.returncode != 0 and "Managed identity policy" in output, f"Opted-in {invalid_kind} policy did not fail clearly: {result.returncode}: {output[-2000:]}"
    finally:
        server.shutdown()
        server.server_close()
        server_thread.join(timeout=2)



def main():
    parser = argparse.ArgumentParser(description="Check identity switching across HTTP, client hints, frames and workers")
    parser.add_argument("webdriver", type=Path, help="Path to the Ladybird WebDriver executable")
    parser.add_argument("--form-factors-only", action="store_true", help="Run only the explicit/empty formFactors identity matrix before unrelated import UI checks")
    parser.add_argument("--ua-promise-only", action="store_true", help="Run the focused secure-context UA hints promise checks")
    args = parser.parse_args()
    if args.ua_promise_only and args.form_factors_only:
        parser.error("Choose one focused test")
    run_test(str(args.webdriver), form_factors_only=args.form_factors_only, ua_promise_only=args.ua_promise_only)
    if not args.form_factors_only and not args.ua_promise_only:
        run_managed_identity_smoke(str(args.webdriver))


if __name__ == "__main__":
    main()
