#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

"""Exercise explicit, bounded conversion of a Ray backup into native identity profiles."""

import argparse
import json
import runpy
import subprocess
import tempfile
import threading
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path
from urllib.parse import urlsplit

helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-delete-session.py")))


def run_test(webdriver_binary):
    requests = []
    lock = threading.Lock()

    class Handler(BaseHTTPRequestHandler):
        def do_GET(self):
            with lock:
                requests.append({"path": urlsplit(self.path).path, "ua": self.headers.get("User-Agent")})
            body = b"<!doctype html><meta charset=utf-8><body>Ray identity fixture</body>"
            self.send_response(200)
            self.send_header("Content-Type", "text/html; charset=utf-8")
            self.send_header("Content-Length", str(len(body)))
            self.send_header("Cache-Control", "no-store")
            self.end_headers()
            self.wfile.write(body)

        def log_message(self, _format, *_args):
            pass

    server = ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    base_url = f"http://127.0.0.1:{server.server_port}"

    with tempfile.TemporaryDirectory(prefix="ladybird-identity-ray-") as profile:
        (Path(profile) / "config").mkdir()
        port = helpers["unused_port"]()

        def start_driver():
            process = subprocess.Popen([webdriver_binary, "--headless", "-l", "127.0.0.1", "-p", str(port), "--profile-path", profile])
            helpers["wait_for_port"](port)
            return process

        process = start_driver()
        session = None
        try:
            session = helpers["create_session"](port)

            def command(path, body=None, method="POST"):
                status, payload, raw = helpers["request"](port, method, f"/session/{session}/{path}", body)
                assert status == 200, f"WebDriver {path} returned HTTP {status}: {raw}"
                return payload["value"]

            command("timeouts", {"script": 12000})

            def wait_js(expression, label):
                return command("execute/async", {
                    "script": f"""
                    const done = arguments[0];
                    const deadline = performance.now() + 8000;
                    const poll = () => {{
                        let result;
                        try {{ result = ({expression}); }} catch (error) {{ done({{error:String(error),label:{json.dumps(label)}}}); return; }}
                        if (result) {{ done(result === true ? {{ok:true}} : result); return; }}
                        if (performance.now() >= deadline) {{ done({{error:'timeout',label:{json.dumps(label)}}}); return; }}
                        setTimeout(poll, 20);
                    }};
                    poll();
                    """,
                    "args": [],
                })

            command("url", {"url": "about:identity"})
            ready = wait_js("!document.getElementById('identity-controls').disabled", "identity policy ready")
            assert "error" not in ready, ready

            def identity_state():
                result = command("execute/async", {"script": """
                    const done=arguments[0], id=238401;
                    const receive=e=>{if(e.detail.name!=='identityState'||e.detail.data.requestId!==id)return;document.removeEventListener('WebUIMessage',receive);done(e.detail.data);};
                    document.addEventListener('WebUIMessage',receive);
                    ladybird.sendMessage('loadIdentity',{requestId:id});
                """, "args": []})
                assert "configuration" in result, result
                return result

            initial = identity_state()
            original = initial["configuration"]
            ray_backup = {
                "ua": "Ray-Browser/9.1",
                "custom": {"unapplied.example": ["Ray-Custom/2"]},
                "parser": {
                    "Ray-Browser/9.1": {
                        "platform": "RayOS", "appVersion": "9.1", "vendor": "Ray Vendor",
                        "userAgent": "Ray-JS/9.1", "productSub": "[delete]", "buildID": "[delete]",
                        "userAgentData": "[delete]"
                    }
                },
                "mode": "advanced",
                "blacklist": ["unapplied.example"],
                "whitelist": [],
                "protected": [],
                "userAgentData": {},
                "remote-address": base_url + "/must-not-fetch",
            }
            source = json.dumps(ray_backup)
            command("execute/sync", {"script": f"""
                const transfer=document.getElementById('transfer');
                transfer.value={json.dumps(source)};
                transfer.dispatchEvent(new Event('input',{{bubbles:true}}));
                document.getElementById('ray-import-preview').click();
            """, "args": []})
            preview = wait_js("document.getElementById('ray-import-preview-result').textContent.includes('Ray-Browser/9.1')", "Ray preview")
            assert "error" not in preview, preview
            preview_text = command("execute/sync", {"script": "return document.getElementById('ray-import-preview-result').textContent;", "args": []})
            assert "host scope" in preview_text and "random selection" in preview_text and "remote-address" in preview_text, preview_text
            after_preview = identity_state()
            assert after_preview["revision"] == initial["revision"] and after_preview["configuration"] == original, after_preview
            assert command("execute/sync", {"script": "return document.getElementById('ray-import-apply').disabled;", "args": []}) is False

            # An edit invalidates both the rendered preview and its native apply authorization.
            command("execute/sync", {"script": "document.getElementById('transfer').value += ' '; document.getElementById('transfer').dispatchEvent(new Event('input',{bubbles:true}));", "args": []})
            assert command("execute/sync", {"script": "return document.getElementById('ray-import-apply').disabled && document.getElementById('ray-import-preview-result').textContent === '';", "args": []}) is True
            edited_state = identity_state()
            assert edited_state["revision"] == initial["revision"] and edited_state["configuration"] == original, edited_state

            command("execute/sync", {"script": f"""
                const transfer=document.getElementById('transfer'); transfer.value={json.dumps(source)};
                transfer.dispatchEvent(new Event('input',{{bubbles:true}})); document.getElementById('ray-import-preview').click();
            """, "args": []})
            ready = wait_js("document.getElementById('ray-import-apply').disabled === false", "fresh Ray preview")
            assert "error" not in ready, ready
            command("execute/sync", {"script": "document.getElementById('ray-import-apply').click();", "args": []})
            applied = wait_js("document.getElementById('status').textContent.includes('Appended 2 Ray persona')", "explicit append")
            assert "error" not in applied, applied
            appended = identity_state()
            assert appended["revision"] > initial["revision"], appended
            assert appended["configuration"].get("defaultProfileId") == original.get("defaultProfileId"), appended
            for field in ("siteRules", "windowOverrides", "tabOverrides", "googleSiteRulesOverrideContext"):
                assert appended["configuration"].get(field) == original.get(field), {field: appended["configuration"].get(field), "original": original.get(field)}
            for previous in original["profiles"]:
                assert next((profile for profile in appended["configuration"]["profiles"] if profile["id"] == previous["id"]), None) == previous, previous
            imported = [p for p in appended["configuration"]["profiles"] if p.get("userAgent") in ("Ray-Browser/9.1", "Ray-Custom/2")]
            assert len(imported) == 2, appended
            imported_profile = next(p for p in imported if p.get("userAgent") == "Ray-Browser/9.1")
            ray_navigator = imported_profile.get("navigator", {})
            assert ray_navigator.get("platform") == "RayOS" and ray_navigator.get("appVersion") == "9.1", imported_profile
            assert ray_navigator.get("userAgent") == "Ray-JS/9.1" and ray_navigator.get("productSub") is None and ray_navigator.get("buildID") is None, imported_profile
            assert imported_profile.get("clientHints", {}).get("brands") == [], imported_profile

            # Seed a profile with UI-hidden policy data, then edit/save it through the real form.
            # This verifies the editor clones the existing object instead of dropping badge or hidden hint keys.
            edited_configuration = json.loads(json.dumps(appended["configuration"]))
            assert all(p["id"] != "ray-editor-preservation" for p in edited_configuration["profiles"])
            seed_ray = next(p for p in edited_configuration["profiles"] if p["id"] == imported_profile["id"])
            seed_ray["badge"] = "Ray badge"
            edited_configuration["profiles"].append({
                "id": "ray-editor-preservation", "label": "Ray editor preservation", "group": "Imported",
                "badge": "Preserved badge", "mode": "replace", "userAgent": "Editor-Hints/1",
                "navigator": {"productSub": None, "appVersion": ""},
                "clientHints": {
                    "brands": [{"name": "Browser", "version": "9"}],
                    "fullVersionList": [{"name": "Browser", "version": "9.1.2"}],
                    "mobile": False, "platform": "Windows", "platformVersion": "10",
                    "architecture": "x86", "bitness": "64", "model": "Model", "wow64": False,
                    "formFactors": ["Desktop"]
                }
            })
            seeded = command("execute/async", {"script": f"""
                const done=arguments[0], id=238403;
                const receive=e=>{{if(e.detail.name!=='identityState'||e.detail.data.requestId!==id)return;document.removeEventListener('WebUIMessage',receive);done(e.detail.data);}};
                document.addEventListener('WebUIMessage',receive);
                ladybird.sendMessage('importIdentityConfiguration',{{requestId:id,json:{json.dumps(json.dumps(edited_configuration))},expectedRevision:{appended['revision']}}});
            """, "args": []})
            assert "configuration" in seeded, seeded
            command("execute/sync", {"script": "document.getElementById('reload-policy').click();", "args": []})
            reloaded_seed = wait_js("Array.from(document.querySelectorAll('#profiles tr')).some(row=>row.textContent.includes('Ray editor preservation'))", "reload seeded editor profile")
            assert "error" not in reloaded_seed, reloaded_seed
            command("execute/sync", {"script": "const row=Array.from(document.querySelectorAll('#profiles tr')).find(row=>row.textContent.includes('Ray editor preservation')); if(!row) throw new Error('editor profile row missing'); row.querySelector('button').click();", "args": []})
            editor_state = command("execute/sync", {"script": "return {deleted:document.getElementById('profile-productsub-state').value,emptySet:document.getElementById('profile-appversion-state').value,emptyValue:document.getElementById('profile-appversion').value};", "args": []})
            assert editor_state == {"deleted": "hide", "emptySet": "set", "emptyValue": ""}, editor_state
            command("execute/sync", {"script": "document.getElementById('profile-save').click();", "args": []})
            saved = wait_js("document.getElementById('status').textContent.includes('Saved Ray editor preservation')", "save edited profile")
            assert "error" not in saved, saved
            saved_state = identity_state()
            editor_profile = next(p for p in saved_state["configuration"]["profiles"] if p["id"] == "ray-editor-preservation")
            assert editor_profile.get("badge") == "Preserved badge", editor_profile
            assert editor_profile.get("navigator", {}).get("productSub") is None, editor_profile
            assert editor_profile.get("navigator", {}).get("appVersion") == "", editor_profile
            assert editor_profile.get("clientHints", {}).get("architecture") == "x86" and editor_profile["clientHints"].get("bitness") == "64", editor_profile
            assert editor_profile["clientHints"].get("wow64") is False and editor_profile["clientHints"].get("formFactors") == ["Desktop"], editor_profile
            assert saved_state["configuration"].get("siteRules") == original.get("siteRules"), saved_state
            command("execute/sync", {"script": "const row=Array.from(document.querySelectorAll('#profiles tr')).find(row=>row.textContent.includes('Ray editor preservation')); row.querySelector('button').click(); const mode=document.getElementById('profile-mode'); mode.value='native'; mode.dispatchEvent(new Event('change',{bubbles:true}));", "args": []})
            native_draft = command("execute/sync", {"script": "return {native:Array.from(document.getElementById('profile-mode').options).some(option=>option.value==='native'),states:Array.from(document.querySelectorAll('[id$=\"-state\"]')).map(select=>select.value),note:document.getElementById('profile-mode-note').textContent};", "args": []})
            assert native_draft["native"] and all(state == "default" for state in native_draft["states"]) and "cleared from this draft" in native_draft["note"], native_draft
            command("execute/sync", {"script": "document.getElementById('profile-cancel').click();", "args": []})

            command("execute/sync", {"script": f"""
                const select=document.getElementById('default-profile');
                select.value={json.dumps('profile:' + imported_profile['id'])}; select.dispatchEvent(new Event('change',{{bubbles:true}}));
            """, "args": []})
            selected = wait_js("document.getElementById('status').textContent.includes('Default identity saved')", "select imported profile")
            assert "error" not in selected, selected
            selected_state = identity_state()
            assert selected_state["revision"] > appended["revision"], selected_state
            command("url", {"url": base_url + "/identity-check"})
            with lock:
                check = [record for record in requests if record["path"] == "/identity-check"]
            assert len(check) == 1 and check[0]["ua"] == imported_profile["userAgent"], check
            assert command("execute/sync", {"script": "return {ua:navigator.userAgent,platform:navigator.platform,productSub:'productSub' in navigator,buildID:'buildID' in navigator,uaData:'userAgentData' in navigator};", "args": []}) == {"ua": "Ray-JS/9.1", "platform": "RayOS", "productSub": False, "buildID": False, "uaData": False}

            # An invalid backup and an attempted stale revision cannot replace or erase the appended policy.
            command("url", {"url": "about:identity"})
            ready = wait_js("!document.getElementById('identity-controls').disabled", "return to identity UI")
            assert "error" not in ready, ready
            command("execute/sync", {"script": "document.getElementById('transfer').value='[]'; document.getElementById('transfer').dispatchEvent(new Event('input',{bubbles:true})); document.getElementById('ray-import-preview').click();", "args": []})
            rejected = wait_js("document.getElementById('status').classList.contains('error')", "invalid root rejection")
            assert "error" not in rejected, rejected
            unchanged = identity_state()
            assert unchanged["revision"] == selected_state["revision"]
            assert any(p.get("userAgent") == "Ray-Browser/9.1" for p in unchanged["configuration"]["profiles"]), unchanged
            stale_result = command("execute/async", {"script": f"""
                const done=arguments[0], id=238402;
                const receive=e=>{{if(e.detail.name!=='identityError'||e.detail.data.requestId!==id)return;document.removeEventListener('WebUIMessage',receive);done(e.detail.data);}};
                document.addEventListener('WebUIMessage',receive);
                ladybird.sendMessage('applyRayIdentityImport',{{requestId:id,json:{json.dumps(source)},expectedRevision:{initial['revision']}}});
            """, "args": []})
            assert stale_result["operation"] == "Ray import" and "changed after preview" in stale_result["message"], stale_result
            after_stale = identity_state()
            assert after_stale["revision"] == selected_state["revision"] and after_stale["configuration"] == unchanged["configuration"], after_stale
            with lock:
                assert not [record for record in requests if record["path"] == "/must-not-fetch"], requests

            # Full Ray backup settings are a distinct reviewed action from persona-only append.
            backup_source = {"ua": "Backup-UA/4", "mode": "custom", "blacklist": ["ads.example"], "whitelist": [], "protected": ["/locked/"], "custom": {"shop.example": ["Shop-UA/2"]}, "remote-address": "https://remote.invalid/config", "managed": {"mode": "blacklist"}}
            command("execute/sync", {"script": f"document.getElementById('transfer').value={json.dumps(json.dumps(backup_source))}; document.getElementById('transfer').dispatchEvent(new Event('input',{{bubbles:true}})); document.getElementById('ray-settings-preview').click();", "args": []})
            preview_ready = wait_js("document.getElementById('ray-settings-preview-result').textContent.includes('custom selection')", "Ray settings preview")
            assert "error" not in preview_ready, preview_ready
            preview_text = command("execute/sync", {"script": "return document.getElementById('ray-settings-preview-result').textContent;", "args": []})
            assert "remote-address" in preview_text and "preferences" in preview_text and "stable per session" in preview_text, preview_text
            assert "ads.example" in preview_text and "shop.example" in preview_text and "Backup-UA/4" in preview_text and "Shop-UA/2" in preview_text, preview_text
            assert command("execute/sync", {"script": "return document.getElementById('ray-settings-apply').disabled;", "args": []}) is False
            command("execute/sync", {"script": "document.getElementById('ray-settings-apply').click();", "args": []})
            backup_applied = wait_js("document.getElementById('status').textContent.includes('Applied the reviewed supported Ray settings')", "apply Ray settings")
            assert "error" not in backup_applied, backup_applied
            backup_state = identity_state()
            assert backup_state["configuration"]["selectorMode"] == "custom", backup_state
            assert backup_state["configuration"]["blacklistHosts"] == ["ads.example"], backup_state
            assert backup_state["configuration"]["protectedUrlKeywords"] == ["/locked/"], backup_state
            assert backup_state["configuration"].get("siteRules") == unchanged["configuration"].get("siteRules"), backup_state
            command("execute/sync", {"script": "document.getElementById('ray-supported-export').click();", "args": []})
            exported = wait_js("document.getElementById('ray-supported-export-result').textContent.includes('Exported')", "Ray supported export")
            assert "error" not in exported, exported
            ray_export = command("execute/sync", {"script": "return JSON.parse(document.getElementById('transfer').value);", "args": []})
            assert ray_export["mode"] == "custom" and ray_export["blacklist"] == ["ads.example"] and "custom" in ray_export, ray_export

            helpers["request"](port, "DELETE", f"/session/{session}")
            session = None
            process.terminate()
            process.wait(timeout=10)
            process = start_driver()
            session = helpers["create_session"](port)
            command("url", {"url": "about:identity"})
            persisted = wait_js("!document.getElementById('identity-controls').disabled && Array.from(document.querySelectorAll('#profiles tr')).some(row=>row.textContent.includes('Ray-Browser/9.1'))", "restart retention")
            assert "error" not in persisted, persisted
            state = identity_state()
            assert any(p.get("userAgent") == "Ray-Browser/9.1" and p.get("navigator", {}).get("platform") == "RayOS" for p in state["configuration"]["profiles"]), state
            print("PASS: Ray persona append, settings preview/CAS apply, supported export, unapplied metadata, and restart retention")
        finally:
            if session is not None:
                try:
                    helpers["request"](port, "DELETE", f"/session/{session}")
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
    parser = argparse.ArgumentParser(description="Check bounded Ray persona import")
    parser.add_argument("webdriver", type=Path)
    run_test(str(parser.parse_args().webdriver))


if __name__ == "__main__":
    main()
