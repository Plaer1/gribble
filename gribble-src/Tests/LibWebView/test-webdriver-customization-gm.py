#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

# Installs a userscript that uses several GM APIs and a UserCSS style through about:customization,
# then verifies their behavior in real pages: GM storage (legacy + Promise), cross-tab value change
# events, GM_info, @require/@resource, unsafeWindow, GM_addStyle/GM_addElement, GM_xmlhttpRequest
# with @connect enforcement (including a redirect escape), GM_download, GM_setClipboard,
# GM_notification, GM_openInTab, GM_registerMenuCommand invoked from the manager, teardown on
# disable, UserCSS injection with variables, live variable update and disable, and .user.js
# install review plus an update check.

import argparse
import base64
import json
import http.server
import os
import runpy
import struct
import subprocess
import tempfile
import threading
import time
import urllib.parse
import zlib
from pathlib import Path
from typing import cast

helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-delete-session.py")))

WAIT_HELPER = """
const waitFor = (predicate, label, timeout = 15000) => new Promise((resolve, reject) => {
    const deadline = Date.now() + timeout;
    const poll = () => {
        let value;
        try {
            value = predicate();
        } catch (error) {
            return reject(error);
        }
        if (value) return resolve(value);
        if (Date.now() >= deadline) return reject(new Error(`Timed out waiting for ${label}: ${document.querySelector("#global-status")?.textContent ?? ""}`));
        setTimeout(poll, 25);
    };
    poll();
});
"""


class FixtureServer(http.server.ThreadingHTTPServer):
    def __init__(self):
        super().__init__(("", 0), FixtureHandler)
        self.lock = threading.Lock()
        self.counts = {}
        self.completed_counts = {}
        self.headers_seen = {}
        self.update_version = "1.0.0"
        self.update_dependency_path = "/update-lib-v1.js"
        self.hold_update_source = False
        self.update_source_requested = threading.Event()
        self.release_update_source = threading.Event()

    def note(self, path, headers):
        with self.lock:
            self.counts[path] = self.counts.get(path, 0) + 1
            self.headers_seen[path] = dict(headers)

    def count(self, path):
        with self.lock:
            return self.counts.get(path, 0)

    def note_completed(self, path):
        with self.lock:
            self.completed_counts[path] = self.completed_counts.get(path, 0) + 1

    def completed_count(self, path):
        with self.lock:
            return self.completed_counts.get(path, 0)


class FixtureHandler(http.server.BaseHTTPRequestHandler):
    def send_body(self, body, content_type, status=200, extra_headers=None):
        self.send_response(status)
        self.send_header("Content-Type", content_type)
        self.send_header("Content-Length", str(len(body)))
        self.send_header("Cache-Control", "no-store")
        for name, value in (extra_headers or {}).items():
            self.send_header(name, value)
        self.end_headers()
        self.wfile.write(body)
        self.wfile.flush()
        cast(FixtureServer, self.server).note_completed(self.path.split("?", 1)[0])

    def do_GET(self):
        server = cast(FixtureServer, self.server)
        path = self.path.split("?", 1)[0]
        server.note(path, self.headers)
        port = server.server_address[1]
        origin = f"http://127.0.0.1:{port}"
        if path == "/lib.js":
            return self.send_body(b'var libFixtureValue = "required";\n', "text/javascript")
        if path == "/update-lib-v1.js":
            return self.send_body(b'var updateDependencyVersion = "v1";\n', "text/javascript")
        if path == "/update-lib-v2.js":
            return self.send_body(b'var updateDependencyVersion = "v2";\n', "text/javascript")
        if path == "/update-lib-stable.js":
            return self.send_body(b'var updateStableDependency = true;\n', "text/javascript")
        if path == "/missing-update-lib.js":
            return self.send_body(b"not found", "text/plain", status=404)
        if path == "/data.txt":
            return self.send_body("resource text ✓".encode(), "text/plain; charset=utf-8")
        if path == "/image-resource.png":
            return self.send_body(tiny_png(), "image/png")
        if path == "/blob-url-lifetime":
            body = b'''<!doctype html><script>
                const url = localStorage.getItem("ladybird-gm-resource-url");
                fetch(url).then(response => {
                    document.documentElement.dataset.oldBlobUrl = response.ok ? "resolved" : "http-error";
                }).catch(() => {
                    document.documentElement.dataset.oldBlobUrl = "revoked";
                });
            </script>'''
            return self.send_body(body, "text/html; charset=utf-8")
        if path in {"/resource-control-hit", "/nested-svg-hit", "/html-masquerade-hit", "/oversized-png-hit", "/page-variable-hit", "/direct-css-hit", "/variable-css-hit", "/html-external-document-hit"}:
            # Count resource requests independently from the page and return a valid tiny image.
            return self.send_body(tiny_png(), "image/png")
        if path == "/api":
            # No CORS headers: a page fetch would be blocked, GM_xmlhttpRequest must not be.
            body = f"api:{self.headers.get('X-Test', '')}".encode()
            return self.send_body(body, "text/plain", extra_headers={"X-Fixture": "yes"})
        if path == "/xhr-json":
            return self.send_body(b'{"fixture":true,"count":7}', "application/json; charset=utf-8")
        if path == "/xhr-json-charset":
            # JSON responseType must UTF-8 decode the bytes even when the HTTP charset says otherwise.
            return self.send_body('{"label":"café"}'.encode("utf-8"), "application/json; charset=windows-1252")
        if path == "/xhr-malformed-json":
            return self.send_body(b'{"fixture":', "application/json; charset=utf-8")
        if path == "/xhr-binary":
            return self.send_body(bytes([0, 15, 127, 255]), "application/octet-stream")
        if path == "/xhr-large-headers":
            return self.send_body(b"body", "text/plain", extra_headers={"X-Oversized": "h" * (64 * 1024)})
        if path == "/xhr-ready-states":
            body = b"x" * (256 * 1024)
            self.send_response(200)
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("Content-Length", str(len(body)))
            self.send_header("X-Ready-State-Fixture", "headers-arrived")
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            try:
                self.wfile.write(body[:128 * 1024])
                self.wfile.flush()
                time.sleep(0.1)
                self.wfile.write(body[128 * 1024:])
                self.wfile.flush()
                server.note_completed(path)
            except (BrokenPipeError, ConnectionResetError):
                pass
            return
        if path == "/xhr-redirect":
            return self.send_body(b"r" * (128 * 1024), "text/plain", status=302, extra_headers={"Location": f"http://127.0.0.1:{port}/xhr-redirect-final"})
        if path == "/xhr-redirect-final":
            return self.send_body(b"redirect final", "text/plain", extra_headers={"X-Final-Only": "yes"})
        if path == "/xml":
            return self.send_body(b"<?xml version='1.0'?><fixture><value>xml-ok</value></fixture>", "application/xml; charset=utf-8")
        if path == "/xml-windows-1252":
            body = b"<?xml version='1.0' encoding='windows-1252'?><fixture><value>caf\xe9</value></fixture>"
            return self.send_body(body, "application/xml; charset=windows-1252")
        if path == "/xml-declaration-encoding":
            body = b"<?xml version='1.0' encoding='windows-1252'?><fixture><value>caf\xe9</value></fixture>"
            return self.send_body(body, "application/xml")
        if path == "/plain-document":
            return self.send_body(b"<fixture><value>plain</value></fixture>", "text/plain; charset=utf-8")
        if path == "/html-document":
            return self.send_body(b"<!doctype html><html><body><p>html-ok</p></body></html>", "text/html; charset=utf-8")
        if path == "/html-document-external":
            body = f'<html><body><img src="http://127.0.0.1:{port}/html-external-document-hit"></body></html>'.encode()
            return self.send_body(body, "text/html; charset=utf-8")
        if path == "/redirect-document":
            self.send_response(302)
            self.send_header("Location", f"http://127.0.0.1:{port}/xml")
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        if path == "/xml-external":
            body = f"<!DOCTYPE fixture SYSTEM 'http://localhost:{port}/xml-dtd-hit'><fixture><value>&external;</value></fixture>".encode()
            return self.send_body(body, "application/xml; charset=utf-8")
        if path == "/xml-dtd-hit":
            return self.send_body(b"<!ENTITY external 'external-loaded'>", "application/xml-dtd")
        if path == "/malformed-xml":
            return self.send_body(b"<fixture><value>unfinished</fixture>", "application/xml; charset=utf-8")
        if path == "/slow-xhr":
            body = b"x" * (2 * 1024 * 1024)
            self.send_response(200)
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            try:
                self.wfile.write(body[:1024])
                self.wfile.flush()
                time.sleep(2)
                self.wfile.write(body[1024:])
                self.wfile.flush()
                server.note_completed(path)
            except (BrokenPipeError, ConnectionResetError):
                pass
            return
        if path == "/redirect-escape":
            self.send_response(302)
            self.send_header("Location", f"http://127.0.0.2:{port}/escaped")
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        if path == "/download-redirect-escape":
            self.send_response(302)
            self.send_header("Location", f"http://127.0.0.2:{port}/download-escaped")
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        if path == "/download-redirect-allowed":
            self.send_response(302)
            self.send_header("Location", f"http://localhost:{port}/file.bin")
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        if path == "/download-redirect-credentials":
            self.send_response(302)
            self.send_header("Location", f"http://user:secret@localhost:{port}/download-credential-target")
            self.send_header("Content-Length", "0")
            self.end_headers()
            return
        if path == "/file.bin":
            return self.send_body(b"gm download fixture\n", "application/octet-stream")
        if path == "/slow-file.bin":
            body = b"x" * (2 * 1024 * 1024)
            self.send_response(200)
            self.send_header("Content-Type", "application/octet-stream")
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            try:
                self.wfile.write(body[:1024])
                self.wfile.flush()
                time.sleep(2)
                self.wfile.write(body[1024:])
            except (BrokenPipeError, ConnectionResetError):
                pass
            return
        if path == "/fixture-update.user.js":
            update_version = server.update_version
            update_dependency_path = server.update_dependency_path
            if server.hold_update_source:
                server.update_source_requested.set()
                # This fixture holds the network response while WebDriver performs a
                # separately acknowledged local promotion. Keep the server-side hold
                # longer than those bounded UI/database waits so it cannot expire
                # naturally before the intended race is established. The test's
                # finally block always releases this event.
                server.release_update_source.wait(45)
            body = f"""// ==UserScript==
// @name update fixture
// @namespace ladybird-test
// @version {update_version}
// @match http://127.0.0.1:{port}/never
// @downloadURL http://127.0.0.1:{port}/fixture-update.user.js
// @require http://127.0.0.1:{port}{update_dependency_path}
// @require http://127.0.0.1:{port}/update-lib-stable.js
// @require http://127.0.0.1:{port}/update-lib-stable.js
// @grant none
// ==/UserScript==
document.appendChild(document.createComment("candidate-source-v2"));
document.appendChild(document.createComment(`update-dependency-${{updateDependencyVersion}}`));
""".encode()
            return self.send_body(body, "text/javascript")
        resource_control = f'<img id="resource-control" width="1" height="1" src="{origin}/resource-control-hit">' if path == "/page-a" else ""
        body = f"""<!doctype html>
<html><head><title>GM fixture {path}</title>
<script>window.pageGlobal = "page-world";</script></head>
<body style="--page-image: url('{origin}/page-variable-hit'); --accent: url('{origin}/page-variable-hit'); --logo: url('{origin}/page-variable-hit')"><p id="target">target</p><p id="styled">styled</p><p id="dropdown-styled">dropdown</p>
{resource_control}
<div id="raster-data-probe"></div><div id="nested-svg-probe"></div><div id="html-masquerade-probe"></div><div id="oversized-png-probe"></div><div id="page-var-probe"></div><div id="nested-var-probe"></div><div id="direct-css-probe"></div><div id="variable-css-probe"></div><div id="image-variable-probe"></div>
</body></html>""".encode()
        return self.send_body(body, "text/html; charset=utf-8")

    def log_message(self, *_args):
        pass


def tiny_png():
    def chunk(kind, data):
        checksum = zlib.crc32(kind + data) & 0xFFFFFFFF
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", checksum)

    image_data = zlib.compress(b"\0\0\0\0\xff")
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", struct.pack(">IIBBBBB", 1, 1, 8, 6, 0, 0, 0)) + chunk(b"IDAT", image_data) + chunk(b"IEND", b"")


def userscript(port):
    origin = f"http://127.0.0.1:{port}"
    grants = [
        "GM_getValue", "GM_setValue", "GM_deleteValue", "GM_listValues", "GM_addValueChangeListener",
        "GM_setValues", "GM.setValues", "GM_deleteValues", "GM.deleteValues",
        "GM.getValue", "GM.setValue", "GM_addStyle", "GM.addStyle", "GM_addElement", "GM.addElement", "GM_registerMenuCommand",
        "GM_xmlhttpRequest", "GM.xmlHttpRequest", "GM_getResourceText", "GM_getResourceURL", "GM.getResourceUrl", "GM.setClipboard", "GM_setClipboard", "unsafeWindow",
        "GM_notification", "GM.notification", "GM_openInTab", "GM.download",
    ]
    header = "\n".join(f"// @grant {grant}" for grant in grants)
    return f"""// ==UserScript==
// @name GM API fixture
// @namespace ladybird-test
// @version 1.0.0
// @match {origin}/page*
// @run-at document-end
{header}
// @require {origin}/lib.js
// @resource data {origin}/data.txt
// @resource image {origin}/image-resource.png
// @connect localhost
// ==/UserScript==
(async () => {{
    const root = document.documentElement;
    root.dataset.step = "start";
    const r = {{}};
    const count = GM_getValue("count", 0) + 1;
    GM_setValue("count", count);
    r.count = count;
    GM_setValue("temp", {{ nested: [1, 2] }});
    r.temp = GM_getValue("temp");
    GM_deleteValue("temp");
    r.tempAfterDelete = GM_getValue("temp", "gone");
    r.list = GM_listValues().sort();
    r.info = [GM_info.script.name, GM_info.scriptHandler, GM_info.script.version];
    r.requireLoaded = typeof libFixtureValue === "undefined" ? null : libFixtureValue;
    r.resource = GM_getResourceText("data");
    const resourceBlobURL = GM_getResourceURL("image");
    r.resourceBlobURL = resourceBlobURL;
    r.resourceBlobURLCached = GM_getResourceURL("image") === resourceBlobURL;
    r.resourceDataURL = GM_getResourceURL("image", false);
    r.modernResourceBlobURL = await GM.getResourceUrl("image");
    r.unsafeWindow = unsafeWindow.pageGlobal;
    r.isolatedPageGlobal = typeof window.pageGlobal;
    const style = GM_addStyle("#target {{ color: rgb(1, 2, 3); }}");
    r.styleNodeCreated = style.isConnected && style.textContent.includes("rgb(1, 2, 3)");
    GM_addElement(document.body, "p", {{ id: "gm-added", textContent: "added" }});
    const modernStyle = GM.addStyle("/* modern synchronous style */");
    const modernElement = GM.addElement(document.body, "button", {{ id: "gm-modern-added", textContent: "modern" }});
    modernElement.dataset.immediateMutation = "worked";
    const awaitedModernStyle = await GM.addStyle("/* modern await-compatible style */");
    const awaitedModernElement = await GM.addElement(document.body, "span", {{ id: "gm-modern-awaited" }});
    r.modernDOMHelpers = [
        modernStyle instanceof HTMLStyleElement && modernStyle.isConnected && typeof modernStyle.then === "undefined",
        modernElement instanceof HTMLButtonElement && modernElement.isConnected && modernElement.dataset.immediateMutation === "worked",
        awaitedModernStyle instanceof HTMLStyleElement && awaitedModernStyle.isConnected,
        awaitedModernElement instanceof HTMLSpanElement && awaitedModernElement.isConnected,
    ];
    root.dataset.step = "getValue";
    r.promiseValue = await GM.getValue("count");
    root.dataset.step = "setValue";
    await GM.setValue("promise", "ok");
    root.dataset.step = "listeners";
    GM_setValue("remote", "from-" + count);
    GM_addValueChangeListener("remote", (key, oldValue, newValue, remote) => {{
        root.dataset.remoteChange = JSON.stringify([newValue, remote]);
    }});
    GM_addValueChangeListener("batch-a", () => {{
        root.dataset.batchRemote = JSON.stringify([GM_getValue("batch-a"), GM_getValue("batch-b")]);
    }});
    GM_addValueChangeListener("batch-b", () => {{
        root.dataset.batchRemote = JSON.stringify([GM_getValue("batch-a"), GM_getValue("batch-b")]);
    }});
    if (count === 2) {{
        await GM.setValues({{ "batch-a": "from-batch-a", "batch-b": "from-batch-b" }});
        r.bulkValues = [GM_getValue("batch-a"), GM_getValue("batch-b")];
    }}
    GM_registerMenuCommand("Fixture command", () => {{
        root.dataset.menuRan = "yes";
    }});
    root.dataset.step = "xhr";
    const response = await GM.xmlHttpRequest({{ url: "http://localhost:{port}/api", headers: {{ "X-Test": "1" }} }}).catch(error => {{
        root.dataset.xhrError = String(error.error);
        throw new Error("xhr failed: " + error.error);
    }});
    r.xhr = [response.status, response.responseText, /x-fixture: yes/.test(response.responseHeaders)];
    const xhrStateEvents = [];
    let xhrHeadersAtState2 = null;
    await GM.xmlHttpRequest({{
        url: "http://localhost:{port}/xhr-ready-states",
        onreadystatechange: response => {{
            xhrStateEvents.push(`ready:${{response.readyState}}`);
            if (response.readyState === 2)
                xhrHeadersAtState2 = [response.status, /x-ready-state-fixture: headers-arrived/i.test(response.responseHeaders), response.responseText, response.loaded, response.total];
        }},
        onloadstart: response => xhrStateEvents.push(`loadstart:${{response.readyState}}`),
        onprogress: response => xhrStateEvents.push(`progress:${{response.readyState}}`),
        onload: response => xhrStateEvents.push(`load:${{response.readyState}}`),
        onloadend: response => xhrStateEvents.push(`loadend:${{response.readyState}}`),
    }});
    r.xhrReadyStateEvents = xhrStateEvents;
    r.xhrHeadersAtState2 = xhrHeadersAtState2;
    let oversizedHeadersCallback = null;
    const oversizedHeaderReadyStates = [];
    const oversizedHeaderValues = [];
    const oversizedHeadersOutcome = await GM.xmlHttpRequest({{
        url: "http://localhost:{port}/xhr-large-headers",
        onreadystatechange: response => {{
            oversizedHeaderReadyStates.push(response.readyState);
            oversizedHeaderValues.push(response.responseHeaders);
        }},
        onerror: response => {{ oversizedHeadersCallback = [response.status, response.error, response.responseHeaders]; }},
    }}).then(() => ["loaded"], response => ["error", response.status, response.error, response.responseHeaders]);
    r.xhrLargeHeaderOutcome = oversizedHeadersOutcome;
    r.xhrLargeHeaderCallback = oversizedHeadersCallback;
    r.xhrLargeHeaderReadyStates = oversizedHeaderReadyStates;
    r.xhrLargeHeaderValues = oversizedHeaderValues;
    const redirectReadyStates = [];
    const redirectProgress = [];
    const redirectResponse = await GM.xmlHttpRequest({{
        url: "http://127.0.0.1:{port}/xhr-redirect",
        onreadystatechange: response => redirectReadyStates.push([response.readyState, response.finalUrl, /x-final-only: yes/i.test(response.responseHeaders)]),
        onprogress: response => redirectProgress.push(response.loaded),
    }});
    r.xhrRedirectStates = redirectReadyStates;
    r.xhrRedirectProgress = redirectProgress;
    r.xhrRedirectFinal = [redirectResponse.finalUrl, redirectResponse.responseText];
    let reentrantAbortControl;
    const reentrantAbortEvents = [];
    const reentrantAbortPromise = GM.xmlHttpRequest({{
        url: "http://localhost:{port}/xhr-ready-states",
        onreadystatechange: response => {{
            reentrantAbortEvents.push(`ready:${{response.readyState}}`);
            if (response.readyState === 2)
                reentrantAbortControl.abort();
        }},
        onloadstart: response => reentrantAbortEvents.push(`loadstart:${{response.readyState}}`),
        onprogress: response => reentrantAbortEvents.push(`progress:${{response.readyState}}`),
        onload: response => reentrantAbortEvents.push(`load:${{response.readyState}}`),
        onerror: response => reentrantAbortEvents.push(`error:${{response.readyState}}`),
        onabort: response => reentrantAbortEvents.push(`abort:${{response.readyState}}`),
        onloadend: response => reentrantAbortEvents.push(`loadend:${{response.readyState}}`),
    }});
    reentrantAbortControl = reentrantAbortPromise;
    const reentrantAbortOutcome = await reentrantAbortPromise.then(() => "loaded", () => "aborted");
    r.xhrReentrantAbort = {{ outcome: reentrantAbortOutcome, events: reentrantAbortEvents }};
    let thrownCallbackLoadEnd = false;
    const thrownCallbackStates = [];
    const thrownCallbackOutcome = await GM.xmlHttpRequest({{
        url: "http://localhost:{port}/api",
        onreadystatechange: response => {{
            thrownCallbackStates.push(response.readyState);
            throw new Error("fixture readystatechange exception");
        }},
        onload: () => {{ throw new Error("fixture load exception"); }},
        onloadend: () => {{ thrownCallbackLoadEnd = true; }},
    }}).then(() => "loaded", () => "rejected");
    r.xhrThrownCallbacks = {{ outcome: thrownCallbackOutcome, states: thrownCallbackStates, loadEnd: thrownCallbackLoadEnd }};
    const defaultXmlResponse = await GM.xmlHttpRequest({{ url: "http://localhost:{port}/xml" }});
    const documentXmlResponse = await GM.xmlHttpRequest({{ url: "http://localhost:{port}/xml", responseType: "document" }});
    const redirectedDocumentResponse = await GM.xmlHttpRequest({{ url: "http://localhost:{port}/redirect-document", responseType: "document" }});
    const windows1252DocumentResponse = await GM.xmlHttpRequest({{ url: "http://localhost:{port}/xml-windows-1252", responseType: "document" }});
    const declarationEncodedDocumentResponse = await GM.xmlHttpRequest({{ url: "http://localhost:{port}/xml-declaration-encoding", responseType: "document" }});
    const htmlDocumentResponse = await GM.xmlHttpRequest({{ url: "http://localhost:{port}/html-document", responseType: "document" }});
    const htmlExternalDocumentResponse = await GM.xmlHttpRequest({{ url: "http://localhost:{port}/html-document-external", responseType: "document" }});
    const unsupportedDocumentResponse = await GM.xmlHttpRequest({{ url: "http://localhost:{port}/plain-document", responseType: "document" }});
    const malformedXmlResponse = await GM.xmlHttpRequest({{ url: "http://localhost:{port}/malformed-xml" }});
    const malformedDocumentResponse = await GM.xmlHttpRequest({{ url: "http://localhost:{port}/malformed-xml", responseType: "document" }});
    await GM.xmlHttpRequest({{ url: "http://localhost:{port}/xml-external" }});
    const jsonTypedResponse = await GM.xmlHttpRequest({{ url: "http://localhost:{port}/xhr-json", responseType: "json" }});
    const utf8JsonWithLegacyCharset = await GM.xmlHttpRequest({{ url: "http://localhost:{port}/xhr-json-charset", responseType: "json" }});
    const textWithDeclaredCharset = await GM.xmlHttpRequest({{ url: "http://localhost:{port}/xhr-json-charset", responseType: "text" }});
    const malformedJsonTypedResponse = await GM.xmlHttpRequest({{ url: "http://localhost:{port}/xhr-malformed-json", responseType: "json" }});
    const arrayBufferTypedResponse = await GM.xmlHttpRequest({{ url: "http://localhost:{port}/xhr-binary", responseType: "arraybuffer" }});
    const blobTypedResponse = await GM.xmlHttpRequest({{ url: "http://localhost:{port}/xhr-binary", responseType: "blob" }});
    const legacyResponseTypeMutation = await new Promise(resolve => {{
        const options = {{
            url: "http://localhost:{port}/xhr-json",
            responseType: "json",
            onload: response => resolve({{ response: response.response, responseText: response.responseText }}),
        }};
        GM_xmlhttpRequest(options);
        options.responseType = "text";
    }});
    const terminalResponse = async (responseType, abort) => {{
        const control = GM.xmlHttpRequest({{
            url: abort ? "http://localhost:{port}/slow-xhr" : "http://localhost:{port}/redirect-escape",
            responseType,
        }});
        if (abort)
            control.abort();
        return control.then(
            response => ({{ outcome: "loaded", response: response.response, responseText: response.responseText }}),
            response => ({{ outcome: abort ? "aborted" : "error", response: response.response, responseText: response.responseText, hasResponse: Object.prototype.hasOwnProperty.call(response, "response") }}),
        );
    }};
    r.xhrNoBodyTerminals = {{
        jsonAbort: await terminalResponse("json", true),
        jsonError: await terminalResponse("json", false),
        textAbort: await terminalResponse("text", true),
        textError: await terminalResponse("text", false),
    }};
    r.xhrTyped = {{
        jsonResponse: jsonTypedResponse.response,
        jsonResponseText: jsonTypedResponse.responseText,
        utf8JsonLabel: utf8JsonWithLegacyCharset.response.label,
        utf8JsonResponseText: utf8JsonWithLegacyCharset.responseText,
        declaredCharsetText: textWithDeclaredCharset.responseText,
        malformedJsonResponse: malformedJsonTypedResponse.response,
        malformedJsonResponseText: malformedJsonTypedResponse.responseText,
        arrayBufferBytes: [...new Uint8Array(arrayBufferTypedResponse.response)],
        arrayBufferResponseText: arrayBufferTypedResponse.responseText,
        blobBytes: [...new Uint8Array(await blobTypedResponse.response.arrayBuffer())],
        blobType: blobTypedResponse.response.type,
        blobResponseText: blobTypedResponse.responseText,
        legacyResponseTypeMutation,
    }};
    r.xhrXml = {{
        defaultText: defaultXmlResponse.responseText,
        defaultResponse: defaultXmlResponse.response,
        defaultRoot: defaultXmlResponse.responseXML?.documentElement?.localName || null,
        defaultValue: defaultXmlResponse.responseXML?.documentElement?.firstElementChild?.textContent || null,
        documentRoot: documentXmlResponse.response?.documentElement?.localName || null,
        documentXmlSame: documentXmlResponse.responseXML === documentXmlResponse.response,
        redirectedDocumentURL: redirectedDocumentResponse.response?.URL || null,
        redirectedFinalURL: redirectedDocumentResponse.finalUrl,
        windows1252Value: windows1252DocumentResponse.response?.documentElement?.firstElementChild?.textContent || null,
        declarationEncodingValue: declarationEncodedDocumentResponse.response?.documentElement?.firstElementChild?.textContent || null,
        htmlRoot: htmlDocumentResponse.response?.documentElement?.localName || null,
        htmlResponseXML: htmlDocumentResponse.responseXML,
        htmlExternalImageURL: htmlExternalDocumentResponse.response?.querySelector("img")?.src || null,
        unsupportedDocument: unsupportedDocumentResponse.response === null,
        unsupportedResponseXML: unsupportedDocumentResponse.responseXML,
        malformedDefaultXML: malformedXmlResponse.responseXML,
        malformedDocument: malformedDocumentResponse.response === null,
    }};
    try {{
        await GM.xmlHttpRequest({{ url: "http://forbidden.invalid/" }});
        r.unlistedDenied = false;
    }} catch (error) {{
        r.unlistedDenied = /@connect/.test(String(error.error));
    }}
    try {{
        await GM.xmlHttpRequest({{ url: "http://localhost:{port}/redirect-escape" }});
        r.redirectDenied = false;
    }} catch (error) {{
        r.redirectDenied = true;
    }}
    const invalidXhrPromise = GM.xmlHttpRequest({{}});
    r.invalidXhrAbortAvailable = typeof invalidXhrPromise.abort === "function";
    invalidXhrPromise.abort();
    r.invalidXhrRejected = await invalidXhrPromise.then(() => false, () => true);
    const completedXhrPromise = GM.xmlHttpRequest({{ url: "http://localhost:{port}/api" }});
    await completedXhrPromise;
    completedXhrPromise.abort();
    r.completedXhrAbortHarmless = true;
    r.modernXhrImmediateAbort = await new Promise(resolve => {{
        const events = [];
        const control = GM.xmlHttpRequest({{
            url: "http://localhost:{port}/slow-xhr",
            onreadystatechange: response => events.push(`ready:${{response.readyState}}`),
            onloadstart: () => events.push("loadstart"),
            onprogress: () => events.push("progress"),
            onabort: () => events.push("abort"),
            onload: () => events.push("load"),
            onerror: () => events.push("error"),
            onloadend: () => events.push("loadend"),
        }});
        if (typeof control.abort !== "function")
            return resolve({{ outcome: "missing-abort", events }});
        control.abort();
        control.then(() => resolve({{ outcome: "loaded", events }}), () => setTimeout(() => resolve({{ outcome: "aborted", events }}), 0));
    }});
    r.modernXhrDelayedAbort = await new Promise(resolve => {{
        const events = [];
        const control = GM.xmlHttpRequest({{
            url: "http://localhost:{port}/slow-xhr",
            onabort: () => events.push("abort"),
            onload: () => events.push("load"),
            onerror: () => events.push("error"),
            onloadend: () => events.push("loadend"),
        }});
        setTimeout(() => control.abort(), 50);
        control.then(() => resolve({{ outcome: "loaded", events }}), () => setTimeout(() => resolve({{ outcome: "aborted", events }}), 0));
    }});
    root.dataset.step = "legacyXhr";
    r.legacyXhr = await new Promise(resolve => GM_xmlhttpRequest({{
        url: "http://localhost:{port}/api",
        onload: response => resolve(response.responseText),
        onerror: () => resolve("error"),
    }}));
    root.dataset.step = "clipboard";
    await GM.setClipboard("gm clipboard fixture");
    await GM.setClipboard("<b>gm html clipboard fixture</b>", {{ type: "html", mimetype: "text/html" }});
    await GM.setClipboard("<i>gm html MIME alias</i>", "text/html");
    let unsupportedClipboardFormatRejected = false;
    try {{
        await GM.setClipboard("must not be written", "image/svg+xml");
    }} catch (error) {{
        unsupportedClipboardFormatRejected = error instanceof TypeError;
    }}
    if (!unsupportedClipboardFormatRejected) throw new Error("unsupported clipboard format was accepted");
    let mismatchedClipboardFormatRejected = false;
    try {{
        await GM.setClipboard("must not be written", {{ type: "html", mimetype: "text/plain" }});
    }} catch (error) {{
        mismatchedClipboardFormatRejected = error instanceof TypeError;
    }}
    if (!mismatchedClipboardFormatRejected) throw new Error("conflicting clipboard MIME metadata was accepted");
    GM_setClipboard("<strong>legacy html clipboard fixture</strong>", {{ type: "html", mimetype: "text/html" }});
    r.clipboard = "ok";
    const divCountBeforeNotification = document.querySelectorAll("div").length;
    r.legacyNotificationReturn = GM_notification({{ text: "fixture notification", title: "GM", timeout: 60000 }}) === undefined;
    r.notification = document.querySelectorAll("div").length > divCountBeforeNotification;
    let notificationClickCount = 0;
    let notificationDoneValues = [];
    const notificationOriginalConsoleError = console.error;
    console.error = () => {{ throw new Error("fixture console reporter"); }};
    const beforeClickNotification = new Set(document.querySelectorAll("div"));
    const clickNotification = GM.notification({{
        text: "<img src='http://localhost:{port}/notification-html-hit'>",
        title: "Callback fixture",
        onclick() {{ ++notificationClickCount; clickNotificationHost.click(); throw new Error("fixture click callback"); }},
        ondone(clicked) {{ notificationDoneValues.push(clicked); throw new Error("fixture done callback"); }},
        timeout: 60000,
    }});
    const clickNotificationHost = [...document.querySelectorAll("div")].find(node => !beforeClickNotification.has(node));
    if (!clickNotificationHost)
        throw new Error("modern notification host was not created");
    clickNotificationHost.click();
    const clickNotificationResult = await clickNotification;
    console.error = notificationOriginalConsoleError;
    let removedNotificationDoneCount = 0;
    const beforeRemoveNotification = new Set(document.querySelectorAll("div"));
    const removeNotification = GM.notification({{
        text: "remove handle fixture",
        ondone(clicked) {{ if (clicked === false) ++removedNotificationDoneCount; }},
        timeout: 60000,
    }});
    const removeNotificationHost = [...document.querySelectorAll("div")].find(node => !beforeRemoveNotification.has(node));
    if (!removeNotificationHost || typeof removeNotification.remove !== "function")
        throw new Error("modern notification did not provide a remove handle");
    const removeOperation = removeNotification.remove();
    removeNotification.remove();
    removeNotificationHost.click();
    const removeOperationIsPromise = removeOperation instanceof Promise;
    await removeOperation;
    const removeNotificationResult = await removeNotification;
    const beforeTimeoutNotification = new Set(document.querySelectorAll("div"));
    let timeoutDoneCount = 0;
    const timeoutNotification = GM.notification({{
        text: "timeout callback fixture",
        ondone(clicked) {{ if (clicked === false) ++timeoutDoneCount; throw new Error("fixture timeout callback"); }},
        timeout: 10,
    }});
    const timeoutNotificationHost = [...document.querySelectorAll("div")].find(node => !beforeTimeoutNotification.has(node));
    const timeoutNotificationResult = await timeoutNotification;
    r.notificationLifecycle = {{
        legacyReturn: r.legacyNotificationReturn,
        clickResult: clickNotificationResult,
        clickCount: notificationClickCount,
        doneValues: notificationDoneValues,
        clickHostRemoved: !clickNotificationHost.isConnected,
        removeOperationIsPromise,
        removeResult: removeNotificationResult,
        removeDoneCount: removedNotificationDoneCount,
        removeHostRemoved: !removeNotificationHost.isConnected,
        timeoutResult: timeoutNotificationResult,
        timeoutDoneCount,
        timeoutHostRemoved: !timeoutNotificationHost.isConnected,
    }};
    if (location.pathname === "/page-a") {{
        root.dataset.step = "download";
        const completedModernDownload = GM.download({{ url: "http://localhost:{port}/file.bin", name: "gm-file.bin" }});
        if (typeof completedModernDownload.abort !== "function")
            throw new Error("GM.download Promise did not expose abort()");
        await completedModernDownload;
        completedModernDownload.abort();
        r.download = "ok";
        r.downloadAbortAfterCompletion = true;
        const invalidModernDownload = GM.download({{}});
        r.downloadInvalidAbort = typeof invalidModernDownload.abort === "function";
        invalidModernDownload.abort();
        r.downloadInvalidRejected = await invalidModernDownload.then(() => false, () => true);
        r.downloadAllowedRedirect = await GM.download({{ url: "http://localhost:{port}/download-redirect-allowed", name: "gm-redirect-allowed.bin" }})
            .then(() => "loaded", () => "error");
        r.downloadRedirectDenied = await new Promise(resolve => GM_download({{
            url: "http://localhost:{port}/download-redirect-escape",
            name: "gm-redirect-denied.bin",
            onload: () => resolve("loaded"),
            onerror: () => resolve("denied"),
        }}));
        r.downloadCredentialsDenied = await new Promise(resolve => GM_download({{
            url: "http://localhost:{port}/download-redirect-credentials",
            name: "gm-credential-redirect.bin",
            onload: () => resolve("loaded"),
            onerror: () => resolve("denied"),
        }}));
        r.downloadAbort = await new Promise(resolve => {{
            const handle = GM_download({{
                url: "http://localhost:{port}/slow-file.bin",
                name: "gm-aborted.bin",
                onload: () => resolve("completed"),
                onerror: () => resolve("aborted"),
            }});
            setTimeout(() => handle.abort(), 50);
        }});
        r.downloadAbortModern = await new Promise(resolve => {{
            const handle = GM.download({{ url: "http://localhost:{port}/slow-file.bin", name: "gm-modern-aborted.bin" }});
            if (typeof handle.abort !== "function")
                return resolve("missing-abort");
            setTimeout(() => handle.abort(), 50);
            handle.then(() => resolve("completed"), () => resolve("aborted"));
        }});
        r.downloadAbortModernImmediate = await new Promise(resolve => {{
            const handle = GM.download({{ url: "http://localhost:{port}/slow-file.bin", name: "gm-modern-immediate-aborted.bin" }});
            if (typeof handle.abort !== "function")
                return resolve("missing-abort");
            handle.abort();
            handle.then(() => resolve("completed"), () => resolve("aborted"));
        }});
        const openedTab = GM_openInTab("{origin}/opened", true);
        r.openTabLifecycle = await new Promise(resolve => {{
            const timeout = setTimeout(() => resolve({{ closed: openedTab.closed, onclose: false }}), 5000);
            openedTab.onclose = () => {{
                clearTimeout(timeout);
                resolve({{ closed: openedTab.closed, onclose: true }});
            }};
            setTimeout(() => openedTab.close(), 500);
        }});
        if (location.pathname === "/page-a") {{
            const retainedTab = GM_openInTab("{origin}/retained-open-tab", true);
            r.openTabRetained = !!retainedTab;
        }}
    }}
    root.dataset.gm = JSON.stringify(r);
}})().catch(error => {{
    document.documentElement.dataset.gmError = String(error && (error.stack || error.error) || error);
}});
"""


def commit_boundary_userscript(port):
    origin = f"http://localhost:{port}"
    return f"""// ==UserScript==
// @name Commit boundary capability fixture
// @namespace ladybird-test
// @version 1.0.0
// @match {origin}/page-commit-boundary*
// @run-at document-end
// @grant GM.setValue
// ==/UserScript==
(async () => {{
    try {{
        await GM.setValue("commit-boundary-proof", "committed");
        document.documentElement.dataset.commitBoundary = "committed";
    }} catch (error) {{
        document.documentElement.dataset.commitBoundary = "failed:" + String(error);
    }}
    addEventListener("hashchange", async () => {{
        try {{
            await GM.setValue("commit-boundary-hash", "same-document");
            document.documentElement.dataset.sameDocumentCapability = "ok";
        }} catch (error) {{
            document.documentElement.dataset.sameDocumentCapability = "failed:" + String(error);
        }}
    }});
}})();
"""


USERSTYLE = """/* ==UserStyle==
@name GM fixture style
@namespace ladybird-test
@version 1.0.0
@var color accent "Accent" #ff0000
@var dropdown density "Density" {
 * "compact:Compact": "1px",
 * "expanded:Expanded*": "2px"
 * }
@var image logo "Logo" {
 * "small:Small": "url(\\\"data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGP4z8DwHwAFAAH/iZk9HQAAAABJRU5ErkJggg==\\\")",
 * "large:Large*": "url(\\\"data:image/png;base64,iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGNgYGD4DwABBAEAX+XDSwAAAABJRU5ErkJggg==\\\")"
 * }
==/UserStyle== */
@-moz-document domain("127.0.0.1") {
    #styled { color: var(--accent); }
    #dropdown-styled { letter-spacing: var(--density); }
    #image-variable-probe { width: 100px; height: 100px; background-image: var(--logo); }
}
"""


def userstyle_without_small_image_option():
    return "\n".join(line for line in USERSTYLE.splitlines() if '"small:Small"' not in line) + "\n"


def data_svg_userstyle(port):
    nested_url = f"http://127.0.0.1:{port}/nested-svg-hit"
    svg = f'<svg xmlns="http://www.w3.org/2000/svg" width="100" height="100"><image href="{nested_url}" width="100" height="100"/></svg>'
    data_url = "data:image/svg+xml," + urllib.parse.quote(svg, safe="")
    return f"""/* ==UserStyle==
@name Data SVG resource policy fixture
@namespace ladybird-test
@version 1.0.0
==/UserStyle== */
#nested-svg-probe {{ width: 100px; height: 100px; background-image: url(\"{data_url}\"); }}
"""


def data_png_userstyle():
    data_url = "data:image/png;base64," + base64.b64encode(tiny_png()).decode("ascii")
    return f"""/* ==UserStyle==
@name Raster PNG data URL policy fixture
@namespace ladybird-test
@version 1.0.0
==/UserStyle== */
#raster-data-probe {{ width: 100px; height: 100px; background-image: url(\"{data_url}\"); }}
"""


def png_chunk(kind, data):
    checksum = zlib.crc32(kind + data) & 0xFFFFFFFF
    return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", checksum)


def oversized_dimension_png():
    header = struct.pack(">IIBBBBB", 4097, 1, 8, 6, 0, 0, 0)
    return b"\x89PNG\r\n\x1a\n" + png_chunk(b"IHDR", header) + png_chunk(b"IDAT", zlib.compress(b"\0")) + png_chunk(b"IEND", b"")


def html_masquerade_userstyle(port):
    nested_url = f"http://127.0.0.1:{port}/html-masquerade-hit"
    html = f'<html><img src="{nested_url}"></html>'.encode()
    data_url = "data:image/png;base64," + base64.b64encode(html).decode("ascii")
    return f"""/* ==UserStyle==
@name HTML masquerading as PNG fixture
@namespace ladybird-test
@version 1.0.0
==/UserStyle== */
#html-masquerade-probe {{ width: 100px; height: 100px; background-image: url(\"{data_url}\"); }}
"""


def oversized_png_userstyle():
    data_url = "data:image/png;base64," + base64.b64encode(oversized_dimension_png()).decode("ascii")
    return f"""/* ==UserStyle==
@name Oversized PNG dimensions fixture
@namespace ladybird-test
@version 1.0.0
==/UserStyle== */
#oversized-png-probe {{ width: 100px; height: 100px; background-image: url(\"{data_url}\"); }}
"""


def page_variable_userstyle():
    return """/* ==UserStyle==
@name Inherited URL variable policy fixture
@namespace ladybird-test
@version 1.0.0
==/UserStyle== */
#page-var-probe { width: 100px; height: 100px; background-image: var(--page-image); }
#nested-var-probe { width: 100px; height: 100px; --nested-image: var(--page-image); background-image: var(--missing, var(--nested-image)); }
"""


def direct_external_userstyle(port):
    return f"""/* ==UserStyle==
@name Direct external resource policy fixture
@namespace ladybird-test
@version 1.0.0
==/UserStyle== */
#direct-css-probe {{ width: 100px; height: 100px; background-image: url(http://127.0.0.1:{port}/direct-css-hit); }}
"""


def variable_userstyle(port):
    return f"""/* ==UserStyle==
@name Generated variable resource policy fixture
@namespace ladybird-test
@version 1.0.0
@var text payload \"Image payload\" none
==/UserStyle== */
#variable-css-probe {{ width: 100px; height: 100px; background-image: var(--payload); }}
"""


def start_webdriver(webdriver_binary, profile):
    port = helpers["unused_port"]()
    downloads_directory = profile / "downloads"
    downloads_directory.mkdir(parents=True, exist_ok=True)
    process = subprocess.Popen([
        webdriver_binary, "--headless", "-l", "127.0.0.1", "-p", str(port), "--profile-path", str(profile),
    ], env={**os.environ, "XDG_DOWNLOAD_DIR": str(downloads_directory)})
    helpers["wait_for_port"](port)
    session = helpers["create_session"](port)
    return process, port, session


INSTALL_SCRIPT = WAIT_HELPER + """
const [kind, source, name] = arguments;
const done = arguments[arguments.length - 1];
(async () => {
    try {
        const editor = document.querySelector("#source-editor");
        document.querySelector(kind === "style" ? "#new-style" : "#new-script").click();
        editor.value = source;
        editor.dispatchEvent(new Event("input", { bubbles: true }));
        document.querySelector("#stage-source").click();
        await waitFor(() => !document.querySelector("#review-panel").hidden && !document.querySelector("#confirm-save").disabled, "review", 20000);
        for (const box of document.querySelectorAll("#grant-options input[type=checkbox]"))
            box.checked = true;
        document.querySelector("#confirm-save").click();
        document.querySelector(kind === "style" ? "#tab-style" : "#tab-script").click();
        await waitFor(() => [...document.querySelectorAll(".list-row")].find(row => row.textContent.includes(name)), "saved row");
        done({ saved: true, summary: document.querySelector("#review-summary").textContent });
    } catch (error) {
        done({ error: String(error), status: document.querySelector("#global-status")?.textContent, summary: document.querySelector("#review-summary")?.textContent });
    }
})();
"""


def run_test(webdriver_binary):
    server = FixtureServer()
    server_thread = threading.Thread(target=server.serve_forever, daemon=True)
    server_thread.start()
    port = server.server_address[1]
    origin = f"http://127.0.0.1:{port}"

    with tempfile.TemporaryDirectory(prefix="ladybird-customization-gm-") as directory:
        process, webdriver_port, session = start_webdriver(webdriver_binary, Path(directory))
        try:
            def raw(method, path, body=None):
                status, payload, raw_text = helpers["request"](webdriver_port, method, f"/session/{session}/{path}", body)
                assert status == 200, f"WebDriver {method} {path} failed with HTTP {status}: {raw_text}"
                value = payload["value"]
                if isinstance(value, dict) and value.get("error"):
                    raise AssertionError(f"WebDriver {path} returned {value}")
                return value

            def command(path, body=None):
                return raw("POST", path, body or {})

            def execute(script, *args):
                return command("execute/sync", {"script": script, "args": list(args)})

            def execute_async(script, *args):
                result = command("execute/async", {"script": script, "args": list(args)})
                assert isinstance(result, dict) and not result.get("error"), f"async step failed: {result!r}"
                return result

            def wait_for(script, label, timeout=15.0):
                deadline = time.time() + timeout
                value = None
                while time.time() < deadline:
                    value = execute(script)
                    if value:
                        return value
                    time.sleep(0.05)
                raise AssertionError(f"Timed out waiting for {label}; last value {value!r}")

            command("timeouts", {"script": 30000, "pageLoad": 30000})
            first_handle = raw("GET", "window")

            # Install the userscript and the user style through the manager's review flow.
            command("url", {"url": "about:customization"})
            install = execute_async(INSTALL_SCRIPT, "script", userscript(port), "GM API fixture")
            assert "Downloaded 3 dependencies" in install["summary"], f"dependencies were not fetched at review: {install!r}"
            execute_async(INSTALL_SCRIPT, "style", USERSTYLE, "GM fixture style")
            execute_async(INSTALL_SCRIPT, "style", data_png_userstyle(), "Raster PNG data URL policy fixture")
            execute_async(INSTALL_SCRIPT, "style", variable_userstyle(port), "Generated variable resource policy fixture")

            # The text variable is independently validated before persistence. An attempted URL
            # value must remain unapplied and must not trigger a request from the custom property.
            execute_async(WAIT_HELPER + """
            const [values] = arguments;
            const done = arguments[arguments.length - 1];
            (async () => {
                const bridge = window.ladybird;
                const originalSendMessage = bridge.sendMessage;
                window.__styleVariableRequestId = null;
                window.__styleVariableOutcome = null;
                const watchedSendMessage = function(name, data) {
                    if (name === "setCustomizationStyleVariables")
                        window.__styleVariableRequestId = data.requestId;
                    return originalSendMessage.call(bridge, name, data);
                };
                bridge.sendMessage = watchedSendMessage;
                const captureVariableResult = event => {
                    if (event.detail?.name === "customizationMutationResult"
                        && event.detail.data?.requestId === window.__styleVariableRequestId)
                        window.__styleVariableOutcome = event.detail.data;
                };
                document.addEventListener("WebUIMessage", captureVariableResult, true);
                try {
                    document.querySelector("#tab-style").click();
                    const row = await waitFor(() => [...document.querySelectorAll(".list-row")]
                        .find(item => item.textContent.includes("Generated variable resource policy fixture"))?.querySelector(".item-select"), "variable style row");
                    row.click();
                    await waitFor(() => document.querySelector('#variables-form [data-variable-name="payload"]'), "payload variable");
                    for (const value of values) {
                        // Reacquire the live control after every asynchronous native response. A
                        // failed save or selection refresh must not leave the next write aimed at
                        // a detached input whose value is absent from saveVariables()' form scan.
                        const input = document.querySelector('#variables-form [data-variable-name="payload"]');
                        if (!input || !input.isConnected || input.dataset.variableType !== "text")
                            throw new Error("payload variable control was replaced or detached");
                        input.value = value;
                        if (input.value !== value)
                            throw new Error("payload input did not retain the exact attempted value");
                        window.__styleVariableRequestId = null;
                        window.__styleVariableOutcome = null;
                        document.querySelector("#save-variables").click();
                        const outcome = await waitFor(() => window.__styleVariableOutcome, "correlated variable response");
                        if (outcome.success !== false || !String(outcome.message || "").toLowerCase().includes("invalid"))
                            throw new Error("unsafe variable backend result was not a correlated invalid-value rejection: " + JSON.stringify(outcome));
                    }
                    if (bridge.sendMessage !== watchedSendMessage)
                        throw new Error("the style variable bridge wrapper was replaced unexpectedly");
                    bridge.sendMessage = originalSendMessage;
                    document.removeEventListener("WebUIMessage", captureVariableResult, true);
                    done({ ok: true });
                } catch (error) {
                    bridge.sendMessage = originalSendMessage;
                    document.removeEventListener("WebUIMessage", captureVariableResult, true);
                    done({ error: String(error), selectedIdPresent: !!document.querySelector("#source-editor")?.value });
                }
            })();
            """, [
                f"url(http://127.0.0.1:{port}/variable-css-hit)",
                f"u\\72l(http://127.0.0.1:{port}/variable-css-hit)",
                f"image-set(url(http://127.0.0.1:{port}/variable-css-hit) 1x)",
                f"red; @import url(http://127.0.0.1:{port}/variable-css-hit)",
            ])

            # Page A: GM APIs.
            handles_before_open = raw("GET", "window/handles")
            command("url", {"url": f"{origin}/page-a"})
            wait_for("return document.querySelector('#resource-control')?.naturalWidth === 1", "resource control image")
            # Trigger image decode/layout and capture the actual CSS image loading result.
            backgrounds = execute("return ['raster-data-probe', 'variable-css-probe', 'image-variable-probe'].map(id => { const element = document.getElementById(id); element.getBoundingClientRect(); return getComputedStyle(element).backgroundImage; })")
            raw("GET", "screenshot")
            time.sleep(1.0)
            assert backgrounds[0] != "none" and "data:image/png" in backgrounds[0], f"safe PNG data URL was not applied: {backgrounds!r}"
            assert backgrounds[1] == "none", f"safe default text variable should not create an image: {backgrounds!r}"
            assert backgrounds[2] != "none" and "data:image/png" in backgrounds[2], f"metadata-owned image variable was not applied: {backgrounds!r}"
            assert execute("return getComputedStyle(document.querySelector('#styled')).color") == "rgb(255, 0, 0)", "approved metadata color variable did not apply"
            assert server.count("/resource-control-hit") == 1, "fixture server did not observe its positive-control image request"
            assert server.count("/page-variable-hit") == 0, "page's same-name URL custom property affected an approved metadata variable"
            try:
                result_json = wait_for("return document.documentElement.dataset.gm || document.documentElement.dataset.gmError && ('ERROR ' + document.documentElement.dataset.gmError)", "GM fixture results", 30)
            except AssertionError:
                raise AssertionError(f"GM fixture stalled: {execute('return JSON.stringify(document.documentElement.dataset)')} server={server.counts}")
            assert not result_json.startswith("ERROR"), f"userscript failed: {result_json}"
            r = json.loads(result_json)
            assert r["count"] == 1 and r["promiseValue"] == 1, f"GM storage failed: {r!r}"
            assert r["temp"] == {"nested": [1, 2]} and r["tempAfterDelete"] == "gone", f"GM value round trip failed: {r!r}"
            assert r["list"] == ["count"], f"GM_listValues unexpected: {r['list']!r}"
            assert r["info"] == ["GM API fixture", "Ladybird", "1.0.0"], f"GM_info wrong: {r['info']!r}"
            assert r["requireLoaded"] == "required", f"@require did not run: {r!r}"
            assert r["resource"] == "resource text ✓", f"@resource text wrong: {r!r}"
            assert r["resourceBlobURL"].startswith("blob:"), "legacy GM_getResourceURL did not default to a Blob URL"
            assert r["resourceBlobURLCached"] is True and r["modernResourceBlobURL"] == r["resourceBlobURL"], "resource Blob URL was not reused in the world"
            assert r["resourceDataURL"].startswith("data:image/png;base64,"), "explicit data URL mode did not preserve resource MIME and bytes"
            blob_payload = execute_async("""
                const done = arguments[arguments.length - 1];
                const url = JSON.parse(document.documentElement.dataset.gm).resourceBlobURL;
                fetch(url).then(async response => {
                    const bytes = new Uint8Array(await response.arrayBuffer());
                    done({ ok: response.ok, type: response.headers.get("Content-Type"), signature: [...bytes.slice(0, 8)] });
                }).catch(() => done({ ok: false }));
            """)
            assert blob_payload == {"ok": True, "type": "image/png", "signature": [137, 80, 78, 71, 13, 10, 26, 10]}, f"Blob resource did not preserve resource bytes/MIME: {blob_payload!r}"
            assert r["unsafeWindow"] == "page-world" and r["isolatedPageGlobal"] == "undefined", f"world semantics wrong: {r!r}"
            assert r["styleNodeCreated"] is True, f"GM_addStyle did not create its connected style node: {r!r}"
            assert r["modernDOMHelpers"] == [True, True, True, True], f"modern GM.addStyle/GM.addElement did not return usable elements synchronously and remain await-compatible: {r['modernDOMHelpers']!r}"
            assert r["xhr"] == [200, "api:1", True], f"GM_xmlhttpRequest failed: {r['xhr']!r}"
            xhr_state_events = r["xhrReadyStateEvents"]
            xhr_state_transitions = [event for event in xhr_state_events if event.startswith("ready:")]
            assert xhr_state_transitions == ["ready:1", "ready:2", "ready:3", "ready:4"], f"GM.xmlHttpRequest did not report each available readyState transition exactly once: {xhr_state_events!r}"
            assert xhr_state_events.index("ready:1") < xhr_state_events.index("loadstart:1"), f"readyState 1 should be reported before loadstart: {xhr_state_events!r}"
            assert xhr_state_events.index("ready:2") < xhr_state_events.index("ready:3"), f"headers-received state should precede loading: {xhr_state_events!r}"
            assert xhr_state_events.index("ready:3") < xhr_state_events.index("progress:3"), f"readyState 3 should be reported before progress: {xhr_state_events!r}"
            assert xhr_state_events.index("ready:4") < xhr_state_events.index("load:4") < xhr_state_events.index("loadend:4"), f"readyState 4 should precede terminal events: {xhr_state_events!r}"
            assert r["xhrHeadersAtState2"] == [200, True, "", 0, 256 * 1024], f"GM.xmlHttpRequest did not expose final response headers before body data: {r['xhrHeadersAtState2']!r}"
            assert r["xhrLargeHeaderOutcome"] == ["error", 0, "Response headers exceeded the GM XHR size limit", ""] and r["xhrLargeHeaderCallback"] == [0, "Response headers exceeded the GM XHR size limit", ""], f"oversized response headers were not rejected and settled cleanly: {r['xhrLargeHeaderOutcome']!r}, {r['xhrLargeHeaderCallback']!r}"
            # The 64 KiB policy caps serialized header text, not the full JSON IPC envelope.
            # Oversize rejection must happen before exposing state 2 or any partial header text.
            assert r["xhrLargeHeaderReadyStates"] == [1, 4], f"oversized headers exposed a headers-received/loading state before terminal error: {r['xhrLargeHeaderReadyStates']!r}"
            assert r["xhrLargeHeaderValues"] == ["", ""], f"oversized headers were partially exposed before rejection: {r['xhrLargeHeaderValues']!r}"
            redirect_states = r["xhrRedirectStates"]
            redirect_transitions = [state[0] for state in redirect_states]
            assert redirect_transitions in ([1, 2, 4], [1, 2, 3, 4]), f"redirect intermediate response leaked or final state transitions were missing: {redirect_states!r}"
            assert all(state[1] == f"http://127.0.0.1:{port}/xhr-redirect-final" for state in redirect_states if state[0] >= 2), f"redirect response exposed a non-final URL: {redirect_states!r}"
            assert all(loaded <= len(b"redirect final") for loaded in r["xhrRedirectProgress"]), f"progress from the intermediate redirect body leaked: {r['xhrRedirectProgress']!r}"
            assert redirect_states[1][2] is True and r["xhrRedirectFinal"] == [f"http://127.0.0.1:{port}/xhr-redirect-final", "redirect final"], f"final response headers/body missing after redirect: {redirect_states!r}, {r['xhrRedirectFinal']!r}"
            assert r["xhrReentrantAbort"] == {
                "outcome": "aborted",
                "events": ["ready:1", "loadstart:1", "ready:2", "ready:4", "abort:4", "loadend:4"],
            }, f"reentrant abort after readystatechange dispatched stale or duplicate callbacks: {r['xhrReentrantAbort']!r}"
            thrown_callback_result = r["xhrThrownCallbacks"]
            thrown_callback_states = thrown_callback_result["states"]
            assert thrown_callback_result["outcome"] == "loaded" and thrown_callback_result["loadEnd"] is True, f"thrown XHR callbacks stranded settlement or loadend: {thrown_callback_result!r}"
            assert thrown_callback_states in ([1, 2, 4], [1, 2, 3, 4]), f"thrown XHR callbacks observed invalid or duplicate readyState transitions: {thrown_callback_result!r}"
            assert r["xhrXml"] == {
                "defaultText": "<?xml version='1.0'?><fixture><value>xml-ok</value></fixture>",
                "defaultResponse": "<?xml version='1.0'?><fixture><value>xml-ok</value></fixture>",
                "defaultRoot": "fixture",
                "defaultValue": "xml-ok",
                "documentRoot": "fixture",
                "documentXmlSame": True,
                "redirectedDocumentURL": f"http://127.0.0.1:{port}/xml",
                "redirectedFinalURL": f"http://127.0.0.1:{port}/xml",
                "windows1252Value": "café",
                "declarationEncodingValue": "café",
                "htmlRoot": "html",
                "htmlResponseXML": None,
                "htmlExternalImageURL": f"http://127.0.0.1:{port}/html-external-document-hit",
                "unsupportedDocument": True,
                "unsupportedResponseXML": None,
                "malformedDefaultXML": None,
                "malformedDocument": True,
            }, f"GM.xmlHttpRequest XML response fields were incorrect: {r['xhrXml']!r}"
            assert r["xhrTyped"] == {
                "jsonResponse": {"fixture": True, "count": 7},
                "jsonResponseText": None,
                "utf8JsonLabel": "café",
                "utf8JsonResponseText": None,
                "declaredCharsetText": '{"label":"cafÃ©"}',
                "malformedJsonResponse": None,
                "malformedJsonResponseText": None,
                "arrayBufferBytes": [0, 15, 127, 255],
                "arrayBufferResponseText": None,
                "blobBytes": [0, 15, 127, 255],
                "blobType": "application/octet-stream",
                "blobResponseText": None,
                "legacyResponseTypeMutation": {
                    "response": {"fixture": True, "count": 7},
                    "responseText": None,
                },
            }, f"GM XHR responseType fields did not match XHR-compatible values: {r['xhrTyped']!r}"
            assert r["xhrNoBodyTerminals"] == {
                "jsonAbort": {"outcome": "aborted", "response": None, "responseText": None, "hasResponse": True},
                "jsonError": {"outcome": "error", "response": None, "responseText": None, "hasResponse": True},
                "textAbort": {"outcome": "aborted", "response": "", "responseText": "", "hasResponse": True},
                "textError": {"outcome": "error", "response": "", "responseText": "", "hasResponse": True},
            }, f"GM XHR no-body abort/error response fields were incorrect: {r['xhrNoBodyTerminals']!r}"
            assert server.count("/xml-dtd-hit") == 0, "parsing a GM XHR XML response fetched its external DTD"
            assert server.count("/html-external-document-hit") == 0, "parsing a GM XHR HTML response fetched an external resource"
            assert r["legacyXhr"] == "api:", f"legacy GM_xmlhttpRequest failed: {r!r}"
            assert r["invalidXhrAbortAvailable"] is True and r["invalidXhrRejected"] is True, "abort should be safe when GM.xmlHttpRequest validation rejects before creating a control"
            assert r["completedXhrAbortHarmless"] is True, "GM.xmlHttpRequest.abort after completion should be harmless"
            assert r["modernXhrImmediateAbort"] == {"outcome": "aborted", "events": ["ready:4", "abort", "loadend"]}, f"immediate modern XHR abort did not suppress queued nonterminal callbacks and settle once: {r['modernXhrImmediateAbort']!r}"
            assert r["modernXhrDelayedAbort"] == {"outcome": "aborted", "events": ["abort", "loadend"]}, f"delayed modern XHR abort did not settle exactly once: {r['modernXhrDelayedAbort']!r}"
            assert server.count("/slow-xhr") >= 1 and server.completed_count("/slow-xhr") == 0, "aborted modern XHR unexpectedly completed its loopback response"
            assert r["unlistedDenied"] is True, "request to a host outside @connect was not denied"
            assert r["redirectDenied"] is True and server.count("/escaped") == 0, "redirect escaped the @connect allowlist"
            assert r["clipboard"] == "ok" and r["notification"] is True and r["download"] == "ok", f"utility APIs failed: {r!r}"
            assert r["notificationLifecycle"] == {
                "legacyReturn": True,
                "clickResult": True,
                "clickCount": 1,
                "doneValues": [True],
                "clickHostRemoved": True,
                "removeOperationIsPromise": True,
                "removeResult": False,
                "removeDoneCount": 1,
                "removeHostRemoved": True,
                "timeoutResult": False,
                "timeoutDoneCount": 1,
                "timeoutHostRemoved": True,
            }, f"GM notification callbacks did not settle exactly once after callback exceptions: {r['notificationLifecycle']!r}"
            assert server.count("/notification-html-hit") == 0, "notification text was interpreted as markup"
            assert r["downloadAbortAfterCompletion"] is True, "GM.download.abort after settlement should be harmless"
            assert r["downloadInvalidAbort"] is True and r["downloadInvalidRejected"] is True, "GM.download abort should be safe when validation rejects before creating a control"
            assert r["downloadAllowedRedirect"] == "loaded", f"allowed GM_download redirect failed: {r!r}"
            assert r["downloadRedirectDenied"] == "denied", f"disallowed GM_download redirect was followed: {r!r}"
            assert r["downloadCredentialsDenied"] == "denied", f"credential-bearing GM_download redirect was followed: {r!r}"
            assert r["downloadAbort"] == "aborted", f"GM_download.abort did not cancel: {r!r}"
            assert r["downloadAbortModern"] == "aborted", f"GM.download.abort did not cancel: {r!r}"
            assert r["downloadAbortModernImmediate"] == "aborted", f"immediate GM.download.abort did not cancel: {r!r}"
            assert r["openTabLifecycle"] == {"closed": True, "onclose": True}, f"GM_openInTab handle did not report actual close exactly once: {r!r}"
            assert r["openTabRetained"] is True, "GM_openInTab did not return a handle for a second target"
            downloaded = Path(directory) / "downloads" / "gm-file.bin"
            assert downloaded.exists() and downloaded.read_bytes() == b"gm download fixture\n", "GM_download did not save the file"
            allowed_redirect = Path(directory) / "downloads" / "gm-redirect-allowed.bin"
            assert allowed_redirect.exists() and allowed_redirect.read_bytes() == b"gm download fixture\n", "allowed redirect download did not save the file"
            assert not (Path(directory) / "downloads" / "gm-redirect-denied.bin").exists(), "denied redirect left a file behind"
            assert not (Path(directory) / "downloads" / "gm-credential-redirect.bin").exists(), "credential-bearing redirect left a file behind"
            assert server.count("/download-escaped") == 0, "GM_download requested an @connect-denied redirect target"
            assert server.count("/download-credential-target") == 0, "GM_download requested a credential-bearing redirect target"
            assert not (Path(directory) / "downloads" / "gm-aborted.bin").exists(), "aborted GM_download left a file behind"
            assert not (Path(directory) / "downloads" / "gm-modern-aborted.bin").exists(), "aborted GM.download left a file behind"
            assert not (Path(directory) / "downloads" / "gm-modern-immediate-aborted.bin").exists(), "immediately aborted GM.download left a file behind"
            for _ in range(200):
                if server.count("/opened") >= 1:
                    break
                time.sleep(0.05)
            assert server.count("/opened") >= 1, "GM_openInTab did not open the URL"
            handles_after_open = raw("GET", "window/handles")
            for _ in range(200):
                if len(handles_after_open) == len(handles_before_open) + 1:
                    break
                time.sleep(0.05)
                handles_after_open = raw("GET", "window/handles")
            retained_handles = set(handles_after_open) - set(handles_before_open)
            assert len(retained_handles) == 1, f"close() did not close only its owned target tab: {handles_after_open!r}"
            retained_handle = next(iter(retained_handles))

            computed = execute("return [getComputedStyle(document.querySelector('#target')).color, getComputedStyle(document.querySelector('#styled')).color, typeof GM_setValue, !!document.querySelector('#gm-added')]")
            assert computed == ["rgb(1, 2, 3)", "rgb(255, 0, 0)", "undefined", True], f"style/isolation state wrong: {computed!r}"

            # Second tab running the same script: its startup GM_setValue("remote") must reach tab A's listener as remote.
            second = command("window/new", {"type": "tab"})["handle"]
            command("window", {"handle": second})
            command("url", {"url": f"{origin}/page-b"})
            second_json = wait_for("return document.documentElement.dataset.gm", "second tab GM results", 30)
            assert json.loads(second_json)["count"] == 2, f"second tab did not see persisted count: {second_json}"
            assert json.loads(second_json)["bulkValues"] == ["from-batch-a", "from-batch-b"], f"multi-key GM.setValues did not round-trip: {second_json}"

            # Menu command shown in the manager, invoked into tab A's page.
            command("url", {"url": "about:customization"})
            execute_async(WAIT_HELPER + """
            const done = arguments[arguments.length - 1];
            (async () => {
                try {
                    document.querySelector("#tab-menu").click();
                    const button = await waitFor(() => [...document.querySelectorAll("#menu-list .menu-row")]
                        .find(row => row.textContent.includes("/page-a"))?.querySelector(".menu-command"), "menu command for page A");
                    if (button.textContent !== "Fixture command") throw new Error("unexpected menu label " + button.textContent);
                    button.click();
                    await waitFor(() => document.querySelector("#global-status").textContent.includes("Ran"), "menu invocation");
                    done({ ok: true });
                } catch (error) { done({ error: String(error) }); }
            })();
            """)

            command("window", {"handle": first_handle})
            wait_for("return document.documentElement.dataset.menuRan === 'yes'", "menu command callback in page A")
            remote_change = wait_for("return document.documentElement.dataset.remoteChange && JSON.parse(document.documentElement.dataset.remoteChange)[1] === true && document.documentElement.dataset.remoteChange", "remote value change event in tab A")
            assert json.loads(remote_change) == ["from-2", True], f"remote change payload wrong: {remote_change}"
            batch_remote = wait_for("return document.documentElement.dataset.batchRemote && document.documentElement.dataset.batchRemote", "atomic sibling batch value notification")
            assert json.loads(batch_remote) == ["from-batch-a", "from-batch-b"], f"sibling callback observed a partial batch: {batch_remote}"

            # Metadata-backed variables are substituted in the isolated style source. A same-name
            # page custom property must neither override the approved literal nor trigger its URL.
            command("window", {"handle": second})
            execute_async(WAIT_HELPER + """
            const done = arguments[arguments.length - 1];
            (async () => {
                try {
                    document.querySelector("#tab-style").click();
                    const select = await waitFor(() => [...document.querySelectorAll(".list-row")].find(row => row.textContent.includes("GM fixture style"))?.querySelector(".item-select"), "style row");
                    select.click();
                    const input = await waitFor(() => document.querySelector("#variables-form [data-variable-name=accent]"), "variable control");
                    input.value = "#00ff00";
                    const dropdown = await waitFor(() => document.querySelector("#variables-form [data-variable-name=density]"), "dropdown variable control");
                    if (dropdown.tagName !== "SELECT" || dropdown.value !== "expanded")
                        throw new Error("Stylus dropdown did not use the bounded option control/default");
                    dropdown.value = "compact";
                    const image = await waitFor(() => document.querySelector("#variables-form [data-variable-name=logo]"), "image variable control");
                    if (image.tagName !== "SELECT" || image.value !== "large")
                        throw new Error("PNG-only image variable did not use the option control/default");
                    image.value = "small";
                    document.querySelector("#save-variables").click();
                    await waitFor(() => {
                        const status = document.querySelector("#global-status").textContent;
                        return status.includes("newly loaded matching documents") && status.includes("unchanged until navigation");
                    }, "variable values saved for future matching documents only");
                    done({ ok: true });
                } catch (error) { done({ error: String(error) }); }
            })();
            """)
            command("window", {"handle": first_handle})
            assert execute("return getComputedStyle(document.querySelector('#styled')).color") == "rgb(255, 0, 0)", "static user CSS stopped applying after a variable metadata update"
            assert execute("return getComputedStyle(document.querySelector('#dropdown-styled')).letterSpacing") == "2px", "dropdown setting replaced the already-loaded document"
            command("url", {"url": f"{origin}/page-style-after-variable"})
            wait_for("return document.querySelector('#styled') && getComputedStyle(document.querySelector('#styled')).color === 'rgb(0, 255, 0)'", "approved variable applied to new document")
            wait_for("return document.querySelector('#dropdown-styled') && getComputedStyle(document.querySelector('#dropdown-styled')).letterSpacing === '1px'", "Stylus dropdown option applied to new document")
            selected_image = execute("return getComputedStyle(document.querySelector('#image-variable-probe')).backgroundImage")
            assert "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGP4z8DwHwAFAAH/iZk9HQAAAABJRU5ErkJggg==" in selected_image, f"selected safe PNG image option was not applied to the new document: {selected_image!r}"
            assert server.count("/page-variable-hit") == 0, "page-defined same-name URL value overrode the metadata-owned literal"

            # If a source update removes an already-saved image option, the editor must show the
            # new metadata default and warn without persisting that fallback automatically.
            command("window", {"handle": second})
            stale_option_update = execute_async(WAIT_HELPER + """
            const [updatedSource] = arguments;
            const done = arguments[arguments.length - 1];
            (async () => {
                try {
                    document.querySelector("#customization-list").replaceChildren();
                    document.querySelector("#tab-script").click();
                    document.querySelector("#tab-style").click();
                    const row = await waitFor(() => [...document.querySelectorAll(".list-row")]
                        .find(item => item.textContent.includes("GM fixture style"))?.querySelector(".item-select"), "style row for stale-option update");
                    row.click();
                    const editor = await waitFor(() => document.querySelector("#source-editor")?.value.includes('"small:Small"') && document.querySelector("#source-editor"), "source with saved image option");
                    editor.value = updatedSource;
                    editor.dispatchEvent(new Event("input", { bubbles: true }));
                    document.querySelector("#stage-source").click();
                    await waitFor(() => !document.querySelector("#review-panel").hidden && !document.querySelector("#confirm-save").disabled, "source without old image option reviewed");
                    document.querySelector("#confirm-save").click();
                    await waitFor(() => document.querySelector("#review-panel").hidden
                        && !document.querySelector("#source-editor").value.includes('"small:Small"')
                        && document.querySelector("#source-editor").value.includes('"large:Large*"'), "updated style source promoted");

                    document.querySelector("#customization-list").replaceChildren();
                    document.querySelector("#tab-script").click();
                    document.querySelector("#tab-style").click();
                    const otherRow = await waitFor(() => [...document.querySelectorAll(".list-row")]
                        .find(item => item.textContent.includes("Raster PNG data URL policy fixture"))?.querySelector(".item-select"), "other style row");
                    otherRow.click();
                    await waitFor(() => document.querySelector("#source-editor").value.includes("raster-data-probe"), "other style selected");

                    const bridge = window.ladybird;
                    const originalSendMessage = bridge.sendMessage;
                    window.__staleVariableWrites = 0;
                    bridge.sendMessage = function(name, data) {
                        if (name === "setCustomizationStyleVariables")
                            window.__staleVariableWrites++;
                        return originalSendMessage.call(bridge, name, data);
                    };
                    try {
                        const updatedRow = await waitFor(() => [...document.querySelectorAll(".list-row")]
                            .find(item => item.textContent.includes("GM fixture style"))?.querySelector(".item-select"), "updated style row");
                        updatedRow.click();
                        const image = await waitFor(() => {
                            const input = document.querySelector('#variables-form [data-variable-name="logo"]');
                            const warning = [...document.querySelectorAll(".variable-warning")]
                                .find(item => item.textContent.includes("Saved choice is no longer available"));
                            return input?.value === "large" && warning ? { value: input.value, warning: warning.textContent } : null;
                        }, "stale image choice warning and default");
                        done({ ok: true, image, writeCount: window.__staleVariableWrites });
                    } finally {
                        bridge.sendMessage = originalSendMessage;
                    }
                } catch (error) { done({ error: String(error) }); }
            })();
            """, userstyle_without_small_image_option())
            assert stale_option_update.get("ok") is True, stale_option_update
            assert stale_option_update["image"]["value"] == "large", stale_option_update
            assert stale_option_update["writeCount"] == 0, f"opening stale UserCSS options wrote values implicitly: {stale_option_update!r}"

            command("window", {"handle": first_handle})
            command("url", {"url": f"{origin}/stale-image-before-save"})
            wait_for("return document.querySelector('#image-variable-probe')", "document with obsolete saved image choice")
            assert execute("return getComputedStyle(document.querySelector('#image-variable-probe')).backgroundImage") == "none", "stale image choice was silently replaced before explicit save"

            command("window", {"handle": second})
            stale_recovery_save = execute_async(WAIT_HELPER + """
            const done = arguments[arguments.length - 1];
            (async () => {
                try {
                    document.querySelector("#save-variables").click();
                    await waitFor(() => document.querySelector("#global-status").textContent.includes("Variable values saved"), "explicit stale-choice recovery save");
                    done({ ok: true });
                } catch (error) { done({ error: String(error) }); }
            })();
            """)
            assert stale_recovery_save.get("ok") is True, stale_recovery_save
            command("window", {"handle": first_handle})
            command("url", {"url": f"{origin}/stale-image-after-save"})
            wait_for("return document.querySelector('#image-variable-probe') && getComputedStyle(document.querySelector('#image-variable-probe')).backgroundImage.includes('iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGNgYGD4DwABBAEAX+XDSwAAAABJRU5ErkJggg==')", "metadata default image after explicit save")

            def toggle(name, tab, enabled):
                command("window", {"handle": second})
                execute_async(WAIT_HELPER + """
                const [name, tab, enabled] = arguments;
                const done = arguments[arguments.length - 1];
                (async () => {
                    try {
                        // Force a fresh list response so an old checkbox cannot determine the
                        // next requested state after earlier toggles.
                        document.querySelector("#customization-list").replaceChildren();
                        document.querySelector(tab).click();
                        const box = await waitFor(() => [...document.querySelectorAll(".list-row")].find(row => row.textContent.includes(name))?.querySelector(".list-enabled input"), "row toggle");
                        // A prior mutation can leave the same success text in the status node.
                        // Clear it before clicking so the wait below observes this request's reply.
                        document.querySelector("#global-status").textContent = "";
                        box.checked = enabled;
                        box.dispatchEvent(new Event("change", { bubbles: true }));
                        await waitFor(() => document.querySelector("#global-status").textContent.includes("Enablement saved"), "enablement");
                        // Reload from the native list API and verify the persisted active flag
                        // before the test navigates the other tab.
                        document.querySelector("#customization-list").replaceChildren();
                        document.querySelector(tab).click();
                        await waitFor(() => [...document.querySelectorAll(".list-row")]
                            .find(row => row.textContent.includes(name))?.querySelector(".list-enabled input")?.checked === enabled, "persisted enablement");
                        done({ ok: true });
                    } catch (error) { done({ error: String(error) }); }
                })();
                """, name, tab, enabled)
                command("window", {"handle": first_handle})

            toggle("GM fixture style", "#tab-style", False)
            assert execute("return getComputedStyle(document.querySelector('#styled')).color") == "rgb(0, 255, 0)", "live style replacement occurred before the supported navigation boundary"
            command("url", {"url": f"{origin}/page-style-after-disable"})
            wait_for("return document.querySelector('#styled') && getComputedStyle(document.querySelector('#styled')).color === 'rgb(0, 0, 0)'", "disabled style omitted from newly loaded document")
            assert execute("return getComputedStyle(document.querySelector('#target')).color") == "rgb(1, 2, 3)", "disabling the user style removed a non-owned sheet"

            # Enabling a style also takes effect at the next document boundary, not by replacing
            # the open document's non-author sheet collection.
            toggle("GM fixture style", "#tab-style", True)
            assert execute("return getComputedStyle(document.querySelector('#styled')).color") == "rgb(0, 0, 0)", "enabling a style replaced an already-loaded document"
            command("url", {"url": f"{origin}/page-style-after-enable"})
            wait_for("return document.querySelector('#styled') && getComputedStyle(document.querySelector('#styled')).color === 'rgb(0, 255, 0)'", "enabled style applied to newly loaded document")
            style_color_before_edit = execute("return getComputedStyle(document.querySelector('#styled')).color")

            # Editing an enabled style preserves the old sheet in existing documents and sends the
            # reviewed source revision to later documents.
            command("window", {"handle": second})
            command("url", {"url": "about:customization"})
            execute_async(WAIT_HELPER + """
            const done = arguments[arguments.length - 1];
            (async () => {
                try {
                    document.querySelector("#tab-style").click();
                    const row = await waitFor(() => [...document.querySelectorAll(".list-row")].find(item => item.textContent.includes("GM fixture style"))?.querySelector(".item-select"), "style to edit");
                    row.click();
                    const editor = await waitFor(() => document.querySelector("#source-editor")?.value.includes("var(--accent)") && document.querySelector("#source-editor"), "style source");
                    const originalRule = "#styled { color: var(--accent); }";
                    if (!editor.value.includes(originalRule)) throw new Error("original style rule was not found");
                    // Edit the CSS declaration specifically so the new-document assertion observes
                    // a real style change independent of the metadata's current variable value.
                    editor.value = editor.value.replace(originalRule, "#styled { color: #0000ff; }");
                    editor.dispatchEvent(new Event("input", { bubbles: true }));
                    document.querySelector("#stage-source").click();
                    await waitFor(() => !document.querySelector("#review-panel").hidden && !document.querySelector("#confirm-save").disabled, "edited style review", 20000);
                    // The earlier stale-option scenario promoted a local source revision, so this
                    // subsequent source edit must explicitly acknowledge replacing local edits.
                    const overwriteRow = document.querySelector("#overwrite-row");
                    const overwrite = document.querySelector("#overwrite-local-edits");
                    if (overwriteRow.hidden || overwrite.checked)
                        throw new Error("local source overwrite was not presented as an unchecked confirmation");
                    overwrite.checked = true;
                    // The previous successful install also leaves "Saved." behind.
                    // Require the review to close after promotion. confirmSave() then reloads
                    // the selected item asynchronously, whose "Loaded …" status can replace its
                    // own "Saved." status before this fixture polls.
                    document.querySelector("#global-status").textContent = "";
                    const previousContext = document.querySelector("#editor-context").textContent;
                    document.querySelector("#confirm-save").click();
                    await waitFor(() => document.querySelector("#review-panel").hidden
                        && document.querySelector("#source-editor").value.includes("#0000ff")
                        && document.querySelector("#editor-context").textContent !== previousContext, "edited style promotion and reload");
                    done({ ok: true });
                } catch (error) { done({ error: String(error) }); }
            })();
            """)
            command("window", {"handle": first_handle})
            style_color_after_edit = execute("return getComputedStyle(document.querySelector('#styled')).color")
            assert style_color_after_edit == style_color_before_edit, f"editing a style replaced an already-loaded document: before={style_color_before_edit!r}, after={style_color_after_edit!r}"
            command("url", {"url": f"{origin}/page-style-after-edit"})
            wait_for("return document.querySelector('#styled') && getComputedStyle(document.querySelector('#styled')).color === 'rgb(0, 0, 255)'", "edited style applied to newly loaded document")

            toggle("GM fixture style", "#tab-style", False)
            assert execute("return getComputedStyle(document.querySelector('#styled')).color") == "rgb(0, 0, 255)", "disabling an edited style replaced an already-loaded document"
            command("url", {"url": f"{origin}/page-style-after-edit-disabled"})
            wait_for("return document.querySelector('#styled') && getComputedStyle(document.querySelector('#styled')).color === 'rgb(0, 0, 0)'", "edited disabled style omitted from new document")

            # Invalid enabled styles are skipped independently. Existing documents keep their
            # last applied sheet; a new document receives the valid styles and makes no request
            # for any rejected resource-bearing style.
            toggle("GM fixture style", "#tab-style", True)
            command("url", {"url": f"{origin}/page-style-before-invalid-set"})
            wait_for("return document.querySelector('#styled') && getComputedStyle(document.querySelector('#styled')).color === 'rgb(0, 0, 255)'", "last good sheet before invalid set")
            command("window", {"handle": second})
            command("url", {"url": "about:customization"})
            execute_async(INSTALL_SCRIPT, "style", data_svg_userstyle(port), "Data SVG resource policy fixture")
            execute_async(INSTALL_SCRIPT, "style", html_masquerade_userstyle(port), "HTML masquerading as PNG fixture")
            execute_async(INSTALL_SCRIPT, "style", oversized_png_userstyle(), "Oversized PNG dimensions fixture")
            execute_async(INSTALL_SCRIPT, "style", page_variable_userstyle(), "Inherited URL variable policy fixture")
            execute_async(INSTALL_SCRIPT, "style", direct_external_userstyle(port), "Direct external resource policy fixture")
            command("window", {"handle": first_handle})
            assert execute("return getComputedStyle(document.querySelector('#styled')).color") == "rgb(0, 0, 255)", "rejected style set replaced the existing document's last good sheet"
            command("url", {"url": f"{origin}/page-invalid-userstyle-set"})
            wait_for("return document.querySelector('#styled')", "document after rejected style set")
            rejected_backgrounds = execute("return ['raster-data-probe', 'nested-svg-probe', 'html-masquerade-probe', 'oversized-png-probe', 'page-var-probe', 'nested-var-probe', 'direct-css-probe', 'variable-css-probe', 'image-variable-probe'].map(id => getComputedStyle(document.getElementById(id)).backgroundImage)")
            assert rejected_backgrounds[0].startswith('url("data:image/png;base64,'), f"valid raster UserCSS was suppressed with unrelated invalid styles: {rejected_backgrounds!r}"
            assert all(value == "none" for value in rejected_backgrounds[1:8]), f"an invalid UserCSS installation was applied: {rejected_backgrounds!r}"
            assert "iVBORw0KGgoAAAANSUhEUgAAAAEAAAABCAYAAAAfFcSJAAAADUlEQVR4nGNgYGD4DwABBAEAX+XDSwAAAABJRU5ErkJggg==" in rejected_backgrounds[8], f"the repaired metadata-owned PNG variable was not preserved alongside rejected installations: {rejected_backgrounds!r}"
            assert execute("return getComputedStyle(document.querySelector('#styled')).color") == "rgb(0, 0, 255)", "valid installed UserCSS was suppressed by unrelated invalid styles"
            assert server.count("/nested-svg-hit") == 0, "data SVG caused a nested external request"
            assert server.count("/html-masquerade-hit") == 0, "HTML masquerading as PNG caused a nested external request"
            assert server.count("/oversized-png-hit") == 0, "oversized PNG style caused an external request"
            assert server.count("/page-variable-hit") == 0, "page-owned or unknown variable caused a request"
            assert server.count("/direct-css-hit") == 0, "direct external CSS URL was requested"
            assert server.count("/variable-css-hit") == 0, "rejected generated variable URL was requested"

            # A new-document snapshot is issued before commit. Switching the opener to a distinct
            # host exercises cleanup of its displaced renderer owner while preserving the
            # destination document's already-issued capability token.
            command("window", {"handle": second})
            command("url", {"url": "about:customization"})
            execute_async(INSTALL_SCRIPT, "script", commit_boundary_userscript(port), "Commit boundary capability fixture")
            command("window", {"handle": first_handle})
            command("url", {"url": f"http://localhost:{port}/page-commit-boundary"})
            wait_for("return document.documentElement.dataset.commitBoundary === 'committed'", "destination token survives document commit")
            command("url", {"url": f"http://localhost:{port}/page-commit-boundary#same-document"})
            wait_for("return document.documentElement.dataset.sameDocumentCapability === 'ok'", "same-document navigation preserves capability")
            assert retained_handle in raw("GET", "window/handles"), "opener commit unexpectedly closed a GM-opened target"
            command("window", {"handle": retained_handle})
            raw("DELETE", "window")
            for _ in range(200):
                if retained_handle not in raw("GET", "window/handles"):
                    break
                time.sleep(0.05)
            assert retained_handle not in raw("GET", "window/handles"), "retained GM target did not close independently after opener commit"
            command("window", {"handle": first_handle})
            command("url", {"url": f"{origin}/page-after-commit"})
            wait_for("return document.documentElement.dataset.gm", "resource-capable document after opener commit")
            page_blob_url = execute("return JSON.parse(document.documentElement.dataset.gm).resourceBlobURL")
            command("window", {"handle": second})
            command("url", {"url": "about:customization"})
            command("window", {"handle": first_handle})

            toggle("GM API fixture", "#tab-script", False)
            wait_for("return !document.querySelector('#gm-added') && getComputedStyle(document.querySelector('#target')).color === 'rgb(0, 0, 0)'", "script-owned nodes removed on disable")
            revoked_world_blob_test = execute_async("""
                const [url] = arguments;
                const done = arguments[arguments.length - 1];
                try {
                    localStorage.setItem("ladybird-gm-resource-url", url);
                    const image = new Image();
                    image.onload = () => done({ loaded: image.naturalWidth === 1 });
                    image.onerror = () => done({ loaded: false });
                    image.src = url;
                    document.body.append(image);
                } catch (error) {
                    done({ error: String(error) });
                }
            """, page_blob_url)
            assert revoked_world_blob_test == {"loaded": True}, f"disabling the script revoked a URL still used by its document: {revoked_world_blob_test!r}"
            command("url", {"url": f"{origin}/blob-url-lifetime"})
            wait_for("return document.documentElement.dataset.oldBlobUrl === 'revoked'", "Blob URL removed at document unload")

            # .user.js navigation opens the install review; then an update check stages the newer version.
            command("window", {"handle": second})
            command("url", {"url": f"{origin}/fixture-update.user.js"})
            try:
                wait_for("return location.href.startsWith('about:customization') && !document.querySelector('#review-panel').hidden && document.querySelector('#source-editor').value.includes('update fixture')", "install review for .user.js")
            except AssertionError as error:
                diagnostic = execute("""
                    const editor = document.querySelector('#source-editor');
                    const review = document.querySelector('#review-panel');
                    return {
                        url: location.href,
                        status: document.querySelector('#global-status')?.textContent || '',
                        reviewHidden: review?.hidden ?? null,
                        editorLength: editor?.value?.length ?? null,
                        editorPrefix: editor?.value?.slice(0, 180) ?? '',
                    };
                """)
                raise AssertionError(
                    f"{error}; .user.js install diagnostic={diagnostic!r}; "
                    f"fixture requests: source={server.count('/fixture-update.user.js')}, "
                    f"dependency={server.count('/update-lib-v1.js')}; "
                    f"responses completed: source={server.completed_count('/fixture-update.user.js')}, "
                    f"dependency={server.completed_count('/update-lib-v1.js')}"
                ) from error
            install_review_result = execute_async(WAIT_HELPER + """
            const done = arguments[arguments.length - 1];
            (async () => {
                try {
                    await waitFor(() => !document.querySelector("#confirm-save").disabled, "confirmable review");
                    const summary = document.querySelector("#review-summary").textContent;
                    document.querySelector("#confirm-save").click();
                    const select = await waitFor(() => [...document.querySelectorAll(".list-row")].find(row => row.textContent.includes("update fixture") && row.textContent.includes("1.0.0"))?.querySelector(".item-select"), "installed v1");
                    select.click();
                    await waitFor(() => !document.querySelector("#selected-actions").hidden && document.querySelector("#source-editor").value.includes("update fixture"), "selected");
                    done({ ok: true, summary });
                } catch (error) { done({ error: String(error) }); }
            })();
            """)
            assert install_review_result.get("ok") is True, install_review_result
            assert "Downloaded 3 dependencies" in install_review_result["summary"], install_review_result
            server.update_version = "1.1.0"
            server.update_dependency_path = "/update-lib-v2.js"
            cancelled_update_result = execute_async(WAIT_HELPER + """
            const done = arguments[arguments.length - 1];
            (async () => {
                try {
                    document.querySelector("#check-update").click();
                    await waitFor(() => !document.querySelector("#review-panel").hidden && document.querySelector("#global-status").textContent.includes("1.1.0"), "staged update");
                    const summary = document.querySelector("#review-summary").textContent;
                    const sourceReview = document.querySelector("#update-source-review");
                    const activeSource = document.querySelector("#update-active-source").textContent;
                    const candidateSource = document.querySelector("#update-candidate-source").textContent;
                    if (sourceReview.hidden || !activeSource.includes("@version 1.0.0") || !candidateSource.includes("@version 1.1.0")
                        || !candidateSource.includes('document.appendChild(document.createComment("candidate-source-v2"));')
                        || !candidateSource.includes("document.appendChild(document.createComment(`update-dependency-${updateDependencyVersion}`));"))
                        throw new Error("saved and candidate sources were not available as inert review text");
                    if ([...document.childNodes].some(node => node.nodeType === Node.COMMENT_NODE && node.data === "candidate-source-v2"))
                        throw new Error("reviewing candidate source executed it in the manager page");
                    if ([...document.querySelectorAll(".list-row")].some(row => row.textContent.includes("update fixture") && row.textContent.includes("1.1.0")))
                        throw new Error("candidate became active before confirmation");
                    if (document.querySelector("#source-editor").value.includes("@version 1.1.0"))
                        throw new Error("candidate source replaced the active source editor before confirmation");
                    if (!document.querySelector("#source-editor").value.includes("@version 1.0.0"))
                        throw new Error("active saved source comparison was confused with editor text");
                    document.querySelector("#cancel-review").click();
                    await waitFor(() => document.querySelector("#review-panel").hidden, "valid candidate cancellation");
                    const stillActive = [...document.querySelectorAll(".list-row")].some(row => row.textContent.includes("update fixture") && row.textContent.includes("1.0.0"));
                    if (!stillActive)
                        throw new Error("cancelling a valid update changed the active version");
                    done({ ok: true, summary });
                } catch (error) { done({ error: String(error) }); }
            })();
            """)
            assert cancelled_update_result.get("ok") is True, cancelled_update_result
            assert "Downloaded 1 dependency" in cancelled_update_result["summary"], cancelled_update_result
            assert "Reused 2 cached dependencies without refreshing them" in cancelled_update_result["summary"], cancelled_update_result
            update_result = execute_async(WAIT_HELPER + """
            const done = arguments[arguments.length - 1];
            (async () => {
                try {
                    document.querySelector("#check-update").click();
                    await waitFor(() => !document.querySelector("#review-panel").hidden && document.querySelector("#global-status").textContent.includes("1.1.0"), "restaged update after cancellation");
                    const summary = document.querySelector("#review-summary").textContent;
                    document.querySelector("#confirm-save").click();
                    await waitFor(() => [...document.querySelectorAll(".list-row")].find(row => row.textContent.includes("update fixture") && row.textContent.includes("1.1.0")), "updated version listed");
                    done({ ok: true, summary });
                } catch (error) { done({ error: String(error) }); }
            })();
            """)
            assert update_result.get("ok") is True, update_result
            assert "Downloaded" not in update_result["summary"], update_result
            assert "Reused 3 cached dependencies without refreshing them" in update_result["summary"], update_result
            assert server.count("/update-lib-v1.js") == 1, "initial install dependency was not fetched"
            assert server.count("/update-lib-v2.js") == 1, "new @require was not fetched before the update review was exposed"
            assert server.count("/update-lib-stable.js") == 2, "duplicate cached @require declarations were unexpectedly refetched during update"
            command("window", {"handle": second})
            command("url", {"url": f"{origin}/never"})
            wait_for("return [...document.childNodes].some(node => node.nodeType === Node.COMMENT_NODE && node.data === 'candidate-source-v2')", "promoted candidate source execution")
            wait_for("return [...document.childNodes].some(node => node.nodeType === Node.COMMENT_NODE && node.data === 'update-dependency-v2')", "promoted update dependency execution")

            # A failed dependency fetch makes only the candidate invalid; v1.1.0 remains active.
            command("url", {"url": "about:customization"})
            server.update_version = "1.2.0"
            server.update_dependency_path = "/missing-update-lib.js"
            failed_update_result = execute_async(WAIT_HELPER + """
            const done = arguments[arguments.length - 1];
            (async () => {
                try {
                    const installedRow = await waitFor(() => [...document.querySelectorAll(".list-row")].find(row => row.textContent.includes("update fixture") && row.textContent.includes("1.1.0")), "installed update row after returning to customization");
                    installedRow.querySelector(".item-select").click();
                    await waitFor(() => !document.querySelector("#selected-actions").hidden
                        && document.querySelector("#source-editor").value.includes("@version 1.1.0"), "selected active update before checking dependencies");
                    let failedReviewKey = null;
                    let failedDependencyCounts = null;
                    const captureReview = event => {
                        if (event.detail.name === "customizationUpdateChecked") {
                            failedReviewKey = event.detail.data?.staged?.reviewKey ?? failedReviewKey;
                            failedDependencyCounts = {
                                downloaded: event.detail.data?.staged?.dependenciesFetched,
                                reused: event.detail.data?.staged?.dependenciesReused,
                            };
                        }
                    };
                    document.addEventListener("WebUIMessage", captureReview);
                    document.querySelector("#check-update").click();
                    await waitFor(() => !document.querySelector("#review-panel").hidden
                        && document.querySelector("#global-status").textContent.includes("Update dependencies could not be downloaded"), "invalid update dependency review");
                    if (!document.querySelector("#confirm-save").disabled)
                        throw new Error("update with missing dependency remained promotable");
                    document.removeEventListener("WebUIMessage", captureReview);
                    if (!failedReviewKey)
                        throw new Error("failed update review did not expose a correlation key to the fixture");
                    if (failedDependencyCounts?.downloaded !== undefined || failedDependencyCounts?.reused !== undefined)
                        throw new Error("failed dependency batch reported successful reuse/download counts for an incomplete review");
                    const promotion = await new Promise((resolve, reject) => {
                        const timeout = setTimeout(() => {
                            document.removeEventListener("WebUIMessage", onResult);
                            reject(new Error("backend did not answer the direct failed-review promotion attempt"));
                        }, 5000);
                        const onResult = event => {
                            if (event.detail.name !== "customizationMutationResult" || event.detail.data?.requestId !== "failed-update-direct-promote")
                                return;
                            clearTimeout(timeout);
                            document.removeEventListener("WebUIMessage", onResult);
                            resolve(event.detail.data);
                        };
                        document.addEventListener("WebUIMessage", onResult);
                        ladybird.sendMessage("promoteCustomization", {
                            requestId: "failed-update-direct-promote",
                            reviewKey: failedReviewKey,
                            acknowledgeAddedGrants: [],
                            overwriteLocalEdits: false,
                        });
                    });
                    if (promotion.success)
                        throw new Error("backend promoted the failed dependency candidate when called directly");
                    const activeV11 = [...document.querySelectorAll(".list-row")].some(row => row.textContent.includes("update fixture") && row.textContent.includes("1.1.0"));
                    if (!activeV11)
                        throw new Error("failed update replaced the active version");
                    document.querySelector("#cancel-review").click();
                    await waitFor(() => document.querySelector("#review-panel").hidden, "failed update review cancellation");
                    done({ok: true});
                } catch (error) { done({error: String(error)}); }
            })();
            """)
            assert failed_update_result.get("ok") is True, failed_update_result
            assert server.count("/missing-update-lib.js") == 1, "candidate dependency failure was not exercised"
            assert server.count("/update-lib-stable.js") == 2, "failed update refetched duplicate cached dependencies"
            command("window", {"handle": second})
            command("url", {"url": f"{origin}/never"})
            wait_for("return [...document.childNodes].some(node => node.nodeType === Node.COMMENT_NODE && node.data === 'update-dependency-v2')", "active v1.1 dependency after failed update")

            # If an update-source response is in flight, promoting another staged revision
            # must make that response stale instead of staging it over the newer active version.
            command("url", {"url": "about:customization"})
            server.update_version = "1.3.0"
            server.update_dependency_path = "/update-lib-v3.js"
            server.hold_update_source = True
            server.update_source_requested.clear()
            server.release_update_source.clear()
            start_update_result = execute_async(WAIT_HELPER + """
            const done = arguments[arguments.length - 1];
            (async () => {
                try {
                    const installedRow = await waitFor(() => [...document.querySelectorAll(".list-row")].find(row => row.textContent.includes("update fixture") && row.textContent.includes("1.1.0")), "active update row before stale-response race");
                    installedRow.querySelector(".item-select").click();
                    await waitFor(() => !document.querySelector("#selected-actions").hidden
                        && document.querySelector("#source-editor").value.includes("@version 1.1.0"), "selected active update before stale-response race");
                    window.__staleUpdateRequestId = null;
                    window.__staleUpdateOutcome = null;
                    const bridge = window.ladybird;
                    const originalSendMessage = bridge.sendMessage;
                    const watchedSendMessage = function(name, data) {
                        if (name === "checkCustomizationUpdate")
                            window.__staleUpdateRequestId = data.requestId;
                        return originalSendMessage.call(bridge, name, data);
                    };
                    bridge.sendMessage = watchedSendMessage;
                    if (bridge.sendMessage !== watchedSendMessage)
                        throw new Error("could not observe the correlated update request");
                    document.addEventListener("WebUIMessage", event => {
                        if (event.detail?.name === "customizationUpdateChecked"
                            && event.detail.data?.requestId === window.__staleUpdateRequestId)
                            window.__staleUpdateOutcome = event.detail.data;
                    }, true);
                    document.querySelector("#check-update").click();
                    await waitFor(() => window.__staleUpdateRequestId !== null, "correlated update request id");
                    bridge.sendMessage = originalSendMessage;
                    done({ok: true});
                } catch (error) { done({error: String(error)}); }
            })();
            """)
            assert start_update_result.get("ok") is True, start_update_result
            assert server.update_source_requested.wait(10), "update source request was not held for the race test"
            completed_before_release = server.completed_count("/fixture-update.user.js")
            concurrent_stage_result = execute_async(WAIT_HELPER + """
            const done = arguments[arguments.length - 1];
            (async () => {
                try {
                    const editor = document.querySelector("#source-editor");
                    if (!editor.value.includes("@version 1.1.0"))
                        throw new Error("expected active v1.1 source before concurrent stage");
                    const bridge = window.ladybird;
                    const originalSendMessage = bridge.sendMessage;
                    const request = (name, data, responseName) => new Promise((resolve, reject) => {
                        const timeout = setTimeout(() => {
                            document.removeEventListener("WebUIMessage", onMessage);
                            reject(new Error(`timed out waiting for ${responseName}`));
                        }, 5000);
                        const onMessage = event => {
                            if (event.detail?.name !== responseName || event.detail.data?.requestId !== data.requestId)
                                return;
                            clearTimeout(timeout);
                            document.removeEventListener("WebUIMessage", onMessage);
                            resolve(event.detail.data);
                        };
                        document.addEventListener("WebUIMessage", onMessage);
                        bridge.sendMessage(name, data);
                    });
                    const beforeList = await request("listCustomizations", {
                        requestId: "stale-race-before",
                        offset: 0,
                        limit: 100,
                        query: "",
                        kind: "script",
                    }, "customizationsListed");
                    const activeBefore = beforeList.items.find(item => item.name === "update fixture" && item.version === "1.1.0");
                    if (!activeBefore)
                        throw new Error("backend list did not expose active v1.1 before the local concurrent promotion");
                    editor.value = editor.value.replace("@version 1.1.0", "@version 1.25.0");
                    document.querySelector("#stage-source").click();
                    await waitFor(() => !document.querySelector("#confirm-save").disabled
                        && document.querySelector("#preview-summary").textContent.includes("1.25.0"), "concurrent local candidate");
                    let promoteRequestId = null;
                    let promoteOutcome = null;
                    const capturePromotion = event => {
                        if (event.detail?.name === "customizationMutationResult"
                            && event.detail.data?.requestId === promoteRequestId)
                            promoteOutcome = event.detail.data;
                    };
                    document.addEventListener("WebUIMessage", capturePromotion, true);
                    const watchedSendMessage = function(name, data) {
                        if (name === "promoteCustomization")
                            promoteRequestId = data.requestId;
                        return originalSendMessage.call(bridge, name, data);
                    };
                    bridge.sendMessage = watchedSendMessage;
                    document.querySelector("#confirm-save").click();
                    await waitFor(() => promoteRequestId !== null, "local promotion request ID");
                    bridge.sendMessage = originalSendMessage;
                    await waitFor(() => promoteOutcome !== null, "correlated local promotion response");
                    document.removeEventListener("WebUIMessage", capturePromotion, true);
                    if (!promoteOutcome.success)
                        throw new Error("local concurrent promotion was not acknowledged");
                    const afterList = await request("listCustomizations", {
                        requestId: "stale-race-after",
                        offset: 0,
                        limit: 100,
                        query: "",
                        kind: "script",
                    }, "customizationsListed");
                    const activeAfter = afterList.items.find(item => item.id === activeBefore.id);
                    if (!activeAfter || activeAfter.version !== "1.25.0"
                        || activeAfter.activeRevision <= activeBefore.activeRevision
                        || BigInt(activeAfter.mutationGeneration) <= BigInt(activeBefore.mutationGeneration))
                        throw new Error("Store snapshot did not confirm the newer local active version/revision before releasing the stale update response");
                    done({ok: true, activeBefore, activeAfter});
                } catch (error) { done({error: String(error)}); }
            })();
            """)
            assert concurrent_stage_result.get("ok") is True, concurrent_stage_result
            assert server.completed_count("/fixture-update.user.js") == completed_before_release, "held update source response completed before the local promotion barrier"
            execute("document.querySelector('#global-status').textContent = 'Newer local revision remains selected'; true")
            server.release_update_source.set()
            server.hold_update_source = False
            deadline = time.time() + 10
            while server.completed_count("/fixture-update.user.js") == completed_before_release and time.time() < deadline:
                time.sleep(0.01)
            assert server.completed_count("/fixture-update.user.js") == completed_before_release + 1, "held update response did not complete after release"
            wait_for("return !!window.__staleUpdateOutcome", "correlated stale update response")
            stale_update_outcome = execute("return window.__staleUpdateOutcome")
            assert stale_update_outcome.get("success") is False, { "outcome": stale_update_outcome, "confirmed_local_snapshot": concurrent_stage_result }
            assert stale_update_outcome.get("message", "").lower().find("active customization changed while its update was being checked") >= 0, { "outcome": stale_update_outcome, "confirmed_local_snapshot": concurrent_stage_result }
            assert execute("return document.querySelector('#global-status').textContent") == "Newer local revision remains selected", "stale update response overwrote newer UI status"
            assert execute("return [...document.querySelectorAll('.list-row')].some(row => row.textContent.includes('update fixture') && row.textContent.includes('1.25.0'))"), "stale remote update replaced the newer local revision"

            # The GM target was closed earlier in page A. Navigating its opener after the
            # target's close notification must revoke the opener token without dereferencing
            # a WebContentPage whose renderer client has already been detached.
            command("window", {"handle": first_handle})
            command("url", {"url": f"{origin}/after-open-tab-close"})
            wait_for("return location.pathname === '/after-open-tab-close' && document.body", "opener navigation after GM target close")
            assert execute("return document.documentElement.dataset.gm") is None, "nonmatching opener navigation unexpectedly ran the userscript"
        finally:
            server.release_update_source.set()
            try:
                helpers["request"](webdriver_port, "DELETE", f"/session/{session}", {})
            except Exception:
                pass
            process.terminate()
            try:
                process.wait(timeout=10)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
            server.shutdown()
            server.server_close()
            server_thread.join(timeout=5)


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("webdriver_binary")
    args = parser.parse_args()
    run_test(args.webdriver_binary)


if __name__ == "__main__":
    main()
