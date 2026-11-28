#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

"""Exercise set/empty/delete navigator scalar actions through real policy transfer."""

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

PAGE = """<!doctype html><meta charset=utf-8><title>Navigator action fixture</title><body><script>
window.probeNavigator = n => {
    const names = ['appVersion', 'platform', 'vendor', 'product', 'oscpu', 'productSub', 'buildID', 'userAgent', 'u04CustomNumber', 'u04CustomObject', 'u04Empty', 'onLine', 'constructor'];
    const result = {};
    for (const name of names) {
        let owner = n;
        let descriptor = null;
        let descriptorOwner = null;
        while (owner && !descriptor) {
            descriptor = Object.getOwnPropertyDescriptor(owner, name) || null;
            if (descriptor) descriptorOwner = owner;
            owner = Object.getPrototypeOf(owner);
        }
        const directPrototypeDescriptor = Object.getOwnPropertyDescriptor(Object.getPrototypeOf(n), name);
        const value = name === 'constructor' && !directPrototypeDescriptor ? null : n[name];
        result[name] = { present: name in n, descriptor: !!descriptor, prototypeOwner: !!descriptor && descriptorOwner === Object.getPrototypeOf(n), directPrototypeDescriptor: !!directPrototypeDescriptor, value: typeof value === 'function' ? '[function]' : value };
    }
    return result;
};
const initialPageNavigator = window.probeNavigator(navigator);
const frameReplies = new Map();
const frameReferences = new Map();
addEventListener('message', event => {
    const kind = event.data?.kind;
    const pending = frameReplies.get(kind);
    const frame = frameReferences.get(kind);
    if (!pending || !frame || event.source !== frame.element.contentWindow || event.origin !== frame.origin) return;
    frameReplies.delete(kind);
    pending(event.data.snapshot);
});
window.customNavigatorSetIsRejected = () => {
    try {
        (function() { 'use strict'; navigator.u04CustomNumber = 99; })();
        return false;
    } catch (error) {
        return error instanceof TypeError;
    }
};
window.collectNavigatorActions = async () => {
    const run = new URL(location.href).searchParams.get('run');
    const framePromises = ['same', 'cross'].map(kind => new Promise(resolve => {
        const element = document.createElement('iframe');
        const host = kind === 'cross' ? 'localhost' : location.hostname;
        const origin = `http://${host}:PORT`;
        frameReferences.set(kind, {element, origin});
        frameReplies.set(kind, resolve);
        element.src = `${origin}/frame?kind=${kind}&run=${encodeURIComponent(run)}`;
        document.body.append(element);
    }));
    const dedicated = await new Promise((resolve, reject) => {
        const worker = new Worker(`/worker.js?run=${encodeURIComponent(run)}`);
        worker.onmessage = event => { worker.terminate(); resolve(event.data); };
        worker.onerror = () => reject(new Error('worker failed'));
        worker.postMessage('probe');
    });
    const [same, cross] = await Promise.all(framePromises);
    return {
        page: initialPageNavigator,
        currentPage: probeNavigator(navigator),
        same,
        cross,
        worker: dedicated,
        jsNavigatorUserAgent: navigator.userAgent,
        strictCustomAssignmentRejected: customNavigatorSetIsRejected(),
    };
};
</script></body>"""

FRAME = """<!doctype html><meta charset=utf-8><title>Frame</title>
<script>
const names = ['appVersion', 'platform', 'vendor', 'product', 'oscpu', 'productSub', 'buildID', 'userAgent', 'u04CustomNumber', 'u04CustomObject', 'u04Empty', 'onLine', 'constructor'];
const result = {};
for (const name of names) {
    let owner = navigator;
    let descriptor = null;
    let descriptorOwner = null;
    while (owner && !descriptor) {
        descriptor = Object.getOwnPropertyDescriptor(owner, name) || null;
        if (descriptor) descriptorOwner = owner;
        owner = Object.getPrototypeOf(owner);
    }
    const directPrototypeDescriptor = Object.getOwnPropertyDescriptor(Object.getPrototypeOf(navigator), name);
    const value = name === 'constructor' && !directPrototypeDescriptor ? null : navigator[name];
    result[name] = {present: name in navigator, descriptor: !!descriptor, prototypeOwner: !!descriptor && descriptorOwner === Object.getPrototypeOf(navigator), directPrototypeDescriptor: !!directPrototypeDescriptor, value: typeof value === 'function' ? '[function]' : value};
}
parent.postMessage({kind: new URL(location.href).searchParams.get('kind'), snapshot: result}, 'http://127.0.0.1:PORT');
</script>"""

WORKER = """const names = ['appVersion', 'platform', 'product', 'userAgent', 'u04CustomNumber', 'u04CustomObject', 'u04Empty', 'onLine', 'constructor'];
const initial = {};
for (const name of names) {
    let owner = navigator;
    let descriptor = null;
    let descriptorOwner = null;
    while (owner && !descriptor) {
        descriptor = Object.getOwnPropertyDescriptor(owner, name) || null;
        if (descriptor) descriptorOwner = owner;
        owner = Object.getPrototypeOf(owner);
    }
    const directPrototypeDescriptor = Object.getOwnPropertyDescriptor(Object.getPrototypeOf(navigator), name);
    const value = name === 'constructor' && !directPrototypeDescriptor ? null : navigator[name];
    initial[name] = {present: name in navigator, descriptor: !!descriptor, prototypeOwner: !!descriptor && descriptorOwner === Object.getPrototypeOf(navigator), directPrototypeDescriptor: !!directPrototypeDescriptor, value: typeof value === 'function' ? '[function]' : value};
}
onmessage = () => postMessage(initial);"""


def run_test(webdriver_binary):
    requests = []
    request_lock = threading.Lock()

    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def send(self, body, content_type):
            body = body.encode()
            self.send_response(200)
            self.send_header("Content-Type", content_type)
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)

        def do_GET(self):
            with request_lock:
                requests.append({"host": self.headers.get("Host", "").split(":")[0], "path": self.path, "ua": self.headers.get("User-Agent")})
            path = urlsplit(self.path).path
            if path in ("/set", "/delete", "/pool", "/protected", "/Protected"):
                page = PAGE.replace("PORT", str(server.server_port))
                if path == "/delete":
                    page = page.replace("/set-frame", "/delete-frame")
                self.send(page, "text/html; charset=utf-8")
            elif path == "/frame":
                self.send(FRAME.replace("PORT", str(server.server_port)), "text/html; charset=utf-8")
            elif path == "/worker.js":
                self.send(WORKER, "text/javascript; charset=utf-8")
            else:
                self.send("<!doctype html><title>ok</title>", "text/html; charset=utf-8")

        def log_message(self, *_):
            pass

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    port = server.server_port

    with tempfile.TemporaryDirectory(prefix="ladybird-identity-actions-") as directory:
        (Path(directory) / "config").mkdir()
        process, webdriver_port = helpers["launch_webdriver"](webdriver_binary, "--headless", "--profile-path", directory)
        session = None
        try:
            session = helpers["create_session"](webdriver_port)

            def command(path, body=None, method="POST"):
                status, payload, raw = helpers["request"](webdriver_port, method, f"/session/{session}/{path}", body)
                assert status == 200, f"WebDriver {path} returned {status}: {raw}"
                return payload["value"]

            command("timeouts", {"script": 30000})
            manager = command("window", method="GET")

            def switch(handle):
                command("window", {"handle": handle})

            def identity_message(send_name, send_data, expected, accept="true"):
                switch(manager)
                command("url", {"url": "about:identity"})
                return command("execute/async", {
                    "script": """
                        const [sendName, sendData, expected, accept, done] = arguments;
                        const accepts = new Function('data', `return (${accept});`);
                        const receive = event => {
                            const {name, data} = event.detail;
                            if (name === 'identityError') {
                                document.removeEventListener('WebUIMessage', receive);
                                done({error: data});
                                return;
                            }
                            if (name !== expected || !accepts(data)) return;
                            document.removeEventListener('WebUIMessage', receive);
                            done(data);
                        };
                        document.addEventListener('WebUIMessage', receive);
                        const send = () => ladybird.sendMessage(sendName, sendData);
                        if (window.ladybird) send();
                        else document.addEventListener('WebUILoaded', send, {once: true});
                    """,
                    "args": [send_name, send_data, expected, accept],
                })

            def click_identity_button(button_id, expected, accept="true"):
                switch(manager)
                return command("execute/async", {
                    "script": """
                        const [buttonId, expected, accept, done] = arguments;
                        const accepts = new Function('data', `return (${accept});`);
                        const receive = event => {
                            const {name, data} = event.detail;
                            if (name === 'identityError') {
                                document.removeEventListener('WebUIMessage', receive);
                                done({error: data});
                                return;
                            }
                            if (name !== expected || !accepts(data)) return;
                            document.removeEventListener('WebUIMessage', receive);
                            done(data);
                        };
                        document.addEventListener('WebUIMessage', receive);
                        window.confirm = () => true;
                        document.getElementById(buttonId).click();
                    """,
                    "args": [button_id, expected, accept],
                })

            state = identity_message("loadIdentity", {}, "identityState")
            assert "error" not in state, state
            config = state["configuration"]
            rev = state["revision"]
            profiles = config["profiles"]
            assert profiles, "identity configuration has no seed profiles"
            base = profiles[0]

            set_profile = json.loads(json.dumps(base))
            set_profile.update(id="u04-actions-set", label="U04 actions set", mode="replace", userAgent="Wire-UA-Set", compatibilityMode="chrome")
            set_profile["navigator"] = {
                "appVersion": "", "platform": "Set platform", "vendor": "Set vendor", "product": "Set product",
                "productSub": "Set productSub", "oscpu": "Set oscpu", "buildID": "Set buildID", "userAgent": "JS-only-UA-Set",
                "customProperties": {
                    "u04CustomNumber": {"action": "set", "value": 7},
                    "u04CustomObject": {"action": "set", "value": {"nested": [True, 2], "__proto__": {"safe": True}}},
                    "u04Empty": {"action": "empty"},
                    "constructor": {"action": "set", "value": "U04 custom Navigator constructor"},
                    "onLine": {"action": "delete"},
                },
            }
            delete_profile = json.loads(json.dumps(base))
            delete_profile.update(id="u04-actions-delete", label="U04 actions delete", mode="replace", userAgent="Wire-UA-Delete", compatibilityMode="gecko")
            delete_profile["navigator"] = {key: None for key in ("appVersion", "platform", "vendor", "product", "productSub", "buildID", "oscpu", "userAgent")}
            delete_profile["navigator"]["customProperties"] = {"constructor": {"action": "delete"}}
            profiles.extend([set_profile, delete_profile])
            config["siteRules"] = [
                {"id": "u04-actions-set", "order": 0, "enabled": True, "hostPattern": "127.0.0.1", "pathGlob": "/set*", "action": "profile", "profileId": set_profile["id"]},
                {"id": "u04-actions-delete", "order": 1, "enabled": True, "hostPattern": "127.0.0.1", "pathGlob": "/delete*", "action": "profile", "profileId": delete_profile["id"]},
            ]
            saved = identity_message("saveIdentityConfiguration", {"configuration": config, "expectedRevision": rev}, "identityState", "data.configuration.siteRules.some(rule => rule.id === 'u04-actions-delete')")
            assert "error" not in saved, saved
            expected_custom_properties = set_profile["navigator"]["customProperties"]
            # The native save response is observed by this external WebDriver script, not by identity.js's pendingRequest.
            # Reload so the page-owned bootstrap loadIdentity request renders the committed configuration.
            command("refresh", {})
            editor = command("execute/async", {
                "script": """
                    const done = arguments[0];
                    const findRow = () => [...document.querySelectorAll('#profiles tr')]
                        .find(row => row.cells[1]?.textContent === 'U04 actions set');
                    let timeout;
                    const observer = new MutationObserver(() => {
                        const row = findRow();
                        if (!row) return;
                        observer.disconnect();
                        clearTimeout(timeout);
                        row.querySelector('button')?.click();
                        done(JSON.parse(document.getElementById('profile-custom-properties').value));
                    });
                    timeout = setTimeout(() => {
                        observer.disconnect();
                        done({error: 'profile row not rendered'});
                    }, 5000);
                    observer.observe(document.getElementById('profiles'), {childList: true, subtree: true});
                    const row = findRow();
                    if (row) {
                        observer.disconnect();
                        clearTimeout(timeout);
                        row.querySelector('button')?.click();
                        done(JSON.parse(document.getElementById('profile-custom-properties').value));
                    }
                """,
                "args": [],
            })
            assert editor == expected_custom_properties, editor
            command("execute/sync", {"script": "document.getElementById('profile-label').value='U04 actions set edited';return true", "args": []})
            edited = click_identity_button("profile-save", "identityState", "data.configuration.profiles.some(profile => profile.id === 'u04-actions-set' && profile.label === 'U04 actions set edited')")
            assert "error" not in edited, edited
            edited_profile = next(profile for profile in edited["configuration"]["profiles"] if profile["id"] == "u04-actions-set")
            assert edited_profile["navigator"]["customProperties"] == expected_custom_properties, edited_profile
            saved = edited
            first = command("window/new", {"type": "tab"})["handle"]

            def visit(handle, path):
                run_id = uuid.uuid4().hex[:12]
                switch(handle)
                with request_lock:
                    request_start = len(requests)
                command("url", {"url": f"http://127.0.0.1:{port}{path}?run={run_id}"})
                result = command("execute/async", {
                    "script": "const done=arguments[0]; window.collectNavigatorActions().then(done, error=>done({error:String(error)}));",
                    "args": [],
                })
                assert "error" not in result, result
                with request_lock:
                    result["requests"] = list(requests[request_start:])
                return result

            def assert_property(nav, name, present, value=None):
                entry = nav[name]
                assert entry["present"] is present, (name, entry)
                assert entry["descriptor"] is present, (name, entry)
                if present:
                    assert entry["value"] == value, (name, entry, value)

            set_result = visit(first, "/set")
            expected_set = {"appVersion": "", "platform": "Set platform", "vendor": "Set vendor", "product": "Set product", "productSub": "Set productSub", "oscpu": "Set oscpu", "userAgent": "JS-only-UA-Set", "buildID": "Set buildID"}
            for context in ("page", "same", "cross"):
                for key, value in expected_set.items():
                    assert_property(set_result[context], key, True, value)
            assert set_result["page"] == set_result["currentPage"], "root navigator changed before the first collection"
            assert set_result["strictCustomAssignmentRejected"], set_result
            assert_property(set_result["page"], "u04CustomNumber", True, 7)
            for context in ("page", "same", "cross", "worker"):
                nav = set_result[context]
                assert_property(nav, "u04CustomNumber", True, 7)
                assert_property(nav, "u04CustomObject", True, {"nested": [True, 2], "__proto__": {"safe": True}})
                assert_property(nav, "u04Empty", True, "")
                assert_property(nav, "constructor", True, "U04 custom Navigator constructor")
                assert nav["constructor"]["directPrototypeDescriptor"] and nav["constructor"]["prototypeOwner"], (context, nav["constructor"])
                assert_property(nav, "onLine", False)
                for name in ("u04CustomNumber", "u04CustomObject", "u04Empty"):
                    assert nav[name]["prototypeOwner"], (context, name, nav[name])
            for key, value in {"appVersion": "", "platform": "Set platform", "product": "Set product", "userAgent": "JS-only-UA-Set"}.items():
                assert_property(set_result["worker"], key, True, value)
            assert set_result["jsNavigatorUserAgent"] == "JS-only-UA-Set", set_result["jsNavigatorUserAgent"]
            set_requests = [r for r in set_result["requests"] if urlsplit(r["path"]).path.startswith(("/set", "/frame", "/worker.js"))]
            assert set_requests and all(r["ua"] == "Wire-UA-Set" for r in set_requests), set_requests
            assert any(urlsplit(r["path"]).path == "/frame" and r["host"] == "localhost" for r in set_requests), set_requests

            second = command("window/new", {"type": "tab"})["handle"]
            delete_result = visit(second, "/delete")
            for context in ("page", "same", "cross"):
                for key in expected_set:
                    assert_property(delete_result[context], key, False)
            assert delete_result["page"] == delete_result["currentPage"], "deleted root properties changed before collection"
            for key in ("appVersion", "platform", "product", "userAgent"):
                assert_property(delete_result["worker"], key, False)
            for context in ("page", "same", "cross", "worker"):
                constructor = delete_result[context]["constructor"]
                assert not constructor["directPrototypeDescriptor"] and not constructor["prototypeOwner"], (context, constructor)
            assert delete_result["page"]["userAgent"]["present"] is False, delete_result["page"]
            delete_requests = [r for r in delete_result["requests"] if urlsplit(r["path"]).path.startswith(("/delete", "/frame", "/worker.js"))]
            assert delete_requests and all(r["ua"] == "Wire-UA-Delete" for r in delete_requests), delete_requests
            assert any(urlsplit(r["path"]).path == "/frame" and r["host"] == "localhost" for r in delete_requests), delete_requests
            switch(first)
            still_set = command("execute/sync", {"script": "return window.probeNavigator(navigator)", "args": []})
            assert still_set["userAgent"]["value"] == "JS-only-UA-Set", still_set

            # Policy edits do not mutate an already committed document identity. A new document receives the new row.
            changed = json.loads(json.dumps(saved["configuration"]))
            changed_set = next(profile for profile in changed["profiles"] if profile["id"] == set_profile["id"])
            changed_set["navigator"]["platform"] = "Updated platform"
            changed_set["navigator"]["userAgent"] = "JS-only-UA-Updated"
            saved_again = identity_message("saveIdentityConfiguration", {"configuration": changed, "expectedRevision": saved["revision"]}, "identityState", "data.configuration.profiles.some(profile => profile.id === 'u04-actions-set' && profile.navigator.platform === 'Updated platform')")
            assert "error" not in saved_again, saved_again
            switch(first)
            current = command("execute/sync", {"script": "return window.probeNavigator(navigator)", "args": []})
            assert current["platform"]["value"] == "Set platform", current
            updated = visit(first, "/set")
            assert updated["page"]["platform"]["value"] == "Updated platform", updated["page"]
            assert updated["page"]["userAgent"]["value"] == "JS-only-UA-Updated", updated["page"]
            switch(second)
            still_deleted = command("execute/sync", {"script": "return window.probeNavigator(navigator)", "args": []})
            assert still_deleted["userAgent"]["present"] is False, still_deleted

            # Exercise persisted selector modes, grouped pool choice, rotation,
            # protected URL precedence, and the separate reset actions through the real identity WebUI.
            state = identity_message("loadIdentity", {}, "identityState")
            config = state["configuration"]
            profile_a = json.loads(json.dumps(config["profiles"][0]))
            profile_a.update(id="u04-selection-a", label="Selection A", group="U04", mode="replace", userAgent="Wire-UA-Selection-A", compatibilityMode="chrome")
            profile_a["navigator"] = {"userAgent": "JS-UA-Selection-A"}
            profile_b = json.loads(json.dumps(config["profiles"][0]))
            profile_b.update(id="u04-selection-b", label="Selection B", group="U04", mode="replace", userAgent="Wire-UA-Selection-B", compatibilityMode="chrome")
            profile_b["navigator"] = {"userAgent": "JS-UA-Selection-B"}
            config["profiles"].extend([profile_a, profile_b])
            config["selectorMode"] = "custom"
            config["defaultProfileId"] = profile_a["id"]
            config["blacklistHosts"] = []
            config["whitelistHosts"] = []
            config["customPools"] = [
                {"id": "local-group", "hosts": ["127.0.0.1", "localhost"], "profileIds": [profile_a["id"], profile_b["id"]]},
                {"id": "wildcard-group", "hosts": ["*"], "profileIds": [profile_b["id"], profile_a["id"]]},
            ]
            config["customFallbackProfileIds"] = [profile_b["id"]]
            config["protectedUrlKeywords"] = [f"127.0.0.1:{port}/protected"]
            selected = identity_message("saveIdentityConfiguration", {"configuration": config, "expectedRevision": state["revision"]}, "identityState", "data.configuration.selectorMode === 'custom' && data.configuration.customPools.length === 2")
            assert "error" not in selected, selected

            pooled = visit(first, "/pool")
            pool_ua = pooled["page"]["userAgent"]["value"]
            assert pool_ua in ("JS-UA-Selection-A", "JS-UA-Selection-B"), pooled["page"]
            expected_wire = "Wire-UA-Selection-A" if pool_ua == "JS-UA-Selection-A" else "Wire-UA-Selection-B"
            root_requests = [request for request in pooled["requests"] if urlsplit(request["path"]).path == "/pool"]
            assert len(root_requests) == 1 and root_requests[0]["ua"] == expected_wire, root_requests
            pooled_context_requests = [request for request in pooled["requests"] if urlsplit(request["path"]).path in ("/frame", "/worker.js")]
            assert pooled_context_requests and all(request["ua"] in ("Wire-UA-Selection-A", "Wire-UA-Selection-B") for request in pooled_context_requests), pooled_context_requests

            # A successful policy edit may choose a new valid pool member; that choice is stable within the revision.
            stable_config = selected["configuration"]
            stable_config["protectedUrlKeywords"].append("unrelated.invalid/path")
            stable = identity_message("saveIdentityConfiguration", {"configuration": stable_config, "expectedRevision": selected["revision"]}, "identityState")
            assert "error" not in stable, stable
            switch(first)
            original_document_ua = command("execute/sync", {"script": "return navigator.userAgent", "args": []})
            assert original_document_ua == pool_ua, "policy edit changed an already-loaded document"
            pooled_again = visit(first, "/pool")
            pool_ua_after_edit = pooled_again["page"]["userAgent"]["value"]
            assert pool_ua_after_edit in ("JS-UA-Selection-A", "JS-UA-Selection-B"), pooled_again["page"]
            pooled_again_same_revision = visit(first, "/pool")
            assert pooled_again_same_revision["page"]["userAgent"]["value"] == pool_ua_after_edit, pooled_again_same_revision["page"]

            document_ua_before_rotation = command("execute/sync", {"script": "return navigator.userAgent", "args": []})
            assert document_ua_before_rotation == pool_ua_after_edit, document_ua_before_rotation
            rotated = identity_message("rotateIdentityPools", {}, "identityPoolChoices")
            assert any(choice["poolId"] == "local-group" for choice in rotated["choices"]), rotated
            switch(first)
            assert command("execute/sync", {"script": "return navigator.userAgent", "args": []}) == document_ua_before_rotation, "rotation changed an already-loaded document"
            pooled_after_rotation = visit(first, "/pool")
            assert pooled_after_rotation["page"]["userAgent"]["value"] != pool_ua_after_edit, pooled_after_rotation["page"]

            # Blacklist and whitelist select the default/native fallback for future top-level documents.
            current = identity_message("loadIdentity", {}, "identityState")
            blacklist_config = current["configuration"]
            blacklist_config["selectorMode"] = "blacklist"
            blacklist_config["defaultProfileId"] = profile_a["id"]
            blacklist_config["blacklistHosts"] = ["127.0.0.1"]
            blacklisted = identity_message("saveIdentityConfiguration", {"configuration": blacklist_config, "expectedRevision": current["revision"]}, "identityState")
            assert "error" not in blacklisted, blacklisted
            native_result = visit(first, "/pool")
            native_root = next(request for request in native_result["requests"] if urlsplit(request["path"]).path == "/pool")
            assert native_root["ua"] not in ("Wire-UA-Selection-A", "Wire-UA-Selection-B"), native_root
            assert native_result["page"]["userAgent"]["value"] not in ("JS-UA-Selection-A", "JS-UA-Selection-B"), native_result["page"]

            current = identity_message("loadIdentity", {}, "identityState")
            whitelist_config = current["configuration"]
            whitelist_config["selectorMode"] = "whitelist"
            whitelist_config["whitelistHosts"] = ["127.0.0.1"]
            whitelisted = identity_message("saveIdentityConfiguration", {"configuration": whitelist_config, "expectedRevision": current["revision"]}, "identityState")
            assert "error" not in whitelisted, whitelisted
            whitelist_result = visit(first, "/pool")
            whitelist_root = next(request for request in whitelist_result["requests"] if urlsplit(request["path"]).path == "/pool")
            assert whitelist_root["ua"] == "Wire-UA-Selection-A", whitelist_root

            # A protected literal wins over a temporary tab profile; case differences do not match.
            current = identity_message("loadIdentity", {}, "identityState")
            first_tab = next(tab for tab in current["tabs"] if "/pool?" in tab["url"])
            override = identity_message("setTabIdentity", {"tabId": first_tab["tabId"], "action": "profile", "profileId": profile_a["id"], "reload": False}, "identityState")
            assert "error" not in override, override
            protected = visit(first, "/protected")
            protected_root = next(request for request in protected["requests"] if urlsplit(request["path"]).path == "/protected")
            assert protected_root["ua"] not in ("Wire-UA-Selection-A", "Wire-UA-Selection-B"), protected_root
            assert protected["page"]["userAgent"]["value"] not in ("JS-UA-Selection-A", "JS-UA-Selection-B"), protected["page"]
            unprotected_case = visit(first, "/Protected")
            upper_root = next(request for request in unprotected_case["requests"] if urlsplit(request["path"]).path == "/Protected")
            assert upper_root["ua"] == "Wire-UA-Selection-A", upper_root

            # Global reset keeps named/site choices and tab overrides; the separate action clears tab overrides.
            current = identity_message("loadIdentity", {}, "identityState")
            before_reset = current["configuration"]
            reset = click_identity_button("reset-global-identity", "identityState", "data.configuration.selectorMode === 'structured' && !data.configuration.defaultProfileId")
            assert "error" not in reset, reset
            assert reset["configuration"]["customPools"] == before_reset["customPools"], reset["configuration"]
            assert reset["configuration"]["siteRules"] == before_reset["siteRules"], reset["configuration"]
            assert reset["configuration"]["protectedUrlKeywords"] == before_reset["protectedUrlKeywords"], reset["configuration"]
            assert any(tab["tabId"] == first_tab["tabId"] and tab.get("override") == "profile" for tab in reset["tabs"]), reset["tabs"]
            cleared = click_identity_button("clear-tab-identity-overrides", "identityTabOverridesCleared")
            assert "error" not in cleared, cleared
            after_clear = identity_message("loadIdentity", {}, "identityState")
            assert all("override" not in tab for tab in after_clear["tabs"]), after_clear["tabs"]
            print("U04 profile snapshots, structured rules, selector modes, grouped pools, rotation, protected URLs, and reset actions passed")
        finally:
            if session:
                status, payload, raw = helpers["request"](webdriver_port, "DELETE", f"/session/{session}")
                assert status == 200 and payload == {"value": None}, f"Delete Session returned HTTP {status}: {raw}"
            process.terminate()
            try:
                process.wait(timeout=5)
            except subprocess.TimeoutExpired:
                process.kill()
                process.wait()
            server.shutdown()
            server.server_close()


if __name__ == "__main__":
    parser = argparse.ArgumentParser()
    parser.add_argument("webdriver_binary")
    arguments = parser.parse_args()
    run_test(arguments.webdriver_binary)
