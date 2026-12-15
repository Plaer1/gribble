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
    with tempfile.TemporaryDirectory() as directory:
        process, port = helpers["launch_webdriver"](
            webdriver_binary,
            "--headless",
            "--profile-path",
            directory,
        )
        session = None
        try:
            session = helpers["create_session"](port)

            def command(path, body):
                status, payload, response_body = helpers["request"](
                    port, "POST", f"/session/{session}/{path}", body
                )
                assert status == 200, response_body
                return payload["value"]

            command("url", {"url": "about:settings#appearance"})
            ready = command(
                "execute/async",
                {
                    "script": """
                    const done = arguments[0];
                    const check = () => {
                        const range = document.querySelector('#chrome-roundness-range');
                        const number = document.querySelector('#chrome-roundness');
                        if (range && number && number.value !== '') return done();
                        setTimeout(check, 20);
                    };
                    check();
                """,
                    "args": [],
                },
            )
            assert ready is None

            def change_appearance(data):
                return command(
                    "execute/async",
                    {
                        "script": """
                        const [data, done] = arguments;
                        const listener = event => {
                            if (event.detail.name !== 'loadSettings' || !event.detail.data.appearance) return;
                            if (!Object.entries(data).every(([key, value]) => event.detail.data.appearance[key] === value)) return;
                            document.removeEventListener('WebUIMessage', listener);
                            done(event.detail.data.appearance);
                        };
                        document.addEventListener('WebUIMessage', listener);
                        ladybird.sendMessage('setAppearance', data);
                    """,
                        "args": [data],
                    },
                )

            assert command("execute/sync", {
                "script": "return document.querySelector('#chrome-roundness-range').disabled;",
                "args": [],
            }), "Theme default should disable the hardness slider"
            seeded = change_appearance({"showBookmarksBar": "always", "specifyEdgeHardness": True})
            assert seeded["showBookmarksBar"] == "always", seeded

            coalesced = command(
                "execute/async",
                {
                    "script": """
                    const done = arguments[0];
                    const range = document.querySelector('#chrome-roundness-range');
                    const number = document.querySelector('#chrome-roundness');
                    const replyValues = [];
                    let latest = null;
                    let settleTimer = null;
                    const finish = timedOut => {
                        document.removeEventListener('WebUIMessage', onMessage);
                        clearTimeout(settleTimer);
                        clearTimeout(deadline);
                        done({ timedOut, replyValues, latest, paired: number.value });
                    };
                    const onMessage = event => {
                        if (event.detail.name !== 'loadSettings' || !event.detail.data.appearance) return;
                        const appearance = event.detail.data.appearance;
                        replyValues.push(appearance.chromeRoundness);
                        latest = appearance;
                        clearTimeout(settleTimer);
                        settleTimer = setTimeout(() => finish(false), 180);
                    };
                    document.addEventListener('WebUIMessage', onMessage);
                    const deadline = setTimeout(() => finish(true), 1800);
                    for (const value of ['18', '53', '97']) {
                        range.value = value;
                        range.dispatchEvent(new Event('input', { bubbles: true }));
                    }
                """,
                    "args": [],
                },
            )
            assert not coalesced["timedOut"] and coalesced["replyValues"] == [97], coalesced
            assert coalesced["latest"]["chromeRoundness"] == 97 and coalesced["paired"] == "97", coalesced
            assert coalesced["latest"]["showBookmarksBar"] == "always", coalesced

            overlap = command(
                "execute/async",
                {
                    "script": """
                    const done = arguments[0];
                    const range = document.querySelector('#chrome-roundness-range');
                    const number = document.querySelector('#chrome-roundness');
                    let receivedOlderReply = false;
                    const finish = (timedOut, latest) => {
                        document.removeEventListener('WebUIMessage', onMessage);
                        clearTimeout(deadline);
                        done({ timedOut, receivedOlderReply, latest, paired: number.value });
                    };
                    const onMessage = event => {
                        if (event.detail.name !== 'loadSettings' || !event.detail.data.appearance) return;
                        const appearance = event.detail.data.appearance;
                        if (appearance.chromeRoundness === 40) {
                            receivedOlderReply = true;
                            return;
                        }
                        if (appearance.chromeRoundness === 80) finish(false, appearance);
                    };
                    document.addEventListener('WebUIMessage', onMessage);
                    const deadline = setTimeout(() => finish(true, null), 1800);
                    ladybird.sendMessage('setAppearance', { chromeRoundness: 40 });
                    range.value = '80';
                    range.dispatchEvent(new Event('input', { bubbles: true }));
                """,
                    "args": [],
                },
            )
            assert not overlap["timedOut"] and overlap["receivedOlderReply"], overlap
            assert overlap["latest"]["chromeRoundness"] == 80 and overlap["paired"] == "80", overlap
            assert overlap["latest"]["showBookmarksBar"] == "always", overlap
            disabled = change_appearance({"specifyEdgeHardness": False})
            assert disabled["chromeRoundness"] == 80, disabled
            assert command("execute/sync", {
                "script": "return document.querySelector('#chrome-roundness-range').disabled;",
                "args": [],
            }), "Disabling the override should disable the slider"
            enabled = change_appearance({"specifyEdgeHardness": True})
            assert enabled["chromeRoundness"] == 80, enabled

            command("url", {"url": "about:newtab"})
            dashboard_ready = command(
                "execute/async",
                {
                    "script": "const done=arguments[0];const poll=()=>document.querySelector('.favorite-quick-add')&&document.querySelector('.dashboard-customize')?done():setTimeout(poll,20);poll();",
                    "args": [],
                },
            )
            assert dashboard_ready is None

            def verify_live_dashboard_roundness(value):
                return command(
                    "execute/async",
                    {
                        "script": """
                        const [value, done] = arguments;
                        document.documentElement.style.setProperty('--browser-ui-card-radius', value === 0 ? '0px' : '24px');
                        document.documentElement.style.setProperty('--browser-ui-control-radius', value === 0 ? '0px' : '14px');
                        const started = Date.now();
                        const poll = () => {
                            const card = document.querySelector('.dashboard-customize');
                            const add = document.querySelector('.favorite-quick-add');
                            const cardRadius = parseFloat(window.getComputedStyle(card).borderTopLeftRadius);
                            const addRadius = parseFloat(window.getComputedStyle(add).borderTopLeftRadius);
                            const matched = value === 0 ? cardRadius === 0 && addRadius === 0 : cardRadius > 0 && addRadius > 0;
                            if (matched) return done({ cardRadius, addRadius });
                            if (Date.now() - started > 3000) return done({ timedOut: true, cardRadius, addRadius });
                            setTimeout(poll, 20);
                        };
                        poll();
                        """,
                        "args": [value],
                    },
                )

            square = verify_live_dashboard_roundness(0)
            rounded = verify_live_dashboard_roundness(100)
            assert square.get("cardRadius") == 0 and square.get("addRadius") == 0, square
            assert rounded.get("cardRadius", 0) > 0 and rounded.get("addRadius", 0) > 0, rounded
            print("PASS: range setting persists; new-tab cards and controls follow live radius tokens")
        finally:
            try:
                if session is not None:
                    helpers["request"](port, "DELETE", f"/session/{session}")
            finally:
                process.terminate()
                try:
                    process.wait(timeout=5)
                except subprocess.TimeoutExpired:
                    process.kill()
                    process.wait()


def main():
    parser = argparse.ArgumentParser()
    parser.add_argument("webdriver_binary")
    run_test(parser.parse_args().webdriver_binary)


if __name__ == "__main__":
    main()
