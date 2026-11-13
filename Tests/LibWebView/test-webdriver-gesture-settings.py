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
                                sequence: document.querySelector("#gesture-preview-path")?.dataset.sequence,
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
            catalog_loaded = wait_for("document.querySelector('#gesture-command-list [data-command-id=\"COMMAND_PAGE_BACK\"]')")
            assert catalog_loaded.get("result"), f"Native browser command catalog did not load: {catalog_loaded}"
            catalog_surface = script("""
                const search = document.querySelector('#gesture-command-search');
                const pad = document.querySelector('#gesture-record-pad');
                const resultsFor = value => {
                    search.value = value;
                    search.dispatchEvent(new Event('input', {bubbles: true}));
                    return [...document.querySelectorAll('#gesture-command-list [data-command-id]')].map(row => row.dataset.commandId);
                };
                const filtered = resultsFor('closed tab');
                const naturalMultiword = resultsFor('new tab');
                const stableId = resultsFor('COMMAND_NEW_TAB');
                search.value = '';
                search.dispatchEvent(new Event('input', {bubbles: true}));
                return {
                    filtered,
                    naturalMultiword,
                    stableId,
                    hasMouseButtons: !!document.querySelector('#gesture-mouse-left') && !!document.querySelector('#gesture-mouse-right'),
                    safePad: pad.getAttribute('aria-label').includes('Press Escape to cancel') && document.querySelector('#gesture-recorder-title').textContent === 'Record a path',
                    rightButton: document.querySelector('#gesture-mouse-right').getAttribute('aria-pressed'),
                };
            """)
            assert "COMMAND_TAB_REOPEN_RECENTLY_CLOSED" in catalog_surface["filtered"] and "COMMAND_PAGE_BACK" not in catalog_surface["filtered"], catalog_surface
            assert "COMMAND_NEW_TAB" in catalog_surface["naturalMultiword"] and "COMMAND_NEW_TAB" in catalog_surface["stableId"], catalog_surface
            assert catalog_surface["hasMouseButtons"] and catalog_surface["safePad"] and catalog_surface["rightButton"] == "true", catalog_surface
            initial = script("""
                return {
                    enabled: document.querySelector('#gesture-enabled').checked,
                    threshold: Number(document.querySelector('#gesture-threshold').value),
                    sequence: document.querySelector("#gesture-preview-path").dataset.sequence,
                    applyDisabled: document.querySelector('#gesture-apply').disabled,
                };
            """)
            assert initial == {"enabled": True, "threshold": 20, "sequence": "L", "applyDisabled": True}, initial

            recorder_guards = script("""
                const exportConfig = () => {
                    document.querySelector('#gesture-export').click();
                    return JSON.parse(document.querySelector('#gesture-json').value);
                };
                const before = exportConfig();
                document.querySelector('#gesture-record-open').click();
                document.querySelector('#gesture-mapping-remove').click();
                const afterRemove = exportConfig();
                const removeWasRolledBack = JSON.stringify(before) === JSON.stringify(afterRemove)
                    && document.querySelector('#gesture-record-pad').dataset.armed === 'false';
                document.querySelector('#gesture-record-open').click();
                const imported = {...before, enabled: false};
                document.querySelector('#gesture-json').value = JSON.stringify(imported);
                document.querySelector('#gesture-import').click();
                const afterImportAttempt = exportConfig();
                const importWasCancelled = JSON.stringify(before) === JSON.stringify(afterImportAttempt)
                    && document.querySelector('#gesture-record-pad').dataset.armed === 'false';
                document.querySelector('#gesture-record-open').click();
                document.querySelector('#gesture-reset-all').click();
                const afterResetAttempt = exportConfig();
                const resetWasCancelled = JSON.stringify(before) === JSON.stringify(afterResetAttempt)
                    && document.querySelector('#gesture-record-pad').dataset.armed === 'false'
                    && !document.querySelector('#gesture-reset-dialog').open;
                document.querySelector('#gesture-add-binding').click();
                const enabled = document.querySelector('#gesture-enabled');
                enabled.checked = false;
                enabled.dispatchEvent(new Event('change', {bubbles: true}));
                const afterBasicEdit = exportConfig();
                return {
                    removeWasRolledBack,
                    importWasCancelled,
                    resetWasCancelled,
                    basicEditWasCancelled: JSON.stringify(before) === JSON.stringify(afterBasicEdit)
                        && enabled.checked === true
                        && document.querySelector('#gesture-apply').disabled
                        && document.querySelector('#gesture-record-pad').dataset.armed === 'false',
                };
            """)
            assert recorder_guards == {"removeWasRolledBack": True, "importWasCancelled": True, "resetWasCancelled": True, "basicEditWasCancelled": True}, recorder_guards

            script("""
                const enabled = document.querySelector('#gesture-enabled');
                enabled.checked = false;
                enabled.dispatchEvent(new Event('change', {bubbles: true}));
                const threshold = document.querySelector('#gesture-threshold');
                threshold.value = '37';
                threshold.dispatchEvent(new Event('change', {bubbles: true}));
                document.querySelector('#gesture-export').click();
                const json = document.querySelector('#gesture-json');
                const config = JSON.parse(json.value);
                config.bindings[0].sequence = 'LU';
                config.bindings.push({trigger: 'stroke', sequence: 'UU', overLink: false, command: 'COMMAND_REMOVED_FIXTURE'});
                json.value = JSON.stringify(config);
                document.querySelector('#gesture-import').click();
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
            apply_during_recording = command(
                "execute/async",
                {
                    "script": """
                    const done = arguments[0];
                    const listener = event => {
                        if (event.detail.name !== 'gestureSettingsResult') return;
                        document.removeEventListener('WebUIMessage', listener);
                        setTimeout(() => done({
                            result: event.detail.data,
                            threshold: Number(document.querySelector('#gesture-threshold').value),
                            recordingClosed: document.querySelector('#gesture-record-pad').dataset.armed === 'false'
                                && document.querySelector('#gesture-record-cancel').disabled,
                            status: document.querySelector('#gesture-status').textContent,
                        }), 0);
                    };
                    document.addEventListener('WebUIMessage', listener);
                    const threshold = document.querySelector('#gesture-threshold');
                    threshold.value = '38';
                    threshold.dispatchEvent(new Event('change', {bubbles: true}));
                    document.querySelector('#gesture-apply').click();
                    document.querySelector('#gesture-record-open').click();
                    """,
                    "args": [],
                },
            )
            assert apply_during_recording["result"]["success"] is True and apply_during_recording["result"]["revision"] == 2, apply_during_recording
            assert apply_during_recording["threshold"] == 38 and apply_during_recording["recordingClosed"], apply_during_recording
            assert "recording was cancelled" in apply_during_recording["status"], apply_during_recording
            refresh_result = command(
                "execute/async",
                {
                    "script": """
                    const done = arguments[0];
                    const firstBindingSequence = document.querySelector('#gesture-binding-command');
                    const statusBeforeRefresh = document.querySelector('#gesture-status').textContent;
                    const listener = event => {
                        if (event.detail.name !== 'loadSettings' || !Object.hasOwn(event.detail.data, 'gestures')) return;
                        document.removeEventListener('WebUIMessage', listener);
                        setTimeout(() => done({
                            hasGestures: Object.hasOwn(event.detail.data, 'gestures'),
                            status: document.querySelector('#gesture-status').textContent,
                            statusBeforeRefresh,
                            sameControl: firstBindingSequence === document.querySelector('#gesture-binding-command'),
                        }), 0);
                    };
                    document.addEventListener('WebUIMessage', listener);
                    ladybird.sendMessage('loadCurrentSettings');
                    """,
                    "args": [],
                },
            )
            assert refresh_result["hasGestures"], refresh_result
            expected_status = "Settings response received; the active recording was cancelled. Start it again if needed."
            assert refresh_result["statusBeforeRefresh"] == expected_status, refresh_result
            assert refresh_result["status"] == expected_status, refresh_result
            assert refresh_result["sameControl"], "An identical settings broadcast rerendered the binding control"
            edited = script("""
                return {
                    enabled: document.querySelector('#gesture-enabled').checked,
                    threshold: Number(document.querySelector('#gesture-threshold').value),
                    sequence: document.querySelector("#gesture-preview-path").dataset.sequence,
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
            assert export_result["status"] == "JSON copied into the Advanced field. Copy it to save a file.", export_result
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
                    sequence: document.querySelector("#gesture-preview-path").dataset.sequence,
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
            unavailable_command = script("""
                const row = [...document.querySelectorAll('#gesture-binding-list [role=option]')]
                    .find(option => option.textContent.includes('COMMAND_REMOVED_FIXTURE'));
                row?.click();
                const unavailable = [...document.querySelector('#gesture-binding-command').options]
                    .find(option => option.value === 'COMMAND_REMOVED_FIXTURE');
                const result = {visible: !!row, label: row?.textContent, retainedDisabled: !!unavailable && unavailable.disabled};
                document.querySelector('#gesture-binding-list [role=option]')?.click();
                return result;
            """)
            assert unavailable_command["visible"] and "Unavailable command" in unavailable_command["label"] and unavailable_command["retainedDisabled"], unavailable_command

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
            assert saved_before_import_apply["threshold"] == 38, saved_before_import_apply
            assert saved_before_import_apply["bindings"][0]["sequence"] == "LU", saved_before_import_apply

            malformed_import = script("""
                const input = document.querySelector('#gesture-json');
                input.value = '{ malformed';
                document.querySelector('#gesture-import').click();
                return {
                    enabled: document.querySelector('#gesture-enabled').checked,
                    threshold: Number(document.querySelector('#gesture-threshold').value),
                    sequence: document.querySelector("#gesture-preview-path").dataset.sequence,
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
            assert imported_apply["revision"] == 3, imported_apply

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
                    sequence: document.querySelector("#gesture-preview-path").dataset.sequence,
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
                    document.querySelector('#gesture-reset-all').click();
                    document.querySelector('#gesture-reset-confirm').click();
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
                    sequence: document.querySelector("#gesture-preview-path").dataset.sequence,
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
