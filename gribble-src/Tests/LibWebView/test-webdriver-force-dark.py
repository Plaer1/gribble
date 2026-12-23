#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

import base64
import http.server
import json
import runpy
import struct
import subprocess
import sys
import tempfile
import threading
import time
import zlib

from pathlib import Path

helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-delete-session.py")))


class Handler(http.server.BaseHTTPRequestHandler):
    def do_GET(self):
        if self.path == "/favicon.ico":
            self.send_error(404)
            return
        self.send_response(200)
        self.send_header("Content-Type", "text/html")
        self.send_header("Cache-Control", "no-store")
        self.end_headers()
        if self.path == "/naturally-dark":
            self.wfile.write(
                b'<!doctype html><meta name="color-scheme" content="dark">'
                b'<style>html,body { background: #14171c; color: #eeeeee }</style><body>Dark page'
            )
            return
        if self.path == "/frame":
            self.wfile.write(b"<!doctype html><body style='background: white'>")
            return
        # The second iframe is from the other host, so it is cross-site and loads in a process of its own.
        host, port = self.headers["Host"].rsplit(":", 1)
        other_host = "localhost" if host == "127.0.0.1" else "127.0.0.1"
        self.wfile.write(
            b"<!doctype html><title>Force-dark test</title><body style='background: white'>"
            b"<script>window.initialDark = matchMedia('(prefers-color-scheme: dark)').matches;</script>"
            b"<iframe srcdoc=\"<body style='background:white'>\" style='position:absolute;left:100px;top:100px;border:0'></iframe>"
            + f"<iframe src='http://{other_host}:{port}/frame' style='position:absolute;left:400px;top:100px;border:0'></iframe>".encode()
        )

    def log_message(self, format, *args):
        pass


def png_pixel(png, x, y):
    assert png[:8] == b"\x89PNG\r\n\x1a\n" and png[12:16] == b"IHDR", "Screenshot is not a PNG"
    width, _, bit_depth, color_type, _, _, interlace = struct.unpack(">IIBBBBB", png[16:29])
    assert bit_depth == 8 and color_type in (2, 6) and interlace == 0, "Unsupported PNG format"
    channels = 4 if color_type == 6 else 3
    offset = 8
    data = b""
    while offset < len(png):
        (length,) = struct.unpack(">I", png[offset : offset + 4])
        if png[offset + 4 : offset + 8] == b"IDAT":
            data += png[offset + 8 : offset + 8 + length]
        offset += 12 + length
    raw = zlib.decompress(data)
    stride = width * channels
    previous = bytearray(stride)
    for row in range(y + 1):
        filter_type = raw[row * (stride + 1)]
        line = bytearray(raw[row * (stride + 1) + 1 : (row + 1) * (stride + 1)])
        for i in range(stride):
            left = line[i - channels] if i >= channels else 0
            up = previous[i]
            up_left = previous[i - channels] if i >= channels else 0
            if filter_type == 1:
                line[i] = (line[i] + left) & 0xFF
            elif filter_type == 2:
                line[i] = (line[i] + up) & 0xFF
            elif filter_type == 3:
                line[i] = (line[i] + (left + up) // 2) & 0xFF
            elif filter_type == 4:
                estimate = left + up - up_left
                distances = (abs(estimate - left), abs(estimate - up), abs(estimate - up_left))
                predictor = (left, up, up_left)[distances.index(min(distances))]
                line[i] = (line[i] + predictor) & 0xFF
        previous = line
    return tuple(previous[x * channels : x * channels + 3])


def run_test(default):
    with tempfile.TemporaryDirectory() as directory:
        config = Path(directory) / "config"
        config.mkdir()
        (config / "Settings.json").write_text(
            json.dumps(
                {
                    "appearance": {
                        "websiteColorScheme": "light",
                        "newTabBackground": {"enabled": True, "pattern": "dots", "baseColor": "#191a1e"},
                    },
                    "content": {
                        "enableForceDark": default,
                        "forceDarkPerHost": {"localhost": not default},
                        "elementInvertSelectorsPerHost": {"127.0.0.1": ["div.ofHStc.Dn7Fzd"]},
                        "elementBackgroundSelectorsPerHost": {"127.0.0.1": ["div.ofHStc.Dn7Fzd"]},
                    },
                }
            )
        )
        server = helpers["LocalHTTPServer"](("127.0.0.1", 0), Handler)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        process, port = helpers["launch_webdriver"](sys.argv[1], "--headless", "--profile-path", directory)
        session = None
        try:
            session = helpers["create_session"](port)

            def command(method, path, body=None):
                status, payload, raw = helpers["request"](port, method, f"/session/{session}/{path}", body)
                return status, payload, raw

            def wait_for_page(url):
                deadline = time.monotonic() + 30
                state = None
                while time.monotonic() < deadline:
                    status, payload, raw = command(
                        "POST", "execute/sync", {"script": "return [location.href, document.readyState]", "args": []}
                    )
                    if (
                        status == 500
                        and payload["value"]["message"] == "WebContent was replaced while executing the command"
                    ):
                        continue
                    assert status == 200, raw
                    state = payload["value"]
                    if state == [url, "complete"]:
                        return
                    time.sleep(0.01)
                raise AssertionError(f"Expected {url}, got {state}")

            def assert_force_dark(description, expected, check_initial=True):
                status, payload, raw = command("GET", "screenshot")
                assert status == 200, raw
                screenshot = base64.b64decode(payload["value"])
                color = png_pixel(screenshot, 10, 10)
                iframe_color = png_pixel(screenshot, 110, 110)
                cross_site_iframe_color = png_pixel(screenshot, 410, 110)
                assert (max(color) < 128) == expected, f"{description} expected dark={expected}, got {color}"
                assert (max(iframe_color) < 128) == expected, f"{description} iframe painted {iframe_color}"
                # The tab's top-level host decides for the cross-site iframe too, whatever its own host's setting.
                assert (max(cross_site_iframe_color) < 128) == expected, (
                    f"{description} cross-site iframe painted {cross_site_iframe_color}"
                )
                status, payload, raw = command(
                    "POST",
                    "execute/sync",
                    {
                        "script": "return window.initialDark"
                        if check_initial
                        else "return matchMedia('(prefers-color-scheme: dark)').matches",
                        "args": [],
                    },
                )
                assert status == 200, raw
                assert payload["value"] == expected, f"{description} initial color preference was {payload['value']}"

            source_url = f"http://127.0.0.1:{server.server_port}/source"
            target_url = f"http://localhost:{server.server_port}/target"

            status, _, raw = command("POST", "url", {"url": source_url})
            assert status == 200, raw
            wait_for_page(source_url)
            assert_force_dark("The tab's first page", default)

            def evaluate(script):
                status, payload, raw = command("POST", "execute/sync", {"script": script, "args": []})
                assert status == 200, raw
                return payload["value"]

            # Recreate overlapping background and inversion picks on a dynamically inserted search panel.
            evaluate("""document.body.insertAdjacentHTML('beforeend',
                '<main style="background:white"><div class="ofHStc Dn7Fzd">Result<img></div></main><aside>Links</aside>')""")
            assert evaluate("return getComputedStyle(document.querySelector('.Dn7Fzd')).filter.includes('invert')") == (not default)
            assert evaluate("return getComputedStyle(document.querySelector('.Dn7Fzd img')).filter.includes('invert')") == (not default)

            # A cross-site navigation moves the tab into a page of another process.
            status, _, raw = command("POST", "url", {"url": target_url})
            assert status == 200, raw
            wait_for_page(target_url)
            assert_force_dark("A cross-site navigation's page", not default)

            status, _, raw = command("POST", "back", {})
            assert status == 200, raw
            wait_for_page(source_url)
            assert_force_dark("A cross-site traversal's page", default)
            status, _, raw = command("POST", "url", {"url": target_url + "-same-host"})
            assert status == 200, raw
            wait_for_page(target_url + "-same-host")
            status, _, raw = command("POST", "url", {"url": target_url + "-same-host-next"})
            assert status == 200, raw
            wait_for_page(target_url + "-same-host-next")
            assert_force_dark("Same-host navigation", not default)
            status, _, raw = command("POST", "refresh", {})
            assert status == 200, raw
            wait_for_page(target_url + "-same-host-next")
            assert_force_dark("Reload", not default)
            print(f"PASS: per-host force-dark across navigation (default={default})")

            def wait_for_condition(script):
                deadline = time.monotonic() + 10
                while time.monotonic() < deadline:
                    if evaluate(script):
                        return
                    time.sleep(0.01)
                raise AssertionError(f"Condition did not become true: {script}")

            status, payload, raw = command("GET", "window")
            assert status == 200, raw
            site_handle = payload["value"]
            status, payload, raw = command("POST", "window/new", {"type": "tab"})
            assert status == 200, raw
            settings_handle = payload["value"]["handle"]

            def switch_to(handle):
                status, _, raw = command("POST", "window", {"handle": handle})
                assert status == 200, raw

            switch_to(settings_handle)
            status, _, raw = command("POST", "url", {"url": "about:settings"})
            assert status == 200, raw
            wait_for_page("about:settings")
            wait_for_condition("return document.querySelector('#force-dark-controls') !== null")
            assert evaluate("return document.querySelector('#force-dark-controls').open === false"), "Website appearance section should start collapsed"
            assert evaluate("return document.querySelectorAll('#force-dark-theme-controls [data-force-dark-path]').length >= 15"), "Theme controls should be populated from the normalized options"
            assert evaluate("return document.querySelector('#fd-theme-useBrowserBackground')?.checked === false")
            evaluate("document.querySelector('#tab-button-appearance').click(); document.querySelector('#force-dark-controls summary').click()")
            wait_for_condition("return document.querySelector('#force-dark-controls').open")
            assert evaluate("return document.querySelector('#fd-theme-useBrowserBackground').getBoundingClientRect().height > 0")
            assert evaluate("return document.querySelector('#fd-theme-fontFamily').value === 'Comic Clank'")
            assert evaluate("return document.querySelector('[data-force-dark-path=\"theme.darkSchemeBackgroundColor\"] input[type=text]').value") == "#191a1e"
            assert evaluate("return document.querySelector('[data-force-dark-path=\"theme.lightSchemeTextColor\"] input[type=text]').value") == "#17202a"

            site_origin = f"http://localhost:{server.server_port}"
            site_query = site_origin.replace(":", "%3A").replace("/", "%2F")
            status, _, raw = command("POST", "url", {"url": f"about:settings?site={site_query}#force-dark-controls"})
            assert status == 200, raw
            wait_for_page(f"about:settings?site={site_query}#force-dark-controls")
            wait_for_condition("return document.querySelector('#force-dark-controls').open && !document.querySelector('#force-dark-site-context').hidden")

            wait_for_condition("return !!document.querySelector('#force-dark-controls #fd-theme-useBrowserBackground')")
            assert evaluate("return document.querySelectorAll('#fd-theme-useBrowserBackground').length") == 1
            original_brightness = int(evaluate("return document.querySelector('#fd-theme-brightness').value"))
            changed_brightness = original_brightness - 1 if original_brightness >= 200 else original_brightness + 1
            evaluate(f"const input=document.querySelector('#fd-theme-brightness'); input.value='{changed_brightness}'; input.dispatchEvent(new Event('change',{{bubbles:true}}))")
            wait_for_condition("return document.querySelector('#force-dark-controls-status').textContent.includes('settings saved')")
            evaluate("document.dispatchEvent(new CustomEvent('WebUIMessage',{detail:{name:'loadSettings',data:{appearance:{lowMotion:true}}}}))")
            assert evaluate("return document.querySelector('#fd-theme-brightness').value") == str(changed_brightness), "An unrelated partial settings update must preserve the current Force Dark controls"

            status, _, raw = command("POST", "url", {"url": f"about:settings?site={site_query}#force-dark-controls"})
            assert status == 200, raw
            wait_for_page(f"about:settings?site={site_query}#force-dark-controls")
            wait_for_condition(f"return document.querySelector('#fd-theme-brightness')?.value === '{changed_brightness}'")
            evaluate("const engine=document.querySelector('#fd-theme-engine'); engine.value='dynamicTheme'; engine.dispatchEvent(new Event('change',{bubbles:true}))")
            wait_for_condition("return document.querySelector('#force-dark-controls-status').textContent.includes('settings saved')")
            wait_for_condition("return [...document.querySelector('#fd-theme-darkColorScheme').options].some(option => option.value === 'Catppuccin')")

            scheme_values = evaluate("""return (() => {
                const select = document.querySelector('#fd-theme-darkColorScheme');
                const option = [...select.options].find(candidate => candidate.value === 'Catppuccin');
                if (!option) return null;
                select.value = option.value;
                select.dispatchEvent(new Event('change', { bubbles: true }));
                const background = document.querySelector('[data-force-dark-path=\"theme.darkSchemeBackgroundColor\"] input[type=text]').value;
                const text = document.querySelector('[data-force-dark-path=\"theme.darkSchemeTextColor\"] input[type=text]').value;
                return [option.dataset.backgroundColor, option.dataset.textColor, background, text];
            })()""")
            assert scheme_values is not None, "The named Dark Reader color-scheme catalog should include Catppuccin"
            wait_for_condition("return document.querySelector('#force-dark-controls-status').textContent.includes('settings saved')")
            assert scheme_values[0] == scheme_values[2] and scheme_values[1] == scheme_values[3], "Selecting a named scheme must update its color controls"
            evaluate("const input=document.querySelector('[data-force-dark-path=\"theme.darkSchemeBackgroundColor\"] input[type=text]'); input.value='#123456'; input.dispatchEvent(new Event('change',{bubbles:true}))")
            wait_for_condition("return document.querySelector('#force-dark-controls-status').textContent.includes('settings saved')")
            assert evaluate("return document.querySelector('#fd-theme-darkColorScheme').value") == "Default", "A manual palette color must switch the scheme selector back to Default"
            assert evaluate("return document.querySelector('[data-force-dark-path=\"theme.darkSchemeBackgroundColor\"] input[type=text]').value") == "#123456"
            evaluate("const engine=document.querySelector('#fd-theme-engine'); engine.value='cssFilter'; engine.dispatchEvent(new Event('change',{bubbles:true}))")
            wait_for_condition("return document.querySelector('[data-force-dark-path=\"theme.darkSchemeBackgroundColor\"] input[type=color]').disabled && document.querySelector('[data-force-dark-path=\"theme.scrollbarColor\"] input[type=color]').disabled && document.querySelector('[data-force-dark-path=\"theme.selectionColor\"] input[type=color]').disabled")
            wait_for_condition("return document.querySelector('#force-dark-controls-status').textContent.includes('settings saved')")
            evaluate("const engine=document.querySelector('#fd-theme-engine'); engine.value='dynamicTheme'; engine.dispatchEvent(new Event('change',{bubbles:true}))")
            wait_for_condition("return !document.querySelector('[data-force-dark-path=\"theme.darkSchemeBackgroundColor\"] input[type=color]').disabled && !document.querySelector('[data-force-dark-path=\"theme.scrollbarColor\"] input[type=color]').disabled && !document.querySelector('[data-force-dark-path=\"theme.selectionColor\"] input[type=color]').disabled")
            wait_for_condition("return document.querySelector('#force-dark-controls-status').textContent.includes('settings saved')")
            status, _, raw = command("POST", "url", {"url": f"about:settings?site={site_query}#force-dark-controls"})
            assert status == 200, raw
            wait_for_page(f"about:settings?site={site_query}#force-dark-controls")
            wait_for_condition("return document.querySelector('#fd-theme-darkColorScheme').value === 'Default' && document.querySelector('[data-force-dark-path=\"theme.darkSchemeBackgroundColor\"] input[type=text]').value === '#123456'")

            preset_name = "QA preset"
            preset_urls = "https://first.example/*\nhttps://second.example/*"
            evaluate(f"document.querySelector('#force-dark-preset-name').value='{preset_name}'; document.querySelector('#force-dark-preset-urls').value='https://first.example/*'; document.querySelector('#force-dark-save-preset').click()")
            wait_for_condition("return document.querySelector('#force-dark-controls-status').textContent.includes('settings saved')")
            evaluate(f"const row=document.querySelector('#force-dark-presets-list .force-dark-preset-row'); row.querySelector('input').value='{preset_name} edited'; row.querySelector('textarea').value={json.dumps(preset_urls)}; [...row.querySelectorAll('button')].find(button=>button.textContent==='Save details').click()")
            wait_for_condition("return document.querySelector('#force-dark-controls-status').textContent.includes('settings saved')")
            assert evaluate("return document.querySelector('#force-dark-presets-list .force-dark-preset-row input').value") == "QA preset edited", "Preset names should be editable in place"
            assert evaluate("return document.querySelector('#force-dark-presets-list .force-dark-preset-row textarea').value.split(String.fromCharCode(10)).length") == 2, "Preset URL patterns should be editable in place"
            evaluate("[...document.querySelector('#force-dark-presets-list .force-dark-preset-row').querySelectorAll('button')].find(button=>button.textContent==='Edit theme').click()")
            wait_for_condition("return [...document.querySelector('#force-dark-presets-list .force-dark-preset-row').querySelectorAll('button')].some(button=>button.textContent==='Save theme')")
            preset_theme_brightness = changed_brightness - 1 if changed_brightness > 0 else changed_brightness + 1
            evaluate(f"const input=document.querySelector('#fd-theme-brightness'); input.value='{preset_theme_brightness}'; input.dispatchEvent(new Event('change',{{bubbles:true}}))")
            wait_for_condition("return document.querySelector('#force-dark-controls-status').textContent.includes('Unsaved theme draft')")
            preset_stylesheet_before = evaluate("return document.querySelector('#force-dark-custom-stylesheet').value")
            assert evaluate("return document.querySelector('#force-dark-custom-css .description').textContent.includes('@import is rejected')"), "The stylesheet editor should explain its @import restriction"
            rejected_stylesheet = '@import url("https://example.invalid/blocked.css");'
            evaluate(f"const field=document.querySelector('#force-dark-custom-stylesheet'); field.value={json.dumps(rejected_stylesheet)}; field.dispatchEvent(new Event('change',{{bubbles:true}}))")
            evaluate("[...document.querySelector('#force-dark-presets-list .force-dark-preset-row').querySelectorAll('button')].find(button=>button.textContent==='Save theme').click()")
            wait_for_condition("return document.querySelector('#force-dark-controls-status').classList.contains('error')")
            assert evaluate("return document.querySelector('#force-dark-custom-stylesheet').value") == rejected_stylesheet, "A rejected preset stylesheet must remain visible for correction"
            assert evaluate("return [...document.querySelector('#force-dark-presets-list .force-dark-preset-row').querySelectorAll('button')].some(button=>button.textContent==='Save theme')"), "A rejected preset save must leave its draft available"
            evaluate(f"const field=document.querySelector('#force-dark-custom-stylesheet'); field.value={json.dumps(preset_stylesheet_before)}; field.dispatchEvent(new Event('change',{{bubbles:true}}))")
            wait_for_condition("return document.querySelector('#force-dark-controls-status').textContent.includes('Unsaved theme stylesheet draft')")
            evaluate("[...document.querySelector('#force-dark-presets-list .force-dark-preset-row').querySelectorAll('button')].find(button=>button.textContent==='Save theme').click()")
            wait_for_condition("return document.querySelector('#force-dark-controls-status').textContent.includes('settings saved') && !document.querySelector('#force-dark-controls-status').classList.contains('error')")
            evaluate("[...document.querySelector('#force-dark-presets-list .force-dark-preset-row').querySelectorAll('button')].find(button=>button.textContent==='Apply theme').click()")
            wait_for_condition(f"return document.querySelector('#fd-theme-brightness').value === '{preset_theme_brightness}'")

            global_before_profile = int(evaluate("return document.querySelector('#fd-theme-brightness').value"))
            profile_url = "https://appearance-profile.example/*"
            evaluate(f"document.querySelector('#force-dark-profile-url').value='{profile_url}'; document.querySelector('#force-dark-add-profile').click()")
            wait_for_condition("return document.querySelector('#force-dark-controls-status').textContent.includes('settings saved')")
            evaluate("document.querySelector('#force-dark-profiles-list .force-dark-profile-row button').click()")
            wait_for_condition("return document.querySelector('#force-dark-profiles-list .force-dark-profile-row button').textContent === 'Save theme' && !document.querySelector('#force-dark-profiles-list .force-dark-profile-row button:nth-of-type(2)').hidden")
            profile_draft_brightness = global_before_profile - 1 if global_before_profile > 0 else global_before_profile + 1
            evaluate(f"const input=document.querySelector('#fd-theme-brightness'); input.value='{profile_draft_brightness}'; input.dispatchEvent(new Event('change',{{bubbles:true}}))")
            wait_for_condition("return document.querySelector('#force-dark-controls-status').textContent.includes('Unsaved theme draft')")
            evaluate("document.querySelector('#force-dark-profiles-list .force-dark-profile-row button:nth-of-type(2)').click()")
            assert evaluate("return document.querySelector('#fd-theme-brightness').value") == str(global_before_profile), "Cancelling a profile draft must leave the global theme unchanged"

            evaluate("document.querySelector('#force-dark-settings').click()")
            wait_for_condition(
                "return document.querySelector('#host-settings').open && document.querySelector('#host-settings-list button') !== null"
            )
            assert evaluate(
                "return document.querySelector('#host-settings-list [data-host=localhost] .dialog-list-item-value').textContent === "
                + ("'Off'" if default else "'On'")
            )
            evaluate("document.querySelector('#host-settings-close').click()")
            wait_for_condition("return !document.querySelector('#host-settings').open")
            evaluate("document.querySelector('#enable-force-dark').click()")
            wait_for_condition(
                "return document.querySelector('#enable-force-dark').checked === " + str(not default).lower()
            )
            switch_to(site_handle)
            assert_force_dark("Explicit choice survives a global toggle", not default, check_initial=False)
            switch_to(settings_handle)
            evaluate("document.querySelector('#enable-force-dark').click()")
            wait_for_condition(
                "return document.querySelector('#enable-force-dark').checked === " + str(default).lower()
            )
            evaluate("document.querySelector('#force-dark-settings').click()")
            wait_for_condition(
                "return document.querySelector('#host-settings').open && document.querySelector('#host-settings-list button') !== null"
            )
            evaluate("document.querySelector('#host-settings-list button').click()")
            wait_for_condition("return document.querySelector('#host-settings-list button') === null")
            switch_to(site_handle)
            wait_for_condition("return matchMedia('(prefers-color-scheme: dark)').matches === " + str(default).lower())
            assert_force_dark("Reset updates an already-open page", default, check_initial=False)
            saved = json.loads((config / "Settings.json").read_text())["content"]
            assert "localhost" not in saved["forceDarkPerHost"]
            print(f"PASS: settings toggle and per-host reset (default={default})")

            if default:
                def assert_themed_panels():
                    assert evaluate("""const panel = document.createElement('aside');
                        panel.style.backgroundColor = 'white';
                        document.body.append(panel);
                        return getComputedStyle(panel).backgroundColor.endsWith('/ 0.64)') && getComputedStyle(panel).opacity === '1'""")
                    assert evaluate("return getComputedStyle(document.documentElement).backgroundColor") == "rgba(0, 0, 0, 0)"
                    assert evaluate("return getComputedStyle(document.body).backgroundColor") == "rgba(0, 0, 0, 0)"
                    assert evaluate("""const fixture = document.createElement('div');
                        fixture.innerHTML = `<nav>Code</nav><main>
                            <div class="Layout-main"><article class="timeline-comment">
                                <div class="comment-body"><div class="markdown-body" style="color:#eee;font-family:monospace">Text</div></div>
                            </article></div>
                            <aside class="Layout-sidebar"><div class="discussion-sidebar">Labels</div></aside>
                        </main><main><div id="discussion_bucket"><div class="markdown-body">Post</div></div></main>`;
                        document.body.append(fixture);
                        const clear = [...fixture.querySelectorAll('nav,main,article,.comment-body,.markdown-body,.discussion-sidebar')]
                            .every(node => getComputedStyle(node).backgroundColor === 'rgba(0, 0, 0, 0)');
                        const columns = [...fixture.querySelectorAll('.Layout-main,.Layout-sidebar,#discussion_bucket')]
                            .every(node => getComputedStyle(node).backgroundColor.endsWith('/ 0.64)'));
                        const text = getComputedStyle(fixture.querySelector('.markdown-body'));
                        const preserved = text.color === 'rgb(238, 238, 238)' && text.fontFamily === 'monospace';
                        const palette = getComputedStyle(document.documentElement).getPropertyValue('--gribble-panel-background').trim();
                        fixture.remove();
                        return clear && columns && preserved && palette !== '' && palette !== '#ffffff'""")

                has_effect = """return [...document.documentElement.children].some(node =>
                    node.getAttribute('aria-hidden') === 'true' && node.style.pointerEvents === 'none' &&
                    node.style.zIndex === '-1' && node.shadowRoot === null)"""
                assert not evaluate(has_effect), "The browser pattern is opt-in"
                switch_to(settings_handle)
                evaluate("document.querySelector('#fd-theme-useBrowserBackground').click()")
                switch_to(site_handle)
                wait_for_condition(has_effect)
                assert_themed_panels()
                assert evaluate("return getComputedStyle(document.querySelector('iframe').contentDocument.body).backgroundColor") != "rgba(0, 0, 0, 0)"
                switch_to(settings_handle)
                evaluate("document.querySelector('#fd-theme-useBrowserBackground').click()")
                switch_to(site_handle)
                wait_for_condition(has_effect.replace("return ", "return !", 1))
                assert evaluate("return getComputedStyle(document.body).backgroundColor") != "rgba(0, 0, 0, 0)"
                print("PASS: the browser pattern replaces the top-level backdrop and updates in an open tab")

                dark_url = f"http://127.0.0.1:{server.server_port}/naturally-dark"
                switch_to(settings_handle)
                assert evaluate("return document.querySelector('#fd-detectDarkTheme').checked") is False
                evaluate("document.querySelector('#fd-theme-useBrowserBackground').click()")
                switch_to(site_handle)
                status, _, raw = command("POST", "url", {"url": dark_url})
                assert status == 200, raw
                wait_for_page(dark_url)
                wait_for_condition(has_effect)
                assert_themed_panels()
                # Google AI Overview uses a compatibility variable for its panel.
                # A declared dark scheme skips the native color transform.
                assert evaluate("""const overview = document.createElement('section');
                    overview.style.cssText = '--xhUGwc:var(--gribble-appearance-neutral-background);background:var(--xhUGwc);color:var(--gribble-appearance-neutral-text)';
                    document.body.append(overview);
                    const style = getComputedStyle(overview);
                    const rgb = color => color.match(/\\d+/g).slice(0, 3).map(Number);
                    const readable = Math.max(...rgb(style.backgroundColor)) < 128 && Math.min(...rgb(style.color)) > 128;
                    overview.remove();
                    return readable"""), "Compatibility surfaces must stay dark with readable text on a native dark page"
                switch_to(settings_handle)
                evaluate("document.querySelector('#fd-detectDarkTheme').click()")
                switch_to(site_handle)
                wait_for_condition(has_effect.replace("return ", "return !", 1))
                assert evaluate("return getComputedStyle(document.body).backgroundColor") == "rgb(20, 23, 28)"
                print("PASS: naturally dark site receives the skin by default and restores its palette on opt-out")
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
                server.shutdown()
                server.server_close()


for default in (True, False):
    run_test(default)
