#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

"""Exercise manual native and Ray remote review, sparse merge, rejection and restart."""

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
    auto_slow_started = threading.Event()
    release_auto_slow = threading.Event()
    auto_slow_finished = threading.Event()
    remote_policy = None
    ray_preferences = None
    ray_preferences_noop = None
    override_policy = None
    auto_ray_preferences = None
    auto_native_policy = None
    auto_slow_policy = None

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
            record = {
                "path": path,
                "userAgent": self.headers.get("User-Agent"),
                "cookie": self.headers.get("Cookie"),
                "authorization": self.headers.get("Authorization"),
                "proxyAuthorization": self.headers.get("Proxy-Authorization"),
            }
            with records_lock:
                records.append(record)
            if path == "/policy":
                self.respond(json.dumps(remote_policy))
            elif path == "/ray":
                self.respond(json.dumps(ray_preferences))
            elif path == "/ray-noop":
                self.respond(json.dumps(ray_preferences_noop))
            elif path == "/overrides":
                self.respond(json.dumps(override_policy))
            elif path == "/auto-ray":
                self.respond(json.dumps(auto_ray_preferences))
            elif path == "/auto-native":
                self.respond(json.dumps(auto_native_policy))
            elif path == "/auto-slow":
                auto_slow_started.set()
                release_auto_slow.wait(timeout=EVENT_TIMEOUT_SECONDS)
                try:
                    self.respond(json.dumps(auto_slow_policy))
                finally:
                    auto_slow_finished.set()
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

        def start_webdriver():
            return helpers["launch_webdriver"](webdriver_binary, "--headless", "--profile-path", profile)

        process, webdriver_port = start_webdriver()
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

            def save_remote_source_with_generation(endpoint, format_name, automatic, generation):
                return command("execute/async", {
                    "script": f"""
                    const done = arguments[0];
                    const requestId = 987650002;
                    const receive = event => {{
                        if (event.detail.name !== 'identityState' || event.detail.data.requestId !== requestId) return;
                        document.removeEventListener('WebUIMessage', receive);
                        done(event.detail.data);
                    }};
                    document.addEventListener('WebUIMessage', receive);
                    ladybird.sendMessage('saveIdentityRemoteSourceSettings', {{
                        requestId,
                        endpoint: {json.dumps(endpoint)},
                        format: {json.dumps(format_name)},
                        automaticRefresh: {json.dumps(automatic)},
                        generation: {generation},
                        tabId: 0,
                    }});
                    """,
                    "args": [],
                })

            def wait_for_automatic_status(fragment):
                return command("execute/async", {
                    "script": f"""
                    const done = arguments[0];
                    const deadline = performance.now() + 12000;
                    let requestId = 987651000;
                    const poll = () => {{
                        if (performance.now() >= deadline) {{ done({{error: 'timeout waiting for automatic source status'}}); return; }}
                        const currentId = requestId++;
                        const receive = event => {{
                            if (event.detail.name !== 'identityState' || event.detail.data.requestId !== currentId) return;
                            document.removeEventListener('WebUIMessage', receive);
                            const source = event.detail.data.remoteSource || {{}};
                            if ((source.status || '').includes({json.dumps(fragment)})) {{ done(source); return; }}
                            setTimeout(poll, 80);
                        }};
                        document.addEventListener('WebUIMessage', receive);
                        ladybird.sendMessage('loadIdentity', {{requestId: currentId}});
                    }};
                    poll();
                    """,
                    "args": [],
                })

            ready = wait_for_js("!document.getElementById('identity-controls').disabled", "initial identity policy")
            assert "error" not in ready, ready
            state = identity_state()
            with records_lock:
                assert not [record for record in records if record["path"] in {"/auto-ray", "/auto-native"}], records
            remote_policy = json.loads(json.dumps(state["configuration"]))
            target_profile = remote_policy["profiles"][0]
            target_profile["mode"] = "replace"
            target_profile["userAgent"] = "Ladybird-U04-Remote-Policy/1"
            remote_policy["defaultProfileId"] = target_profile["id"]
            remote_policy["tabOverrides"] = []
            remote_policy["windowOverrides"] = []
            preserved_rule = {
                "id": "u04-remote-preserved-rule",
                "order": 0,
                "enabled": True,
                "hostPattern": "preserved.example",
                "pathGlob": "*",
                "matchKind": "hostPath",
                "action": "profile",
                "profileId": target_profile["id"],
            }
            remote_policy["siteRules"] = [preserved_rule]
            ray_preferences = {
                "ua": "Remote-Ray-Policy/2",
                "mode": "blacklist",
                "blacklist": ["remote.example"],
                "protected": ["/ray-protected/"],
                "remote-address": base_url + "/remote-config",
                "managed": {"mode": "whitelist"},
            }
            ray_preferences_noop = {
                "remote-address": base_url + "/remote-config",
                "managed": {"mode": "blacklist"},
            }
            override_policy = json.loads(json.dumps(remote_policy))
            override_policy["windowOverrides"] = [{"contextId": 999999, "action": "native"}]

            with records_lock:
                remote_paths = {"/policy", "/ray", "/ray-noop", "/remote-config", "/overrides", "/invalid", "/redirect", "/slow"}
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
            assert len(policy_requests) == 1 and policy_requests[0]["cookie"] is None and policy_requests[0]["authorization"] is None and policy_requests[0]["proxyAuthorization"] is None, policy_requests

            command("execute/sync", {"script": """
                const format = document.getElementById('remote-policy-format');
                format.value = 'ray-preferences';
                format.dispatchEvent(new Event('change', {bubbles:true}));
            """, "args": []})
            invalidated_format = wait_for_js("document.getElementById('remote-policy-apply').disabled && document.getElementById('remote-policy-preview').textContent === ''", "format invalidates remote preview")
            assert "error" not in invalidated_format, invalidated_format
            with records_lock:
                assert len([record for record in records if record["path"] == "/policy"]) == 1, records
                assert not [record for record in records if record["path"] == "/ray"], records

            command("execute/sync", {"script": """
                const format = document.getElementById('remote-policy-format');
                format.value = 'native-policy';
                format.dispatchEvent(new Event('change', {bubbles:true}));
            """, "args": []})
            command("execute/sync", {"script": f"""
                const input = document.getElementById('remote-policy-endpoint');
                input.value = {json.dumps(base_url + '/invalid')};
                input.dispatchEvent(new Event('input', {{bubbles:true}}));
            """, "args": []})
            invalidated = wait_for_js("document.getElementById('remote-policy-apply').disabled && document.getElementById('remote-policy-preview').textContent === ''", "endpoint edit invalidates preview")
            assert "error" not in invalidated, invalidated
            command("execute/sync", {"script": f"""
                const input = document.getElementById('remote-policy-endpoint');
                input.value = {json.dumps(base_url + '/policy')};
                input.dispatchEvent(new Event('input', {{bubbles:true}}));
                document.getElementById('remote-policy-fetch').click();
            """, "args": []})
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
            assert applied_state["configuration"]["siteRules"] == [preserved_rule], applied_state

            # A Ray remote source merges only supported fields, binds the selected format into review/CAS,
            # and treats remote-address/managed metadata as inert diagnostics.
            def fetch_remote_preview(format_name, path):
                return command("execute/async", {
                    "script": f"""
                    const done = arguments[0];
                    const receive = event => {{
                        if (event.detail.name !== 'identityRemotePreview') return;
                        document.removeEventListener('WebUIMessage', receive);
                        done(event.detail.data);
                    }};
                    document.addEventListener('WebUIMessage', receive);
                    const format = document.getElementById('remote-policy-format');
                    format.value = {json.dumps(format_name)};
                    format.dispatchEvent(new Event('change', {{bubbles:true}}));
                    const input = document.getElementById('remote-policy-endpoint');
                    input.value = {json.dumps(base_url + path)};
                    input.dispatchEvent(new Event('input', {{bubbles:true}}));
                    document.getElementById('remote-policy-fetch').click();
                    """,
                    "args": [],
                })

            ray_preview = fetch_remote_preview("ray-preferences", "/ray")
            assert ray_preview["format"] == "ray-preferences" and ray_preview["selectorMode"] == "blacklist", ray_preview
            assert ray_preview["proposedConfiguration"]["blacklistHosts"] == ["remote.example"], ray_preview
            assert any(item["path"] == "remote-address" for item in ray_preview["diagnostics"]), ray_preview
            assert any(item["path"] == "preferences" and "Unknown Ray preference fields" in item["message"] for item in ray_preview["diagnostics"]), ray_preview
            with records_lock:
                ray_requests = [record for record in records if record["path"] == "/ray"]
                assert len(ray_requests) == 1 and ray_requests[0]["cookie"] is None and ray_requests[0]["authorization"] is None and ray_requests[0]["proxyAuthorization"] is None, records
                assert not [record for record in records if record["path"] == "/remote-config"], records
            baseline_before_ray = identity_state()
            assert baseline_before_ray["revision"] == applied_revision, baseline_before_ray
            assert baseline_before_ray["configuration"] == applied_state["configuration"], baseline_before_ray
            assert baseline_before_ray["configuration"]["siteRules"] == [preserved_rule], baseline_before_ray
            assert baseline_before_ray.get("managedPolicy") == applied_state.get("managedPolicy"), baseline_before_ray

            wrong_format = command("execute/async", {
                "script": f"""
                const done = arguments[0];
                const requestId = 987654324;
                const receive = event => {{
                    if (event.detail.name !== 'identityError' || event.detail.data.requestId !== requestId) return;
                    document.removeEventListener('WebUIMessage', receive);
                    done(event.detail.data);
                }};
                document.addEventListener('WebUIMessage', receive);
                ladybird.sendMessage('applyRemoteIdentityConfiguration', {{
                    requestId,
                    token: {ray_preview['token']},
                    expectedRevision: {ray_preview['revision']},
                    draftGeneration: {ray_preview['draftGeneration']},
                    endpoint: {json.dumps(ray_preview['endpoint'])},
                    format: 'native-policy',
                    tabId: 0,
                }});
                """,
                "args": [],
            })
            assert "stale" in wrong_format["message"], wrong_format

            # Simulate another valid policy writer after preview, then submit the captured exact token.
            # The service CAS must reject it without applying the remote candidate or fetching again.
            ray_stale_configuration = json.loads(json.dumps(baseline_before_ray["configuration"]))
            ray_stale_configuration["protectedUrlKeywords"].append("/concurrent-local-edit/")
            concurrent_update = command("execute/async", {
                "script": f"""
                const done = arguments[0];
                const requestId = 987654322;
                const receive = event => {{
                    if (event.detail.name !== 'identityState' || event.detail.data.requestId !== requestId) return;
                    document.removeEventListener('WebUIMessage', receive);
                    done(event.detail.data);
                }};
                document.addEventListener('WebUIMessage', receive);
                ladybird.sendMessage('saveIdentityConfiguration', {{
                    requestId,
                    configuration: {json.dumps(ray_stale_configuration)},
                    expectedRevision: {ray_preview['revision']},
                    tabId: 0,
                }});
                """,
                "args": [],
            })
            assert concurrent_update["configuration"]["protectedUrlKeywords"][-1] == "/concurrent-local-edit/", concurrent_update
            stale_remote = command("execute/async", {
                "script": f"""
                const done = arguments[0];
                const requestId = 987654323;
                const receive = event => {{
                    if (event.detail.name !== 'identityError' || event.detail.data.requestId !== requestId) return;
                    document.removeEventListener('WebUIMessage', receive);
                    done(event.detail.data);
                }};
                document.addEventListener('WebUIMessage', receive);
                ladybird.sendMessage('applyRemoteIdentityConfiguration', {{
                    requestId,
                    token: {ray_preview['token']},
                    expectedRevision: {ray_preview['revision']},
                    draftGeneration: {ray_preview['draftGeneration']},
                    endpoint: {json.dumps(ray_preview['endpoint'])},
                    format: {json.dumps(ray_preview['format'])},
                    tabId: 0,
                }});
                """,
                "args": [],
            })
            assert "changed after preview" in stale_remote["message"], stale_remote
            after_stale_ray = identity_state()
            assert after_stale_ray["revision"] == concurrent_update["revision"], after_stale_ray
            assert after_stale_ray["configuration"] == concurrent_update["configuration"], after_stale_ray
            command("execute/sync", {"script": "document.getElementById('reload-policy').click();", "args": []})
            reloaded = wait_for_js("document.getElementById('status').textContent.includes('Reloaded the current identity policy')", "reload current policy after stale remote CAS")
            assert "error" not in reloaded, reloaded
            reloaded_state = identity_state()
            assert reloaded_state["revision"] == concurrent_update["revision"], reloaded_state

            no_op_preview = fetch_remote_preview("ray-preferences", "/ray-noop")
            assert no_op_preview["format"] == "ray-preferences" and no_op_preview["hasChanges"] is False, no_op_preview
            assert "token" not in no_op_preview, no_op_preview
            assert any(item["path"] == "remote-address" for item in no_op_preview["diagnostics"]), no_op_preview
            assert any(item["path"] == "preferences" and "Unknown Ray preference fields" in item["message"] for item in no_op_preview["diagnostics"]), no_op_preview
            no_op_text = command("execute/sync", {"script": "return document.getElementById('remote-policy-preview').textContent;", "args": []})
            assert "No supported Ray settings changed" in no_op_text and "remote-address" in no_op_text and "preferences" in no_op_text, no_op_text
            assert command("execute/sync", {"script": "return document.getElementById('remote-policy-apply').disabled;", "args": []}) is True
            unchanged_after_noop = identity_state()
            assert unchanged_after_noop["revision"] == reloaded_state["revision"] and unchanged_after_noop["configuration"] == reloaded_state["configuration"], unchanged_after_noop
            with records_lock:
                noop_requests = [record for record in records if record["path"] == "/ray-noop"]
                assert len(noop_requests) == 1 and noop_requests[0]["cookie"] is None and noop_requests[0]["authorization"] is None and noop_requests[0]["proxyAuthorization"] is None, records
                assert not [record for record in records if record["path"] == "/remote-config"], records

            ray_preview = fetch_remote_preview("ray-preferences", "/ray")
            assert ray_preview["format"] == "ray-preferences", ray_preview
            preview_text = command("execute/sync", {"script": "return document.getElementById('remote-policy-preview').textContent;", "args": []})
            assert "Ray preferences merge" in preview_text and "remote.example" in preview_text and "Remote-Ray-Policy/2" in preview_text, preview_text
            assert "remote-address" in preview_text and "preferences" in preview_text, preview_text
            command("execute/sync", {"script": "document.getElementById('remote-policy-apply').click();", "args": []})
            ray_applied = wait_for_js("document.getElementById('status').textContent.includes('Applied the reviewed remote Ray preferences')", "apply remote Ray preferences")
            assert "error" not in ray_applied, ray_applied
            ray_state = identity_state()
            assert ray_state["configuration"]["selectorMode"] == "blacklist", ray_state
            assert ray_state["configuration"]["blacklistHosts"] == ["remote.example"], ray_state
            assert ray_state["configuration"]["siteRules"] == [preserved_rule], ray_state
            assert ray_state.get("managedPolicy") == applied_state.get("managedPolicy"), ray_state
            assert ray_state["configuration"]["protectedUrlKeywords"] == ["/ray-protected/"], ray_state
            ray_profile = next(profile for profile in ray_state["configuration"]["profiles"] if profile["userAgent"] == "Remote-Ray-Policy/2")
            new_default = f"profile:{ray_profile['id']}"
            applied_revision = ray_state["revision"]
            assert command("execute/sync", {"script": "return document.getElementById('default-profile').value;", "args": []}) == new_default
            with records_lock:
                ray_requests = [record for record in records if record["path"] == "/ray"]
                assert len(ray_requests) == 2 and all(record["cookie"] is None and record["authorization"] is None and record["proxyAuthorization"] is None for record in ray_requests), records
                assert not [record for record in records if record["path"] == "/remote-config"], records

            command("url", {"url": base_url + "/identity-check"})
            with records_lock:
                identity_record = [record for record in records if record["path"] == "/identity-check"]
            assert len(identity_record) == 1 and identity_record[0]["userAgent"] == "Remote-Ray-Policy/2", identity_record
            assert command("execute/sync", {"script": "return navigator.userAgent;", "args": []}) == "Remote-Ray-Policy/2"

            # Invalid content, redirects, credential URLs, fragments and forbidden live overrides leave the active policy intact.
            for endpoint, expected in [
                (base_url + "/invalid", None),
                (base_url + "/redirect", "redirected"),
                (f"http://user:secret@127.0.0.1:{server.server_port}/policy", "credentials or a fragment"),
                (base_url + "/policy#fragment", "credentials or a fragment"),
                (base_url + "/overrides", "window or tab overrides"),
            ]:
                command("url", {"url": "about:identity"})
                ui_ready = wait_for_js("!document.getElementById('identity-controls').disabled", "identity UI ready")
                assert "error" not in ui_ready, ui_ready
                command("execute/sync", {"script": f"""
                    const format = document.getElementById('remote-policy-format');
                    format.value = 'native-policy';
                    format.dispatchEvent(new Event('change', {{bubbles:true}}));
                    const input = document.getElementById('remote-policy-endpoint');
                    input.value = {json.dumps(endpoint)};
                    input.dispatchEvent(new Event('input', {{bubbles:true}}));
                    document.getElementById('remote-policy-fetch').click();
                """, "args": []})
                failed = wait_for_js("document.getElementById('status').classList.contains('error')", "remote rejection")
                assert "error" not in failed, failed
                status_text = command("execute/sync", {"script": "return document.getElementById('status').textContent;", "args": []})
                if expected is None:
                    assert status_text.strip(), {"endpoint": endpoint, "status": status_text}
                else:
                    assert expected in status_text, {"endpoint": endpoint, "status": status_text}
                assert command("execute/sync", {"script": "return document.getElementById('default-profile').value;", "args": []}) == new_default
                unchanged = identity_state()
                assert unchanged["revision"] == applied_revision, unchanged
                assert unchanged["configuration"] == ray_state["configuration"], unchanged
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

            # The persistent source is an explicit normal-profile setting, separate from the transient review fields.
            command("url", {"url": "about:identity"})
            ui_ready = wait_for_js("!document.getElementById('identity-controls').disabled", "identity UI before saving automatic source")
            assert "error" not in ui_ready, ui_ready
            auto_ray_preferences = {
                "ua": "Remote-Auto-Ray/4",
                "mode": "blacklist",
                "blacklist": ["auto.example"],
                "remote-address": base_url + "/remote-config",
                "json-guid": "forged-source-change",
                "json-forced": True,
            }
            before_source = identity_state()
            saved_auto = save_remote_source_with_generation(base_url + "/auto-ray", "ray-preferences", True, before_source["remoteSource"]["generation"])
            assert saved_auto["remoteSource"]["endpoint"] == base_url + "/auto-ray" and saved_auto["remoteSource"]["automaticRefresh"] is True, saved_auto
            ray_auto_state = wait_for_automatic_status("updated")
            assert ray_auto_state["endpoint"] == base_url + "/auto-ray", ray_auto_state
            after_auto_ray = identity_state()
            assert next(item for item in after_auto_ray["configuration"]["profiles"] if item.get("userAgent") == "Remote-Auto-Ray/4"), after_auto_ray
            assert after_auto_ray["configuration"]["protectedUrlKeywords"] == ["/ray-protected/"], after_auto_ray
            with records_lock:
                auto_ray_requests = [record for record in records if record["path"] == "/auto-ray"]
            assert len(auto_ray_requests) == 1 and auto_ray_requests[0]["cookie"] is None and auto_ray_requests[0]["authorization"] is None and auto_ray_requests[0]["proxyAuthorization"] is None, auto_ray_requests
            assert json.loads((Path(profile) / "config" / "IdentityRemoteSource.json").read_text())["endpoint"] == base_url + "/auto-ray"
            assert json.loads((Path(profile) / "config" / "IdentityRemoteSource.json").read_text())["automaticRefresh"] is True

            auto_native_policy = json.loads(json.dumps(after_auto_ray["configuration"]))
            auto_native_profile = auto_native_policy["profiles"][0]
            auto_native_profile["mode"] = "replace"
            auto_native_profile["userAgent"] = "Remote-Auto-Native/5"
            auto_native_policy["defaultProfileId"] = auto_native_profile["id"]
            auto_native_policy["windowOverrides"] = []
            auto_native_policy["tabOverrides"] = []
            saved_changed_source = save_remote_source_with_generation(base_url + "/auto-native", "native-policy", True, saved_auto["remoteSource"]["generation"])
            assert saved_changed_source["remoteSource"]["format"] == "native-policy", saved_changed_source
            native_auto_state = wait_for_automatic_status("updated")
            assert native_auto_state["endpoint"] == base_url + "/auto-native", native_auto_state
            after_auto_native = identity_state()
            assert after_auto_native["configuration"]["defaultProfileId"] == auto_native_profile["id"], after_auto_native
            with records_lock:
                auto_native_requests = [record for record in records if record["path"] == "/auto-native"]
                assert len(auto_native_requests) == 1 and auto_native_requests[0]["cookie"] is None and auto_native_requests[0]["authorization"] is None and auto_native_requests[0]["proxyAuthorization"] is None, auto_native_requests
                assert len([record for record in records if record["path"] == "/remote-config"]) == 0, records
            saved_source_file = json.loads((Path(profile) / "config" / "IdentityRemoteSource.json").read_text())
            assert saved_source_file["endpoint"] == base_url + "/auto-native" and saved_source_file["format"] == "native-policy" and saved_source_file["automaticRefresh"] is True, saved_source_file

            helpers["request"](webdriver_port, "DELETE", f"/session/{session}")
            session = None
            process.terminate()
            process.wait(timeout=10)
            process, webdriver_port = start_webdriver()
            session = helpers["create_session"](webdriver_port)
            command("url", {"url": "about:identity"})
            persisted = wait_for_js("!document.getElementById('identity-controls').disabled && document.getElementById('default-profile').value !== ''", "restarted identity policy")
            assert "error" not in persisted, persisted
            assert command("execute/sync", {"script": "return document.getElementById('default-profile').value !== '';", "args": []}) is True
            assert command("execute/sync", {"script": "return document.getElementById('remote-policy-endpoint').value;", "args": []}) == ""
            # The saved native-policy response was already applied before restart, so startup refresh is a no-op.
            startup_auto = wait_for_automatic_status("no supported changes")
            assert startup_auto["endpoint"] == base_url + "/auto-native" and startup_auto["automaticRefresh"] is True, startup_auto
            restarted_state = identity_state()
            assert restarted_state["configuration"]["defaultProfileId"] == auto_native_profile["id"], restarted_state
            assert json.loads((Path(profile) / "config" / "IdentityRemoteSource.json").read_text())["endpoint"] == base_url + "/auto-native"

            # A slow automatic response is bound to its starting policy revision. A local edit while it loads wins,
            # and the stale remote candidate cannot overwrite the last good stored policy.
            auto_slow_policy = json.loads(json.dumps(restarted_state["configuration"]))
            auto_slow_profile = auto_slow_policy["profiles"][0]
            auto_slow_profile["userAgent"] = "Stale-Auto-Response/6"
            auto_slow_policy["defaultProfileId"] = auto_slow_profile["id"]
            auto_slow_policy["windowOverrides"] = []
            auto_slow_policy["tabOverrides"] = []
            saved_slow_source = save_remote_source_with_generation(base_url + "/auto-slow", "native-policy", True, restarted_state["remoteSource"]["generation"])
            assert saved_slow_source["remoteSource"]["endpoint"] == base_url + "/auto-slow", saved_slow_source
            assert auto_slow_started.wait(EVENT_TIMEOUT_SECONDS), "slow automatic endpoint was not fetched"
            local_winner = json.loads(json.dumps(restarted_state["configuration"]))
            local_winner["protectedUrlKeywords"].append("/automatic-local-wins/")
            concurrent_update = command("execute/async", {
                "script": f"""
                const done = arguments[0];
                const requestId = 987650003;
                const receive = event => {{
                    if (event.detail.name !== 'identityState' || event.detail.data.requestId !== requestId) return;
                    document.removeEventListener('WebUIMessage', receive);
                    done(event.detail.data);
                }};
                document.addEventListener('WebUIMessage', receive);
                ladybird.sendMessage('saveIdentityConfiguration', {{
                    requestId,
                    configuration: {json.dumps(local_winner)},
                    expectedRevision: {restarted_state['revision']},
                    tabId: 0,
                }});
                """,
                "args": [],
            })
            assert concurrent_update["configuration"]["protectedUrlKeywords"][-1] == "/automatic-local-wins/", concurrent_update
            release_auto_slow.set()
            assert auto_slow_finished.wait(EVENT_TIMEOUT_SECONDS), "slow automatic response did not finish"
            stale_auto_status = wait_for_automatic_status("stale")
            assert stale_auto_status["endpoint"] == base_url + "/auto-slow", stale_auto_status
            last_good = identity_state()
            assert last_good["revision"] == concurrent_update["revision"], last_good
            assert last_good["configuration"] == concurrent_update["configuration"], last_good
            assert next(item for item in last_good["configuration"]["profiles"] if item["id"] == auto_slow_profile["id"])["userAgent"] != "Stale-Auto-Response/6", last_good
            source_after_response = json.loads((Path(profile) / "config" / "IdentityRemoteSource.json").read_text())
            assert source_after_response["endpoint"] == base_url + "/auto-slow" and source_after_response["automaticRefresh"] is True, source_after_response
            with records_lock:
                policy_requests = [record for record in records if record["path"] == "/policy"]
                ray_requests = [record for record in records if record["path"] == "/ray"]
                noop_requests = [record for record in records if record["path"] == "/ray-noop"]
                assert len(noop_requests) == 1 and all(record["cookie"] is None and record["authorization"] is None and record["proxyAuthorization"] is None for record in noop_requests), records
                assert len(policy_requests) == 2 and all(record["cookie"] is None and record["authorization"] is None and record["proxyAuthorization"] is None for record in policy_requests), records
                assert len(ray_requests) == 2 and all(record["cookie"] is None and record["authorization"] is None for record in ray_requests), records
                assert len([record for record in records if record["path"] == "/auto-ray"]) == 1, records
                assert len([record for record in records if record["path"] == "/auto-native"]) == 2, records
                slow_auto_requests = [record for record in records if record["path"] == "/auto-slow"]
                assert len(slow_auto_requests) == 1 and slow_auto_requests[0]["cookie"] is None and slow_auto_requests[0]["authorization"] is None and slow_auto_requests[0]["proxyAuthorization"] is None, records
                assert not [record for record in records if record["path"] == "/remote-config"], records
            print("PASS: explicit native/Ray review, persistent opt-in remote startup/source-change refresh, credential-free last-good policy updates, automatic stale-revision CAS rejection, rejection, cancellation and same-profile restart")
        finally:
            release_slow.set()
            release_auto_slow.set()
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
