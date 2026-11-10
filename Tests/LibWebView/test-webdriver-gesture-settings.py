#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

import argparse
import runpy
import subprocess
import tempfile
from pathlib import Path

helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-delete-session.py")))


def run_test(webdriver_binary):
    with tempfile.TemporaryDirectory(prefix="ladybird-gestures-") as directory:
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

            def script(source, *args):
                return command("execute/sync", {"script": source, "args": list(args)})

            def wait_for(expression):
                return command(
                    "execute/async",
                    {
                        "script": """
                        const [predicate, done] = arguments;
                        const started = Date.now();
                        const poll = () => {
                            let result;
                            try { result = (new Function(`return (${predicate})`))(); }
                            catch (error) { return done({error: String(error)}); }
                            if (result) return done({result});
                            if (Date.now() - started > 15000) return done({
                                timeout: true,
                                href: location.href,
                                status: document.querySelector('#gesture-status')?.textContent,
                                applyDisabled: document.querySelector('#gesture-apply')?.disabled,
                                enabled: document.querySelector('#gesture-enabled')?.checked,
                                threshold: document.querySelector('#gesture-threshold')?.value,
                                sequence: document.querySelector('[aria-label="Binding 1 sequence"]')?.value,
                            });
                            setTimeout(poll, 50);
                        };
                        poll();
                        """,
                        "args": [expression],
                    },
                )

            command("timeouts", {"script": 20000})
            command("url", {"url": "about:settings#gestures"})
            loaded = wait_for("document.querySelector('#gesture-threshold') && document.querySelector('#gesture-status').textContent === 'Gesture settings loaded.'")
            assert loaded.get("result"), f"Gesture settings did not load: {loaded}"
            initial = script("""
                return {
                    enabled: document.querySelector('#gesture-enabled').checked,
                    threshold: Number(document.querySelector('#gesture-threshold').value),
                    sequence: document.querySelector('[aria-label="Binding 1 sequence"]').value,
                    applyDisabled: document.querySelector('#gesture-apply').disabled,
                };
            """)
            assert initial == {"enabled": True, "threshold": 20, "sequence": "L", "applyDisabled": True}, initial

            script("""
                const enabled = document.querySelector('#gesture-enabled');
                enabled.checked = false;
                enabled.dispatchEvent(new Event('change', {bubbles: true}));
                const threshold = document.querySelector('#gesture-threshold');
                threshold.value = '37';
                threshold.dispatchEvent(new Event('change', {bubbles: true}));
                const sequence = document.querySelector('[aria-label="Binding 1 sequence"]');
                sequence.value = 'LU';
                sequence.dispatchEvent(new Event('change', {bubbles: true}));
            """)
            applied = command(
                "execute/async",
                {
                    "script": """
                    const done = arguments[0];
                    const listener = event => {
                        if (event.detail.name !== 'gestureSettingsResult') return;
                        document.removeEventListener('WebUIMessage', listener);
                        setTimeout(() => done(event.detail.data), 0);
                    };
                    document.addEventListener('WebUIMessage', listener);
                    document.querySelector('#gesture-apply').click();
                    """,
                    "args": [],
                },
            )
            assert applied["success"] is True, f"Edited gesture settings were rejected: {applied}"
            assert applied["revision"] == 1, f"Apply acknowledgement did not match this page's revision: {applied}"
            applied_status = script("return document.querySelector('#gesture-status').textContent")
            assert applied_status == "Gesture settings applied.", applied_status
            refresh_result = command(
                "execute/async",
                {
                    "script": """
                    const done = arguments[0];
                    const firstBindingSequence = document.querySelector('[aria-label="Binding 1 sequence"]');
                    const statusBeforeRefresh = document.querySelector('#gesture-status').textContent;
                    const listener = event => {
                        if (event.detail.name !== 'loadSettings' || !Object.hasOwn(event.detail.data, 'gestures')) return;
                        document.removeEventListener('WebUIMessage', listener);
                        setTimeout(() => done({
                            hasGestures: Object.hasOwn(event.detail.data, 'gestures'),
                            status: document.querySelector('#gesture-status').textContent,
                            statusBeforeRefresh,
                            sameControl: firstBindingSequence === document.querySelector('[aria-label="Binding 1 sequence"]'),
                        }), 0);
                    };
                    document.addEventListener('WebUIMessage', listener);
                    ladybird.sendMessage('loadCurrentSettings');
                    """,
                    "args": [],
                },
            )
            assert refresh_result["hasGestures"], refresh_result
            assert refresh_result["statusBeforeRefresh"] == "Gesture settings applied.", refresh_result
            assert refresh_result["status"] == "Gesture settings applied.", refresh_result
            assert refresh_result["sameControl"], "An identical settings broadcast rerendered the binding control"
            edited = script("""
                return {
                    enabled: document.querySelector('#gesture-enabled').checked,
                    threshold: Number(document.querySelector('#gesture-threshold').value),
                    sequence: document.querySelector('[aria-label="Binding 1 sequence"]').value,
                };
            """)
            assert edited == {"enabled": False, "threshold": 37, "sequence": "LU"}, edited

            export_result = script("""
                document.querySelector('#gesture-export').click();
                return {
                    status: document.querySelector('#gesture-status').textContent,
                    config: JSON.parse(document.querySelector('#gesture-json').value),
                };
            """)
            assert export_result["status"] == "Exported JSON to the text field. Copy it to save a file.", export_result
            assert export_result["config"]["enabled"] is False, export_result
            assert export_result["config"]["threshold"] == 37, export_result
            assert export_result["config"]["bindings"][0]["sequence"] == "LU", export_result

            imported_config = {**export_result["config"], "enabled": True, "threshold": 43}
            imported_draft = script("""
                const config = arguments[0];
                const input = document.querySelector('#gesture-json');
                input.value = JSON.stringify(config);
                document.querySelector('#gesture-import').click();
                return {
                    enabled: document.querySelector('#gesture-enabled').checked,
                    threshold: Number(document.querySelector('#gesture-threshold').value),
                    sequence: document.querySelector('[aria-label="Binding 1 sequence"]').value,
                    status: document.querySelector('#gesture-status').textContent,
                    applyDisabled: document.querySelector('#gesture-apply').disabled,
                };
            """, imported_config)
            assert imported_draft == {
                "enabled": True,
                "threshold": 43,
                "sequence": "LU",
                "status": "Imported to the draft. Select Apply to save.",
                "applyDisabled": False,
            }, imported_draft

            saved_before_import_apply = command(
                "execute/async",
                {
                    "script": """
                    const done = arguments[0];
                    const listener = event => {
                        if (event.detail.name !== 'loadSettings' || !Object.hasOwn(event.detail.data, 'gestures')) return;
                        document.removeEventListener('WebUIMessage', listener);
                        done(event.detail.data.gestures);
                    };
                    document.addEventListener('WebUIMessage', listener);
                    ladybird.sendMessage('loadCurrentSettings');
                    """,
                    "args": [],
                },
            )
            assert saved_before_import_apply["enabled"] is False, saved_before_import_apply
            assert saved_before_import_apply["threshold"] == 37, saved_before_import_apply
            assert saved_before_import_apply["bindings"][0]["sequence"] == "LU", saved_before_import_apply

            malformed_import = script("""
                const input = document.querySelector('#gesture-json');
                input.value = '{ malformed';
                document.querySelector('#gesture-import').click();
                return {
                    enabled: document.querySelector('#gesture-enabled').checked,
                    threshold: Number(document.querySelector('#gesture-threshold').value),
                    sequence: document.querySelector('[aria-label="Binding 1 sequence"]').value,
                    status: document.querySelector('#gesture-status').textContent,
                    applyDisabled: document.querySelector('#gesture-apply').disabled,
                };
            """)
            assert malformed_import == {
                "enabled": True,
                "threshold": 43,
                "sequence": "LU",
                "status": "Could not parse gesture settings JSON.",
                "applyDisabled": False,
            }, malformed_import

            imported_apply = command(
                "execute/async",
                {
                    "script": """
                    const done = arguments[0];
                    const listener = event => {
                        if (event.detail.name !== 'gestureSettingsResult') return;
                        document.removeEventListener('WebUIMessage', listener);
                        setTimeout(() => done(event.detail.data), 0);
                    };
                    document.addEventListener('WebUIMessage', listener);
                    document.querySelector('#gesture-apply').click();
                    """,
                    "args": [],
                },
            )
            assert imported_apply["success"] is True, imported_apply
            assert imported_apply["revision"] == 2, imported_apply

            invalid_result = command(
                "execute/async",
                {
                    "script": """
                    const done = arguments[0];
                    const listener = event => {
                        if (event.detail.name !== 'gestureSettingsResult') return;
                        document.removeEventListener('WebUIMessage', listener);
                        setTimeout(() => done(event.detail.data), 0);
                    };
                    document.addEventListener('WebUIMessage', listener);
                    ladybird.sendMessage('setGestureSettings', {
                        revision: 90001,
                        settings: {
                            version: 1, enabled: true, rightButtonEnabled: true,
                            altLeftEnabled: false, rockerEnabled: true, threshold: 0,
                            timeoutMs: 10000, bindings: [],
                        },
                    });
                    """,
                    "args": [],
                },
            )
            assert invalid_result["success"] is False, invalid_result
            assert "invalid" in invalid_result["message"].lower(), invalid_result

            command("url", {"url": "about:blank"})
            command("url", {"url": "about:settings#gestures"})
            restored = wait_for("document.querySelector('#gesture-status').textContent === 'Gesture settings loaded.'")
            assert restored.get("result"), f"Gesture settings did not reload: {restored}"
            persisted = script("""
                return {
                    enabled: document.querySelector('#gesture-enabled').checked,
                    threshold: Number(document.querySelector('#gesture-threshold').value),
                    sequence: document.querySelector('[aria-label="Binding 1 sequence"]').value,
                };
            """)
            imported_expected = {"enabled": True, "threshold": 43, "sequence": "LU"}
            assert persisted == imported_expected, f"Invalid config changed saved gesture settings: {persisted}"

            reset = command(
                "execute/async",
                {
                    "script": """
                    const done = arguments[0];
                    const listener = event => {
                        if (event.detail.name !== 'gestureSettingsResult') return;
                        document.removeEventListener('WebUIMessage', listener);
                        done(event.detail.data);
                    };
                    document.addEventListener('WebUIMessage', listener);
                    document.querySelector('#gesture-reset').click();
                    document.querySelector('#gesture-apply').click();
                    """,
                    "args": [],
                },
            )
            assert reset["success"] is True, f"Default gesture settings were rejected: {reset}"
            assert reset["revision"] == 1, f"Reset acknowledgement did not match the page revision: {reset}"
            default_state = script("""
                return {
                    enabled: document.querySelector('#gesture-enabled').checked,
                    threshold: Number(document.querySelector('#gesture-threshold').value),
                    sequence: document.querySelector('[aria-label="Binding 1 sequence"]').value,
                };
            """)
            assert default_state == {"enabled": True, "threshold": 20, "sequence": "L"}, default_state

            command("url", {"url": "about:blank"})
            command("url", {"url": "about:settings#gestures"})
            reloaded_defaults = wait_for("document.querySelector('#gesture-status').textContent === 'Gesture settings loaded.'")
            assert reloaded_defaults.get("result"), f"Reset gesture settings did not reload: {reloaded_defaults}"
            assert script("return document.querySelector('#gesture-enabled').checked && Number(document.querySelector('#gesture-threshold').value) === 20"), "Reset defaults were not persisted"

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
        if process.returncode not in (0, -15):
            raise RuntimeError(f"WebDriver exited with status {process.returncode}")


def main():
    parser = argparse.ArgumentParser(description="Exercise gesture settings persistence in a fresh headless Ladybird profile")
    parser.add_argument("webdriver_binary")
    args = parser.parse_args()
    run_test(args.webdriver_binary)


if __name__ == "__main__":
    main()
