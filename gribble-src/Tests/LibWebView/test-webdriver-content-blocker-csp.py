#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause

import argparse
import base64
import http.server
import json
import runpy
import subprocess
import tempfile
import threading
import time
from pathlib import Path

helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-delete-session.py")))


def run_test(webdriver_binary):
    requests = []
    font_bytes = (Path(__file__).parents[1] / "LibWeb" / "Assets" / "HashSans.woff").read_bytes()
    data_font_url = "data:font/woff;base64," + base64.b64encode(font_bytes).decode("ascii")

    def font_document(title, report_to_parent=False):
        report = """
            Promise.all([loadFont('DataFont', DATA_URL), loadFont('ExternalFont', '/font.woff')]).then(([data, external]) => {
                parent.postMessage({type: 'font-state', data, external}, '*');
            });
        """.replace("DATA_URL", json.dumps(data_font_url)) if report_to_parent else ""
        return f"""<!doctype html><meta charset=utf-8><title>{title}</title>
            <script>
            async function loadFont(name, url) {{
                try {{
                    const face = new FontFace(name, `url(\"${{url}}\")`);
                    document.fonts.add(face);
                    await face.load();
                    return true;
                }} catch (_) {{ return false; }}
            }}
            window.runFontChecks = async () => Promise.all([
                loadFont('DataFont', {json.dumps(data_font_url)}),
                loadFont('ExternalFont', '/font.woff')
            ]);
            {report}
            </script>""".encode()

    class Handler(http.server.BaseHTTPRequestHandler):
        def do_GET(self):
            requests.append(self.path)
            if self.path == "/filter-page":
                body = b"""<!doctype html><meta charset=utf-8><title>CSP fixture</title>
                    <script>window.filterCspInlineRan = true;</script>
                    <img id=server-policy-image src=/pixel.png>
                    <iframe id=policy-frame src=/frame></iframe>
                    """
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Security-Policy", "img-src 'none'")
                self.send_header("Cache-Control", "max-age=3600")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            if self.path == "/frame":
                body = b"""<!doctype html><meta charset=utf-8><title>CSP subdocument fixture</title>
                    <script>window.filterCspSubdocumentRan = true;</script>
                    <img id=frame-server-policy-image src=/pixel.png>
                    """
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Security-Policy", "img-src 'none'")
                self.send_header("Cache-Control", "max-age=3600")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            if self.path == "/inline-page":
                body = b"""<!doctype html><meta charset=utf-8><title>Inline-script filter fixture</title>
                    <script>window.inlineTopRan = true;</script>
                    <script src=/external.js></script>
                    <iframe id=inline-frame src=/inline-frame></iframe>
                    """
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Security-Policy", "img-src 'none'; script-src 'self' 'unsafe-inline'")
                self.send_header("Cache-Control", "max-age=3600")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            if self.path == "/inline-frame":
                body = b"""<!doctype html><meta charset=utf-8><title>Inline-script child fixture</title>
                    <script>window.inlineChildRan = true;</script>
                    <script src=/external.js></script>
                    """
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Security-Policy", "img-src 'none'; script-src 'self' 'unsafe-inline'")
                self.send_header("Cache-Control", "max-age=3600")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            if self.path in ("/font-parent", "/font-server-parent"):
                child_path = "/font-frame" if self.path == "/font-parent" else "/font-server-frame"
                body = f"""<!doctype html><meta charset=utf-8><title>Inline-font parent</title>
                    <script>
                    const dataFontURL = {json.dumps(data_font_url)};
                    async function loadFont(name, url) {{
                        try {{
                            const face = new FontFace(name, `url(\"${{url}}\")`);
                            document.fonts.add(face);
                            await face.load();
                            return true;
                        }} catch (_) {{ return false; }}
                    }}
                    window.runFontChecks = async () => Promise.all([
                        loadFont('DataFont', dataFontURL),
                        loadFont('ExternalFont', '/font.woff')
                    ]);
                    window.fontParentState = null;
                    window.runFontChecks().then(([data, external]) => {{
                        window.fontParentState = {{data, external}};
                    }});
                    window.fontChildState = null;
                    addEventListener('message', event => {{
                        if (event.data?.type === 'font-state') window.fontChildState = event.data;
                    }});
                    </script>""".encode()
                body = body.replace(b"</script>", f"</script><iframe id=font-frame src=\"http://127.0.0.1:{server.server_port}{child_path}\"></iframe>".encode())
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            if self.path == "/font-frame":
                body = font_document("Inline-font cross-origin child", report_to_parent=True)
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            if self.path == "/font-server-frame":
                body = font_document("Inline-font server-policy child", report_to_parent=True)
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Security-Policy", "font-src data:")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            if self.path == "/typeless-page":
                data_url = json.dumps(data_font_url)
                body = f"""<!doctype html><meta charset=utf-8><title>Typeless inline policy</title>
                    <style>
                    @font-face {{ font-family: DataFont; src: url({data_url}); }}
                    @font-face {{ font-family: ExternalFont; src: url('/font.woff'); }}
                    #data-font {{ font-family: DataFont; }}
                    #external-font {{ font-family: ExternalFont; }}
                    </style>
                    <span id=data-font>A</span><span id=external-font>A</span>
                    <script>window.typelessInlineRan = true;</script>
                    <script src=/external.js></script>""".encode()
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            if self.path == "/font.woff":
                self.send_response(200)
                self.send_header("Content-Type", "font/woff")
                self.send_header("Access-Control-Allow-Origin", "*")
                self.send_header("Content-Length", str(len(font_bytes)))
                self.end_headers()
                self.wfile.write(font_bytes)
                return
            if self.path == "/strict-inline-page":
                body = b"""<!doctype html><meta charset=utf-8><title>Strict server CSP fixture</title>
                    <script>window.strictInlineRan = true;</script>
                    <script src=/external.js></script>
                    """
                self.send_response(200)
                self.send_header("Content-Type", "text/html; charset=utf-8")
                self.send_header("Content-Security-Policy", "script-src 'none'")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            if self.path == "/external.js":
                body = b"window.filterCspExternalRan = true;"
                self.send_response(200)
                self.send_header("Content-Type", "application/javascript")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            if self.path == "/pixel.png":
                body = b"not-an-image"
                self.send_response(200)
                self.send_header("Content-Type", "image/png")
                self.send_header("Content-Length", str(len(body)))
                self.end_headers()
                self.wfile.write(body)
                return
            self.send_error(404)

        def log_message(self, format, *args):
            pass

    server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
    threading.Thread(target=server.serve_forever, daemon=True).start()
    base_url = f"http://127.0.0.1:{server.server_port}"
    filter_rule = "||127.0.0.1^$csp=script-src 'none'"
    exception_rule = "@@||127.0.0.1^$csp"

    with tempfile.TemporaryDirectory(prefix="ladybird-blocker-csp-") as directory:
        config = Path(directory) / "config"
        config.mkdir()
        (config / "Settings.json").write_text(
            json.dumps({"contentBlockers": {"enabled": True, "builtInLists": {"easyList": False}}})
        )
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

            def set_filters(filters):
                return command(
                    "execute/async",
                    {
                        "script": """
                        const [filters, done] = arguments;
                        const started = Date.now();
                        let finished = false;
                        let lastSnapshot = null;
                        let pollTimer = null;
                        const finish = value => {
                            if (finished) return;
                            finished = true;
                            clearTimeout(pollTimer);
                            document.removeEventListener('WebUIMessage', receive);
                            done(value);
                        };
                        const receive = event => {
                            if (event.detail.name !== 'loadSettings' || !Object.hasOwn(event.detail.data, 'firstRunComplete')) return;
                            const settings = event.detail.data;
                            if (settings.contentBlockers?.customFilters !== filters) return;
                            lastSnapshot = settings;
                            // A settings echo proves persistence, but not that the
                            // matching engine snapshot has been installed. Wait for
                            // the revision-bound browser acknowledgement exposed by
                            // the session-scoped procedural status before navigating.
                            if (settings.contentBlockers?.proceduralCosmeticsStatus === 'available')
                                return finish(settings);
                            if (settings.contentBlockers?.proceduralCosmeticsStatus === 'unavailable')
                                return finish({error: 'Current content-blocker snapshot was acknowledged as unavailable', settings});
                        };
                        document.addEventListener('WebUIMessage', receive);
                        ladybird.sendMessage('setCustomContentBlockerFilters', filters);
                        const poll = () => {
                            if (finished) return;
                            if (Date.now() - started > 12000)
                                return finish({timeout: true, lastSnapshot});
                            ladybird.sendMessage('loadCurrentSettings');
                            pollTimer = setTimeout(poll, 100);
                        };
                        poll();
                        """,
                        "args": [filters],
                    },
                )

            def wait_for_page_state(expected_inline):
                return command(
                    "execute/async",
                    {
                        "script": """
                        const expected = arguments[0];
                        const done = arguments[1];
                        const started = Date.now();
                        const poll = () => {
                            const image = document.querySelector('#server-policy-image');
                            const frame = document.querySelector('#policy-frame');
                            const frameImage = frame?.contentDocument?.querySelector('#frame-server-policy-image');
                            const inlineRan = window.filterCspInlineRan === true;
                            const subdocumentRan = frame?.contentWindow?.filterCspSubdocumentRan === true;
                            if (image?.complete && frameImage?.complete && inlineRan === expected && subdocumentRan === expected)
                                return done({inlineRan, subdocumentRan, imageComplete: image.complete, imageWidth: image.naturalWidth, frameImageWidth: frameImage.naturalWidth});
                            if (Date.now() - started > 10000)
                                return done({timeout: true, href: location.href, inlineRan, subdocumentRan, imageComplete: image?.complete, frameImageComplete: frameImage?.complete});
                            setTimeout(poll, 50);
                        };
                        poll();
                        """,
                        "args": [expected_inline],
                    },
                )

            def wait_for_inline_filter_state(expected_inline):
                return command(
                    "execute/async",
                    {
                        "script": """
                        const expected = arguments[0];
                        const done = arguments[1];
                        const started = Date.now();
                        const poll = () => {
                            const frame = document.querySelector('#inline-frame');
                            const state = {
                                topInline: window.inlineTopRan === true,
                                topExternal: window.filterCspExternalRan === true,
                                childInline: frame?.contentWindow?.inlineChildRan === true,
                                childExternal: frame?.contentWindow?.filterCspExternalRan === true,
                                frameReady: frame?.contentDocument?.readyState === 'complete',
                            };
                            if (state.frameReady && state.topInline === expected && state.childInline === expected && state.topExternal && state.childExternal)
                                return done(state);
                            if (Date.now() - started > 10000)
                                return done({...state, timeout: true, href: location.href});
                            setTimeout(poll, 50);
                        };
                        poll();
                        """,
                        "args": [expected_inline],
                    },
                )

            def wait_for_strict_server_csp_state():
                return command(
                    "execute/async",
                    {
                        "script": """
                        const done = arguments[0];
                        const started = Date.now();
                        const poll = () => {
                            const state = {
                                inline: window.strictInlineRan === true,
                                external: window.filterCspExternalRan === true,
                                ready: document.readyState === 'complete',
                            };
                            if (state.ready && !state.inline && !state.external) return done(state);
                            if (Date.now() - started > 10000) return done({...state, timeout: true, href: location.href});
                            setTimeout(poll, 50);
                        };
                        poll();
                        """,
                        "args": [],
                    },
                )

            def wait_for_font_state(expected_parent, expected_child, child_path="/font-frame"):
                return command(
                    "execute/async",
                    {
                        "script": """
                        const [parentExpected, childExpected, childPath, done] = arguments;
                        const started = Date.now();
                        const poll = () => {
                            const parent = window.fontParentState;
                            const child = window.fontChildState;
                            if (parent && child) {
                                const result = {parent, child};
                                if (JSON.stringify(result.parent) === JSON.stringify(parentExpected) &&
                                    child.data === childExpected.data && child.external === childExpected.external)
                                    return done(result);
                            }
                            if (Date.now() - started > 10000)
                                return done({timeout: true, href: location.href, childPath, parent, child});
                            setTimeout(poll, 50);
                        };
                        poll();
                        """,
                        "args": [expected_parent, expected_child, child_path],
                    },
                )

            def wait_for_typeless_policy_state():
                return command(
                    "execute/async",
                    {
                        "script": """
                        const done = arguments[0];
                        const started = Date.now();
                        let completed = false;
                        const finish = value => {
                            if (completed) return;
                            completed = true;
                            clearTimeout(timeout);
                            done(value);
                        };
                        Promise.allSettled([
                            document.fonts.load('16px DataFont', 'A'),
                            document.fonts.load('16px ExternalFont', 'A'),
                        ]).then(results => {
                            const state = {
                                inline: window.typelessInlineRan === true,
                                externalScript: window.filterCspExternalRan === true,
                                dataFontLoaded: results[0].status === 'fulfilled' && results[0].value.length > 0,
                                externalFontLoaded: results[1].status === 'fulfilled' && results[1].value.length > 0,
                            };
                            finish(state);
                        });
                        const timeout = setTimeout(() => {
                            if (Date.now() - started > 10000) finish({timeout: true, href: location.href});
                        }, 10050);
                        """,
                        "args": [],
                    },
                )

            command("timeouts", {"script": 15000})
            command("url", {"url": "about:settings#blocking"})
            filters_loaded = set_filters(filter_rule)
            assert "firstRunComplete" in filters_loaded, filters_loaded
            assert filters_loaded.get("contentBlockers", {}).get("customFilters") == filter_rule

            command("url", {"url": f"{base_url}/filter-page"})
            filtered = wait_for_page_state(False)
            assert filtered.get("inlineRan") is False, f"Filter CSP did not block inline script: {filtered}"
            assert filtered.get("subdocumentRan") is False, f"Filter CSP did not block subdocument inline script: {filtered}"
            assert filtered.get("imageComplete") is True and filtered.get("imageWidth") == 0, filtered
            assert filtered.get("frameImageWidth") == 0, filtered
            time.sleep(0.25)
            assert "/pixel.png" not in requests, "The server's img-src 'none' policy was not enforced"
            assert requests.count("/filter-page") == 1 and requests.count("/frame") == 1, requests

            command("url", {"url": "about:settings#blocking"})
            exception_loaded = set_filters(f"{filter_rule}\n{exception_rule}")
            assert "firstRunComplete" in exception_loaded, exception_loaded
            assert exception_loaded.get("contentBlockers", {}).get("customFilters") == f"{filter_rule}\n{exception_rule}"
            command("url", {"url": f"{base_url}/filter-page"})
            excepted = wait_for_page_state(True)
            assert excepted.get("inlineRan") is True, f"CSP exception did not allow inline script: {excepted}"
            assert excepted.get("subdocumentRan") is True, f"CSP exception did not allow subdocument inline script: {excepted}"
            assert excepted.get("imageComplete") is True and excepted.get("imageWidth") == 0, excepted
            assert excepted.get("frameImageWidth") == 0, excepted
            time.sleep(0.25)
            # Both documents reuse fresh HTTP-cache entries. The new native
            # issuer still reevaluates the filter CSP on each cached response;
            # the previous policy must not survive this navigation.
            assert requests.count("/filter-page") == 1, requests
            assert requests.count("/frame") == 1, f"Expected a fresh cached Subdocument response: {requests}"
            assert "/pixel.png" not in requests, "The server CSP was replaced by the filter exception"

            inline_filter = "||127.0.0.1^$inline-script"
            command("url", {"url": "about:settings#blocking"})
            set_filters(inline_filter)
            command("url", {"url": f"{base_url}/inline-page"})
            filtered_inline = wait_for_inline_filter_state(False)
            assert filtered_inline == {
                "topInline": False,
                "topExternal": True,
                "childInline": False,
                "childExternal": True,
                "frameReady": True,
            }, f"$inline-script should block inline scripts in each response document but preserve allowed external scripts: {filtered_inline}"

            inline_exception = f"{inline_filter}\n@@||127.0.0.1^$inline-script"
            command("url", {"url": "about:settings#blocking"})
            set_filters(inline_exception)
            command("url", {"url": f"{base_url}/inline-page"})
            excepted_inline = wait_for_inline_filter_state(True)
            assert excepted_inline == {
                "topInline": True,
                "topExternal": True,
                "childInline": True,
                "childExternal": True,
                "frameReady": True,
            }, f"$inline-script exception should permit inline scripts where the server policy permits them: {excepted_inline}"

            important_inline = f"{inline_filter}\n||127.0.0.1^$inline-script,important\n@@||127.0.0.1^$inline-script"
            command("url", {"url": "about:settings#blocking"})
            set_filters(important_inline)
            command("url", {"url": f"{base_url}/inline-page"})
            important_result = wait_for_inline_filter_state(False)
            assert important_result.get("topInline") is False and important_result.get("childInline") is False, important_result
            assert important_result.get("topExternal") is True and important_result.get("childExternal") is True, important_result

            # An exception to the blocker-generated policy must not weaken a
            # restrictive policy supplied by the site's own response.
            command("url", {"url": "about:settings#blocking"})
            set_filters(f"@@||127.0.0.1^$inline-script")
            command("url", {"url": f"{base_url}/strict-inline-page"})
            strict_server_policy = wait_for_strict_server_csp_state()
            assert strict_server_policy == {"inline": False, "external": False, "ready": True}, strict_server_policy

            inline_font = "||127.0.0.1^$inline-font,domain=localhost"
            command("url", {"url": "about:settings#blocking"})
            set_filters(inline_font)
            command("url", {"url": f"http://localhost:{server.server_port}/font-parent"})
            font_state = wait_for_font_state(
                {"data": True, "external": True},
                {"data": False, "external": True},
            )
            assert font_state.get("parent") == {"data": True, "external": True}, font_state
            assert font_state.get("child") == {"type": "font-state", "data": False, "external": True}, font_state
            assert requests.count("/font.woff") >= 2, "External fonts should remain available in parent and child"

            inline_font_exception = f"{inline_font}\n@@||127.0.0.1^$inline-font,domain=localhost"
            command("url", {"url": "about:settings#blocking"})
            set_filters(inline_font_exception)
            command("url", {"url": f"http://localhost:{server.server_port}/font-parent"})
            exception_fonts = wait_for_font_state(
                {"data": True, "external": True},
                {"data": True, "external": True},
            )
            assert exception_fonts.get("parent") == {"data": True, "external": True}, exception_fonts
            assert exception_fonts.get("child", {}).get("data") is True, exception_fonts

            important_font = f"{inline_font}\n||127.0.0.1^$inline-font,important,domain=localhost\n@@||127.0.0.1^$inline-font,domain=localhost"
            command("url", {"url": "about:settings#blocking"})
            set_filters(important_font)
            command("url", {"url": f"http://localhost:{server.server_port}/font-parent"})
            important_fonts = wait_for_font_state(
                {"data": True, "external": True},
                {"data": False, "external": True},
            )
            assert important_fonts.get("child", {}).get("data") is False, important_fonts

            # The site's font-src data: policy permits the data font but denies
            # network fonts. The independently appended filter policy blocks
            # the data font; the site policy continues to block the external one.
            command("url", {"url": "about:settings#blocking"})
            set_filters(inline_font)
            command("url", {"url": f"http://localhost:{server.server_port}/font-server-parent"})
            intersected = wait_for_font_state(
                {"data": True, "external": True},
                {"data": False, "external": False},
                "/font-server-frame",
            )
            assert intersected.get("child", {}).get("data") is False, intersected
            assert intersected.get("child", {}).get("external") is False, intersected

            # A type-less blocking filter with a document-only exception can
            # allow the document navigation while still matching the inline
            # pseudo-checks. The exact path keeps ordinary font/script requests
            # outside the filter so they remain useful positive controls.
            # Include the ephemeral port in the exact URL pattern. A domain
            # anchor followed immediately by `/` does not match an authority
            # containing `:port`, so it would leave both the filter and its
            # document exception inactive in this local-server fixture.
            typeless_pattern = f"|{base_url}/typeless-page|"
            # Keep an explicitly typed font rule as a control. It uses the
            # same exact document URL and `$document` exception, so it isolates
            # the inline-font CSP path from typeless default-mask selection.
            explicit_font_rule = f"{typeless_pattern}$inline-font\n@@{typeless_pattern}$document"
            command("url", {"url": "about:settings#blocking"})
            set_filters(explicit_font_rule)
            command("url", {"url": f"{base_url}/typeless-page"})
            explicit_font_state = wait_for_typeless_policy_state()
            assert explicit_font_state == {
                "inline": True,
                "externalScript": True,
                "dataFontLoaded": False,
                "externalFontLoaded": True,
            }, explicit_font_state

            # The `$csp` policy permits inline scripts by itself, but the
            # independent inline-script policy must still intersect it. This
            # also guards against merging duplicate `script-src` directives.
            typeless_rule = (
                f"{typeless_pattern}\n"
                # Keep an external-script source in the site-style policy so
                # the external script remains a positive control. The inline
                # filter policy must still block inline execution by
                # intersection with the separate `$csp` policy.
                f"{typeless_pattern}$csp=script-src 'unsafe-inline' *\n"
                f"@@{typeless_pattern}$document"
            )
            command("url", {"url": "about:settings#blocking"})
            set_filters(typeless_rule)
            command("url", {"url": f"{base_url}/typeless-page"})
            typeless_state = wait_for_typeless_policy_state()
            assert typeless_state == {
                "inline": False,
                "externalScript": True,
                "dataFontLoaded": False,
                "externalFontLoaded": True,
            }, typeless_state
            # The page is intentionally loaded once for the explicit-font
            # control and again for the typeless combined-policy case.
            assert requests.count("/typeless-page") == 2, requests
            assert requests.count("/external.js") >= 1, requests
            assert requests.count("/font.woff") >= 3, requests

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
            server.shutdown()
            server.server_close()
        if process.returncode not in (0, -15):
            raise RuntimeError(f"WebDriver exited with status {process.returncode}")


def main():
    parser = argparse.ArgumentParser(description="Verify filter-generated CSP response headers in headless Ladybird")
    parser.add_argument("webdriver_binary")
    args = parser.parse_args()
    run_test(args.webdriver_binary)


if __name__ == "__main__":
    main()
