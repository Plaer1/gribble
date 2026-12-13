#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause
#
# Procedural cosmetic filters, packaged scriptlets and the element picker/zapper in a real browser session.

import http.server
import json
import runpy
import struct
import sys
import tempfile
import threading
import time
import zlib

from pathlib import Path

helpers = runpy.run_path(str(Path(__file__).with_name("test-webdriver-delete-session.py")))
request = helpers["request"]

PROCEDURAL_PAGE = b"""<!doctype html>
<script>
window.proceduralHeartbeat = 0;
window.proceduralLaterTaskRan = false;
window.proceduralLaterTaskDelay = null;
setInterval(() => ++window.proceduralHeartbeat, 0);
const proceduralTaskScheduledAt = performance.now();
setTimeout(() => {
    window.proceduralLaterTaskRan = true;
    window.proceduralLaterTaskDelay = performance.now() - proceduralTaskScheduledAt;
}, 50);
window.seenAdsEnabled = typeof adsEnabled + ":" + String(adsEnabled);
const mediaProbe = matchMedia("(max-width: 700px)");
window.mediaProbeInitiallyMatches = mediaProbe.matches;
window.mediaProbeChangeCount = 0;
mediaProbe.addEventListener("change", () => ++window.mediaProbeChangeCount);
window.controlTimerRan = false;
window.adTimerRan = false;
setTimeout(function adTimer() { window.adTimerRan = true; }, 0);
setTimeout(function controlTimer() { window.controlTimerRan = true; }, 0);
try { window.readAborted = String(window.blockedRead); } catch (e) { window.readAborted = "aborted"; }
</script>
<body>
<div class="card" id="sponsored"><span>Sponsored</span></div>
<div class="card" id="news"><span>News</span></div>
<div class="wrap" id="wrap"><div class="inner"><b>promo</b></div></div>
<div class="gone" id="gone">remove me</div>
<p class="styled" id="styled">styled</p>
<div id="variable-resource" style="--tracker-image: url('/page-variable-hit')"></div>
<div id="escaped-resource"></div>
<div id="comment-resource"></div>
<div class="keep" id="keep">keep</div>
<div id="attribute-target">attribute target</div>
<div id="style-target">style target</div>
<div id="media-target">media target</div>
<div id="media-initial-target">media initial target</div>
<div id="regex-match">Sponsored regex</div>
<div id="regex-bomb"></div>
<div id="xpath-parent"><span id="xpath-child">XPath target</span></div>
<script>
document.getElementById("regex-bomb").textContent = "a".repeat(4000) + "!";
setTimeout(() => {
    const late = document.createElement("div");
    late.className = "card";
    late.id = "late";
    late.innerHTML = "<span>Sponsored later</span>";
    document.body.append(late);
}, 300);
setTimeout(() => {
    document.getElementById("attribute-target").setAttribute("data-ad", "present");
    document.getElementById("style-target").style.color = "rgb(1, 2, 3)";
}, 250);
</script>
"""

PICKER_PAGE = b"""<!doctype html>
<style>body { margin: 0; } div { width: 200px; height: 80px; margin: 20px; }</style>
<body>
<div id="advert" class="promo box">ADVERT</div>
<div id="zapme">ZAP ME</div>
<div id="other">OTHER</div>
"""

REMOVE_NODE_TEXT_PAGE = b"""<!doctype html><body>
<script>window.removeNodeTextParserTargetRan = false;</script>
<script>window.removeNodeTextParserTargetRan = true; /* literal_remove_node_text_sentinel */</script>
<script>window.removeNodeTextControlRan = true;</script>
<script>
window.removeNodeTextDynamicTargetRan = false;
const target = document.createElement("script");
target.id = "remove-node-text-dynamic-target";
const marker = "literal_remove_node_text_" + "sentinel";
target.textContent = "window.removeNodeTextDynamicTargetRan = true; /* " + marker + " */";
document.body.append(target);
</script>
"""

REMOVE_NODE_TEXT_EXTERNAL_PAGE = b"""<!doctype html><body>
<script src="/remove-node-text-external.js"></script>
</body>
"""

REMOVE_NODE_TEXT_EXTERNAL_SCRIPT = b"window.removeNodeTextExternalRan = true; /* literal_remove_node_text_sentinel */"


# Mutation-heavy page: the page keeps rewriting classes and text; the evaluator must stay bounded and correct.
CHURN_PAGE = b"""<!doctype html>
<body>
<div id="churn-target" class="card"><span>Sponsored churn</span></div>
<script>
const nodes = [];
for (let i = 0; i < 400; ++i) {
    const node = document.createElement("div");
    node.className = "row";
    node.textContent = "row " + i;
    document.body.append(node);
    nodes.push(node);
}
window.ticks = 0;
setInterval(() => {
    ++window.ticks;
    for (const node of nodes) {
        node.className = "row r" + (window.ticks % 7);
        node.firstChild.data = "row " + window.ticks;
    }
}, 4);
</script>
"""

LARGE_PAGE_PREFIX = b"""<!doctype html><body>
<script>
window.largePageReady = false;
window.largePageTimerRan = false;
window.largePageTimerDelay = null;
window.largePageTimerDuringBuild = false;
const largePageStartedAt = performance.now();
setTimeout(() => {
    window.largePageTimerRan = true;
    window.largePageTimerDelay = performance.now() - largePageStartedAt;
    window.largePageTimerDuringBuild = !window.largePageReady;
}, 100);
// Keep the measured DOM build in one task regardless of network chunk boundaries.
document.body.insertAdjacentHTML('beforeend', `"""
LARGE_PAGE = LARGE_PAGE_PREFIX + (b"<div class='filler'>filler</div>" * 20500) + b"""
<div id="batch-tail">Batched tail target</div>
`);
window.largePageReady = true;
</script>
"""


def tiny_png():
    def chunk(kind, data):
        return struct.pack(">I", len(data)) + kind + data + struct.pack(">I", zlib.crc32(kind + data) & 0xFFFFFFFF)

    header = struct.pack(">IIBBBBB", 1, 1, 8, 6, 0, 0, 0)
    pixels = zlib.compress(b"\0\x10\x20\x30\xff")
    return b"\x89PNG\r\n\x1a\n" + chunk(b"IHDR", header) + chunk(b"IDAT", pixels) + chunk(b"IEND", b"")


def remove_node_text_budget_page(path):
    prefix = b"<!doctype html><body>"
    target = b"<script>window.removeNodeTextBudgetTargetRan=true; /* literal_remove_node_text_sentinel */</script>"
    if path == "/remove-node-text-budget-elements":
        return prefix + (b"<script>void 0</script>" * 128) + target
    if path == "/remove-node-text-budget-source":
        statement = b"window.removeNodeTextOversizedRan=true; /*"
        suffix = b"*/"
        oversized = statement + (b"x" * (32769 - len(statement) - len(suffix))) + suffix
        return prefix + b"<script>" + oversized + b"</script>" + target
    if path == "/remove-node-text-budget-aggregate":
        comment = b"/*" + (b"x" * (32768 - len(b"/**/"))) + b"*/"
        return prefix + ((b"<script>" + comment + b"</script>") * 8) + target
    raise AssertionError(f"Unknown remove-node-text budget route: {path}")


class Handler(http.server.BaseHTTPRequestHandler):
    request_counts = {}
    request_counts_lock = threading.Lock()

    def do_GET(self):
        path = self.path.partition("?")[0]
        with self.request_counts_lock:
            self.request_counts[path] = self.request_counts.get(path, 0) + 1
        if path == "/hide-frame-parent":
            child_origin = f"http://127.0.0.1:{self.server.server_port}"
            body = f"""<!doctype html>
<div id="parent-specific" class="parent-only">parent specific</div>
<div id="parent-generic" class="generic-hide">parent generic</div>
<script>
window.childReports = Object.create(null);
addEventListener("message", event => {{
    if (event.data && event.data.kind === "cosmetic-hide-report")
        window.childReports[event.data.id] = event.data;
}});
</script>
<iframe id="frame-exempt" src="{child_origin}/hide-frame-exempt"></iframe>
<iframe id="frame-domain-negative" src="{child_origin}/hide-frame-domain-negative"></iframe>""".encode()
        elif path in ("/hide-frame-exempt", "/hide-frame-domain-negative"):
            element_id = "child-exempt-specific" if path.endswith("exempt") else "child-domain-specific"
            body = f"""<!doctype html>
<div id="child-specific" class="{element_id}">child specific</div>
<div id="child-generic" class="generic-hide">child generic</div>
<script>
parent.postMessage({{
    kind: "cosmetic-hide-report",
    id: "{element_id}",
    specificDisplay: getComputedStyle(document.getElementById("child-specific")).display,
    genericDisplay: getComputedStyle(document.getElementById("child-generic")).display,
}}, "*");
</script>""".encode()
        elif path in (
            "/remove-node-text-budget-elements",
            "/remove-node-text-budget-source",
            "/remove-node-text-budget-aggregate",
        ):
            body = remove_node_text_budget_page(path)
        elif path == "/remove-node-text-frame-parent":
            child_origin = f"http://127.0.0.1:{self.server.server_port}"
            body = f"""<!doctype html><body>
<script>window.removeNodeTextFrameParentRan = false;</script>
<script>window.removeNodeTextFrameParentRan = true; /* literal_remove_node_text_sentinel */</script>
<script>
window.removeNodeTextFrameReport = null;
addEventListener("message", event => {{
    if (event.data && event.data.kind === "remove-node-text-frame-report")
        window.removeNodeTextFrameReport = event.data;
}});
</script>
<iframe id="remove-node-text-frame" src="{child_origin}/remove-node-text-frame-child"></iframe>
</body>""".encode()
        elif path == "/remove-node-text-frame-child":
            body = b"""<!doctype html><body>
<script>window.removeNodeTextFrameChildRan = false;</script>
<script>window.removeNodeTextFrameChildRan = true; /* literal_remove_node_text_sentinel */</script>
<script>
parent.postMessage({kind: "remove-node-text-frame-report", ran: window.removeNodeTextFrameChildRan}, "*");
</script>
</body>"""
        elif path == "/prevent-xhr-frame-parent":
            child_origin = f"http://127.0.0.1:{self.server.server_port}"
            body = f"""<!doctype html><body>
<script>
window.preventXhrFrameResult = null;
addEventListener("message", event => {{
    if (event.data && event.data.kind === "prevent-xhr-frame-result")
        window.preventXhrFrameResult = event.data.result;
}});
</script>
<iframe src="{child_origin}/prevent-xhr-frame-child"></iframe>
</body>""".encode()
        elif path == "/prevent-xhr-frame-child":
            body = b"""<!doctype html><body><script>
const urls = ["/prevent-xhr-blocked-frame", "/prevent-xhr-regex-exception"];
const results = new Array(urls.length);
let remaining = urls.length;
urls.forEach((url, index) => {
    const xhr = new XMLHttpRequest();
    xhr.onloadend = () => {
        results[index] = {status: xhr.status, response: xhr.responseText};
        if (--remaining === 0)
            parent.postMessage({kind: "prevent-xhr-frame-result", result: results}, "*");
    };
    xhr.open("GET", url, true);
    xhr.send();
});
</script></body>"""
        else:
            body = {
                "/procedural": PROCEDURAL_PAGE,
                "/remove-node-text": REMOVE_NODE_TEXT_PAGE,
                "/remove-node-text-external": REMOVE_NODE_TEXT_EXTERNAL_PAGE,
                "/remove-node-text-external.js": REMOVE_NODE_TEXT_EXTERNAL_SCRIPT,
                "/prevent-xhr": b"<!doctype html><body>prevent-xhr fixture</body>",
                "/prevent-xhr-noarg": b"no-argument rule must stay inert",
                "/prevent-xhr-control": b"native-xhr-control",
                "/prevent-xhr-method": b"native-xhr-method-control",
                "/prevent-xhr-blocked": b"must-not-reach-server",
                "/prevent-xhr-blocked-reentrant": b"must-not-reach-server",
                "/prevent-xhr-blocked-unextensible": b"must-not-reach-server",
                "/prevent-xhr-blocked-own-response-type": b"must-not-reach-server",
                "/prevent-xhr-blocked-undefined-async": b"must-not-reach-server",
                "/prevent-xhr-blocked-url-object": b"must-not-reach-server",
                "/prevent-xhr-blocked-custom-url": b"must-not-reach-server",
                "/prevent-xhr-blocked-failed-reopen": b"must-not-reach-server",
                "/prevent-xhr-blocked-frame": b"frame-exception-native-control",
                "/prevent-xhr-regex-hit": b"regex match must not reach server",
                "/prevent-xhr-regex-case": b"case-insensitive regex must not reach server",
                "/prevent-xhr-regex-escape": b"escaped regex punctuation must not reach server",
                "/prevent-xhr-regex-exception": b"regex exception native control",
                "/prevent-xhr-regex-long-nonmatch": b"long nonmatching URL remains native",
                "/prevent-xhr-regex-worst-nonmatch": b"worst-case near-match remains native",
                "/prevent-xhr-regex-many-matches": b"repeated matching outputs must be suppressed",
                "/prevent-xhr-regex-unsupported": b"unsupported regex stays inert",
                "/picker": PICKER_PAGE,
                "/churn": CHURN_PAGE,
                "/churn-control": CHURN_PAGE,
                "/large": LARGE_PAGE,
                "/large-control": LARGE_PAGE,
                "/page-variable-hit": tiny_png(),
                "/escaped-resource-hit": tiny_png(),
                "/comment-resource-hit": tiny_png(),
            }.get(path)
        if body is None:
            self.send_error(404)
            return
        self.send_response(200)
        content_type = "image/png" if path.endswith("-hit") else "application/javascript" if path.endswith(".js") else "text/html"
        self.send_header("Content-Type", content_type)
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)

    @classmethod
    def count(cls, path):
        with cls.request_counts_lock:
            return cls.request_counts.get(path, 0)

    def log_message(self, format, *args):
        pass

    def do_POST(self):
        path = self.path.partition("?")[0]
        with self.request_counts_lock:
            self.request_counts[path] = self.request_counts.get(path, 0) + 1
        body = b"native-xhr-post-control"
        self.send_response(200)
        self.send_header("Content-Type", "text/plain")
        self.send_header("Cache-Control", "no-store")
        self.send_header("Content-Length", str(len(body)))
        self.end_headers()
        self.wfile.write(body)


FILTERS = "\n".join(
    [
        "localhost##.card:has-text(Sponsored)",
        "localhost##b:has-text(promo):upward(2)",
        "localhost##.gone:remove()",
        "localhost##p.styled:has-text(styled):style(color: rgb(255, 0, 0) !important)",
        "localhost###variable-resource:style(background-image: var(--tracker-image); color: rgb(1, 2, 3))",
        r"localhost###escaped-resource:style(background-image: u\72l('/escaped-resource-hit'); color: rgb(4, 5, 6))",
        r"localhost###comment-resource:style(background-image: u/**/rl('/comment-resource-hit'); color: rgb(7, 8, 9))",
        "localhost###regex-match:has-text(/spon(so)red/i):remove()",
        "localhost###regex-bomb:has-text(/^(a+)+$/):remove()",
        "localhost###xpath-child:xpath(..):remove()",
        "localhost###batch-tail:has-text(Batched tail):remove()",
        "localhost###attribute-target:matches-attr(data-ad=present)",
        "localhost###style-target:matches-css(color: rgb(1, 2, 3))",
        "localhost###media-target:matches-media((max-width: 700px))",
        "localhost###media-initial-target:matches-media((min-width: 800px))",
        "localhost##+js(set, adsEnabled, false)",
        "localhost##+js(nostif, adTimer)",
        "localhost##+js(aopr, blockedRead)",
        "localhost##+js(remove-node-text, script, literal_remove_node_text_sentinel)",
        "localhost##+js(no-xhr-if, url:/prevent-xhr-blocked method:GET)",
        "localhost##+js(no-xhr-if, /prevent-xhr-regex-hit|not-a-match/)",
        "localhost##+js(no-xhr-if, /PREVENT-XHR-REGEX-CASE/i)",
        "localhost##+js(no-xhr-if, /z|zz|zzz|zzzz|zzzzz|zzzzzz|zzzzzzz|zzzzzzzz|zzzzzzzzz|zzzzzzzzzz|zzzzzzzzzzz|zzzzzzzzzzzz|zzzzzzzzzzzzz|zzzzzzzzzzzzzz|zzzzzzzzzzzzzzz|zzzzzzzzzzzzzzzz/)",
        "localhost##+js(no-xhr-if, /abcdefghijk0|abcdefghijk1|abcdefghijk2|abcdefghijk3|abcdefghijk4|abcdefghijk5|abcdefghijk6|abcdefghijk7|abcdefghijk8|abcdefghijk9|abcdefghijka|abcdefghijkb|abcdefghijkc|abcdefghijkd|abcdefghijke|abcdefghijkf/i)",
        r"localhost##+js(no-xhr-if, /\/prevent-xhr-regex-escape|not-a-match/)",
        "localhost##+js(no-xhr-if, /prevent-xhr-regex-unsupported.*/)",
        r"127.0.0.1##+js(no-xhr-if, /prevent-xhr-regex-exception|not-a-match/)",
        "localhost##+js(no-xhr-if)",
        "127.0.0.1#@#+js(no-xhr-if, url:/prevent-xhr-blocked method:GET)",
        r"127.0.0.1#@#+js(no-xhr-if, /prevent-xhr-regex-exception|not-a-match/)",
        "127.0.0.1#@#+js(remove-node-text, script, literal_remove_node_text_sentinel)",
    ]
)


def cosmetic_hide_frame_filters(server_port):
    return "\n".join(
        [
            # Path-anchored exceptions let the two children test separate contexts on one host.
            "localhost##.parent-only",
            "127.0.0.1##.child-exempt-specific",
            "127.0.0.1##.child-domain-specific",
            "##.generic-hide",
            f"@@|http://127.0.0.1:{server_port}/hide-frame-exempt^$specifichide",
            f"@@|http://127.0.0.1:{server_port}/hide-frame-domain-negative^$specifichide,domain=localhost",
        ]
    )


def main():
    with tempfile.TemporaryDirectory() as directory:
        server = http.server.ThreadingHTTPServer(("127.0.0.1", 0), Handler)
        threading.Thread(target=server.serve_forever, daemon=True).start()
        server_port = server.server_port
        origin = f"http://localhost:{server_port}"
        profile = Path(directory)
        (profile / "config").mkdir()
        settings_path = profile / "config" / "Settings.json"
        settings_path.write_text(
            json.dumps(
                {
                    "contentBlockers": {
                        "enabled": True,
                        "builtInLists": {"easyList": False},
                        "customFilters": FILTERS + "\n" + cosmetic_hide_frame_filters(server_port),
                    }
                }
            )
        )
        process, port = helpers["launch_webdriver"](sys.argv[1], "--headless", "--profile-path", directory)
        session = None
        try:
            status, payload, raw = request(
                port,
                "POST",
                "/session",
                {"capabilities": {"alwaysMatch": {"ladybird:headless": True, "ladybird:enableTestHooks": True}}},
            )
            assert status == 200, raw
            session = payload["value"]["sessionId"]

            def command(path, body=None, method="POST"):
                status, payload, raw = request(port, method, f"/session/{session}/{path}", body)
                assert status == 200, f"{path}: {raw}"
                return payload["value"]

            def script(source, *args):
                return command("execute/sync", {"script": source, "args": list(args)})

            def wait_for(source, description, timeout=10):
                deadline = time.monotonic() + timeout
                last = None
                while time.monotonic() < deadline:
                    last = script(source)
                    if last is True:
                        return
                    time.sleep(0.1)
                raise AssertionError(f"Timed out waiting for {description}: {last}")

            command("timeouts", {"script": 30000})

            original_rect = command("window/rect", method="GET")
            command("window/rect", {"width": 900, "height": 700})

            # Procedural filters and scriptlets.
            command("url", {"url": f"{origin}/procedural"})
            wait_for(
                "return getComputedStyle(document.getElementById('sponsored')).display === 'none'",
                "has-text to hide the sponsored card",
            )
            wait_for(
                "return document.getElementById('attribute-target').getAttribute('data-ad') === 'present'",
                "the watched attribute to change",
            )
            wait_for(
                "return getComputedStyle(document.getElementById('attribute-target')).display === 'none'",
                "literal matches-attr to apply after its attribute changes",
            )
            wait_for(
                "return getComputedStyle(document.getElementById('style-target')).display === 'none'",
                "matches-css to apply after inline style changes",
            )
            assert script("return getComputedStyle(document.getElementById('media-target')).display") != "none"
            wait_for(
                "return getComputedStyle(document.getElementById('media-initial-target')).display === 'none'",
                "matches-media predicate to match at the initial viewport",
            )
            command("window/rect", {"width": 600, "height": 700})
            try:
                wait_for(
                    "return getComputedStyle(document.getElementById('media-target')).display === 'none'",
                    "matches-media to apply after a viewport change",
                )
            except AssertionError as error:
                media_state = script("return [innerWidth, matchMedia('(max-width: 700px)').matches, window.mediaProbeChangeCount, getComputedStyle(document.getElementById('media-target')).display]")
                raise AssertionError(f"{error}; post-resize media state={media_state}") from error
            # Procedural actions are intentionally one-way: the current runtime does not restore inline effects
            # when a predicate stops matching, and :remove() cannot restore a deleted node.
            command("window/rect", {"width": 900, "height": 700})
            time.sleep(0.2)
            assert script("return getComputedStyle(document.getElementById('media-target')).display") == "none"
            wait_for("return document.getElementById('late') !== null", "the late card to be inserted")
            wait_for(
                "return getComputedStyle(document.getElementById('late')).display === 'none'",
                "has-text to hide a card added after load",
            )
            wait_for(
                "return getComputedStyle(document.getElementById('wrap')).display === 'none'"
                " && document.getElementById('gone') === null"
                " && getComputedStyle(document.getElementById('styled')).color === 'rgb(255, 0, 0)'",
                "upward, remove, and procedural style actions to complete",
                timeout=10,
            )

            state = script(
                """
                const display = id => getComputedStyle(document.getElementById(id)).display;
                return {
                    news: display('news'),
                    wrap: display('wrap'),
                    keep: display('keep'),
                    gone: document.getElementById('gone') === null,
                    styled: getComputedStyle(document.getElementById('styled')).color,
                    variableResourceColor: getComputedStyle(document.getElementById('variable-resource')).color,
                    variableResourceImage: getComputedStyle(document.getElementById('variable-resource')).backgroundImage,
                    escapedResourceColor: getComputedStyle(document.getElementById('escaped-resource')).color,
                    escapedResourceImage: getComputedStyle(document.getElementById('escaped-resource')).backgroundImage,
                    commentResourceColor: getComputedStyle(document.getElementById('comment-resource')).color,
                    commentResourceImage: getComputedStyle(document.getElementById('comment-resource')).backgroundImage,
                    seenAdsEnabled: window.seenAdsEnabled,
                    adTimerRan: window.adTimerRan,
                    controlTimerRan: window.controlTimerRan,
                    readAborted: window.readAborted,
                    regexMatchExists: document.getElementById('regex-match') !== null,
                    regexBombExists: document.getElementById('regex-bomb') !== null,
                    xpathChildExists: document.getElementById('xpath-child') !== null,
                    xpathParentExists: document.getElementById('xpath-parent') !== null,
                    proceduralLaterTaskRan: window.proceduralLaterTaskRan,
                    proceduralLaterTaskDelay: window.proceduralLaterTaskDelay,
                    proceduralHeartbeat: window.proceduralHeartbeat,
                };
                """
            )
            assert state["news"] != "none", state
            assert state["keep"] != "none", state
            assert state["wrap"] == "none", state
            assert state["gone"] is True, state
            assert state["styled"] == "rgb(255, 0, 0)", state
            time.sleep(0.3)
            resource_hits = {
                path: Handler.count(path)
                for path in ("/page-variable-hit", "/escaped-resource-hit", "/comment-resource-hit")
            }
            assert all(count == 0 for count in resource_hits.values()), resource_hits
            assert state["variableResourceColor"] == "rgb(1, 2, 3)", state
            assert state["variableResourceImage"] == "none", state
            assert state["escapedResourceColor"] == "rgb(4, 5, 6)", state
            assert state["escapedResourceImage"] == "none", state
            assert state["commentResourceColor"] == "rgb(7, 8, 9)", state
            assert state["commentResourceImage"] == "none", state
            assert state["seenAdsEnabled"] == "boolean:false", state
            assert state["controlTimerRan"] is True, state
            assert state["adTimerRan"] is False, state
            assert state["readAborted"] == "aborted", state
            assert state["regexMatchExists"] is True, state
            assert state["regexBombExists"] is True, state
            assert state["xpathChildExists"] is True and state["xpathParentExists"] is True, state
            assert state["proceduralLaterTaskRan"] is True and state["proceduralLaterTaskDelay"] < 1500 and state["proceduralHeartbeat"] > 0, state

            # The literal remove-node-text subset runs before source capture for parser-inserted
            # and dynamically connected inline scripts. The same exact filter is excepted for
            # the 127.0.0.1 document, which must execute both matching scripts.
            command("url", {"url": f"{origin}/remove-node-text"})
            wait_for("return window.removeNodeTextControlRan === true", "the nonmatching inline control script")
            try:
                wait_for(
                    "const node = document.getElementById('remove-node-text-dynamic-target');"
                    "return node !== null && node.textContent === '';",
                    "the dynamic matching script text to be cleared before preparation",
                )
            except AssertionError as error:
                dynamic_state = script(
                    "const node = document.getElementById('remove-node-text-dynamic-target');"
                    "return {present: node !== null, textLength: node === null ? null : node.textContent.length,"
                    "ran: window.removeNodeTextDynamicTargetRan};"
                )
                raise AssertionError(f"{error}; dynamic state={dynamic_state}") from error
            assert script("return window.removeNodeTextParserTargetRan") is False
            assert script("return window.removeNodeTextDynamicTargetRan") is False

            command("url", {"url": f"http://127.0.0.1:{server.server_port}/remove-node-text"})
            wait_for("return window.removeNodeTextParserTargetRan === true", "the excepted parser script to execute")
            wait_for("return window.removeNodeTextDynamicTargetRan === true", "the excepted dynamic script to execute")

            command("url", {"url": f"{origin}/remove-node-text-external"})
            wait_for("return window.removeNodeTextExternalRan === true", "an external src script to remain unchanged")

            # The localhost parent has no matching exception and loses its matching inline
            # script; its cross-host 127.0.0.1 child uses that child's own document URL, so
            # the child's host exception preserves the same script text.
            command("url", {"url": f"{origin}/remove-node-text-frame-parent"})
            wait_for("return window.removeNodeTextFrameReport !== null", "the child frame scriptlet report")
            frame_scriptlet_state = script(
                "return {parentRan: window.removeNodeTextFrameParentRan, child: window.removeNodeTextFrameReport};"
            )
            assert frame_scriptlet_state["parentRan"] is False, frame_scriptlet_state
            assert frame_scriptlet_state["child"]["ran"] is True, frame_scriptlet_state

            # Literal prevent-xhr intercepts only the matching GET URL. It returns empty
            # responses in each supported XHR responseType and leaves method/URL controls native.
            command("url", {"url": f"{origin}/prevent-xhr"})
            script(
                """
                const preventXhrRegistry = XMLHttpRequest.prototype[Symbol.for("ladybird.prevent-xhr.state")];
                const malformedRegistrationResults = typeof preventXhrRegistry === "function"
                    ? [preventXhrRegistry([]), preventXhrRegistry([["url", {}]])]
                    : [];
                const exposesRules = preventXhrRegistry != null && Object.hasOwn(preventXhrRegistry, "rules");
                const exposesNative = preventXhrRegistry != null && Object.hasOwn(preventXhrRegistry, "native");
                if (typeof preventXhrRegistry === "function") {
                    // Page code can discover only a registrar, not private rules or native methods.
                    preventXhrRegistry.rules = [];
                    preventXhrRegistry.native = {send() { throw new Error("tampered"); }};
                }
                window.preventXhrRegistryProbe = {
                    isFunction: typeof preventXhrRegistry === "function",
                    exposesRules,
                    exposesNative,
                    malformedRegistrationResults,
                };
                window.preventXhrProbe = {results: [], readyStates: [], abortEvents: [], events: []};
                let xhrMicrotaskRan = false;
                const types = ["", "json", "arraybuffer", "blob", "document"];
                for (const type of types) {
                    const xhr = new XMLHttpRequest();
                    if (!type) xhr.addEventListener("readystatechange", () => {
                        window.preventXhrProbe.readyStates.push(xhr.readyState);
                        window.preventXhrProbe.events.push(`readystatechange:${xhr.readyState}:${xhrMicrotaskRan}`);
                    });
                    if (!type) xhr.addEventListener("load", () => window.preventXhrProbe.events.push(`load:${xhrMicrotaskRan}`));
                    xhr.addEventListener("loadend", () => {
                        if (!type) window.preventXhrProbe.events.push(`loadend:${xhrMicrotaskRan}`);
                        let summary;
                        if (type === "json") summary = xhr.response && Object.keys(xhr.response).length === 0;
                        else if (type === "arraybuffer") summary = xhr.response instanceof ArrayBuffer && xhr.response.byteLength === 0;
                        else if (type === "blob") summary = xhr.response instanceof Blob && xhr.response.size === 0;
                        else if (type === "document") summary = xhr.response instanceof Document && xhr.response.documentElement !== null;
                        else summary = xhr.responseText === "";
                        let responseTextError = null;
                        if (type) {
                            try { void xhr.responseText; } catch (error) { responseTextError = error.name; }
                        }
                        window.preventXhrProbe.results.push({type, status: xhr.status, statusText: xhr.statusText, summary,
                            responseTextError, contentType: xhr.getResponseHeader("content-type"), length: xhr.getResponseHeader("content-length"),
                            responseURL: xhr.responseURL, responseXMLIsResponse: xhr.responseXML === xhr.response});
                    });
                    xhr.open("GET", "/prevent-xhr-blocked#xhr-fixture", true);
                    if (type) xhr.responseType = type;
                    xhr.send();
                    if (!type)
                        Promise.resolve().then(() => xhrMicrotaskRan = true);
                }
                const sync = new XMLHttpRequest();
                sync.open("GET", "/prevent-xhr-blocked", false);
                sync.send();
                window.preventXhrProbe.sync = {readyState: sync.readyState, status: sync.status, response: sync.responseText};

                const undefinedAsync = new XMLHttpRequest();
                undefinedAsync.open("GET", "/prevent-xhr-blocked-undefined-async", undefined);
                window.preventXhrProbe.undefinedAsyncImmediately = undefinedAsync.readyState === undefinedAsync.OPENED;
                undefinedAsync.addEventListener("loadend", () => window.preventXhrProbe.undefinedAsync = {status: undefinedAsync.status});
                undefinedAsync.send();

                const urlObject = new XMLHttpRequest();
                urlObject.open(new String("GET"), new URL("/prevent-xhr-blocked-url-object", location.href), true);
                urlObject.addEventListener("loadend", () => window.preventXhrProbe.urlObject = {status: urlObject.status});
                urlObject.send();
                window.preventXhrProbe.customUrlCoercions = 0;
                const customUrl = {toString() { ++window.preventXhrProbe.customUrlCoercions; return "/prevent-xhr-blocked-custom-url"; }};
                const customUrlXhr = new XMLHttpRequest();
                customUrlXhr.open("GET", customUrl, true);
                customUrlXhr.addEventListener("loadend", () => window.preventXhrProbe.customUrl = {status: customUrlXhr.status});
                customUrlXhr.send();

                const failedReopen = new XMLHttpRequest();
                failedReopen.open("GET", "/prevent-xhr-blocked-failed-reopen", true);
                try { failedReopen.open("CONNECT", "/invalid-reopen", true); }
                catch (error) { window.preventXhrProbe.failedReopenError = error.name; }
                failedReopen.addEventListener("loadend", () => window.preventXhrProbe.failedReopen = {status: failedReopen.status});
                failedReopen.send();

                const aborted = new XMLHttpRequest();
                aborted.open("GET", "/prevent-xhr-blocked", true);
                aborted.addEventListener("load", () => window.preventXhrProbe.abortEvents.push("load"));
                aborted.addEventListener("abort", () => window.preventXhrProbe.abortEvents.push("abort"));
                aborted.addEventListener("loadend", () => window.preventXhrProbe.abortEvents.push("loadend"));
                aborted.send();
                aborted.abort();

                const reentrant = new XMLHttpRequest();
                let reentrantSent = false;
                reentrant.addEventListener("readystatechange", () => {
                    if (reentrant.readyState === reentrant.OPENED && !reentrantSent) {
                        reentrantSent = true;
                        reentrant.send();
                    }
                });
                reentrant.addEventListener("loadend", () => window.preventXhrProbe.reentrant = {sent: reentrantSent, status: reentrant.status});
                reentrant.open("GET", "/prevent-xhr-blocked-reentrant", true);

                const unextensible = new XMLHttpRequest();
                Object.preventExtensions(unextensible);
                unextensible.open("GET", "/prevent-xhr-blocked-unextensible", true);
                try { unextensible.send(); } catch (error) { window.preventXhrProbe.unextensibleError = error.name; }
                const ownResponseType = new XMLHttpRequest();
                Object.defineProperty(ownResponseType, "responseType", {value: "vendor-specific", configurable: true});
                ownResponseType.open("GET", "/prevent-xhr-blocked-own-response-type", true);
                try { ownResponseType.send(); } catch (error) { window.preventXhrProbe.ownResponseTypeError = error.name; }

                const control = new XMLHttpRequest();
                control.open("GET", "/prevent-xhr-control", true);
                control.addEventListener("loadend", () => window.preventXhrProbe.control = {status: control.status, body: control.responseText});
                control.send();
                const methodControl = new XMLHttpRequest();
                methodControl.open("POST", "/prevent-xhr-blocked", true);
                methodControl.addEventListener("loadend", () => window.preventXhrProbe.methodControl = {status: methodControl.status, body: methodControl.responseText});
                methodControl.send("control");
                const lowercaseMethodControl = new XMLHttpRequest();
                lowercaseMethodControl.open("get", "/prevent-xhr-blocked", true);
                lowercaseMethodControl.addEventListener("loadend", () => window.preventXhrProbe.lowercaseMethodControl = {status: lowercaseMethodControl.status, body: lowercaseMethodControl.responseText});
                lowercaseMethodControl.send();
                """
            )
            dead_port = helpers["unused_port"]()
            script(
                f"""
                const errorXhr = new XMLHttpRequest();
                window.preventXhrProbe.networkError = [];
                errorXhr.addEventListener("error", () => window.preventXhrProbe.networkError.push("error"));
                errorXhr.addEventListener("load", () => window.preventXhrProbe.networkError.push("load"));
                errorXhr.addEventListener("loadend", () => {{
                    window.preventXhrProbe.networkError.push("loadend");
                    window.preventXhrProbe.networkErrorStatus = errorXhr.status;
                }});
                errorXhr.open("GET", "http://127.0.0.1:{dead_port}/closed", true);
                errorXhr.send();
                const noArgument = new XMLHttpRequest();
                noArgument.open("GET", "/prevent-xhr-noarg", true);
                noArgument.addEventListener("loadend", () => window.preventXhrProbe.noArgument = {{status: noArgument.status, body: noArgument.responseText}});
                noArgument.send();
                const regexResults = [];
                let completedRegexRequests = 0;
                const regexRequests = [
                    "/prevent-xhr-regex-hit",
                    "/prevent-xhr-regex-case",
                    "/prevent-xhr-regex-escape",
                    "/prevent-xhr-regex-long-nonmatch?" + "y".repeat(32768),
                    "/prevent-xhr-regex-worst-nonmatch?" + "abcdefghijkg".repeat(2730) + "x",
                    "/prevent-xhr-regex-many-matches?" + "z".repeat(32768),
                    "/prevent-xhr-regex-unsupported",
                ];
                regexRequests.forEach((url, requestIndex) => {{
                    const xhr = new XMLHttpRequest();
                    xhr.onloadend = () => {{
                        regexResults[requestIndex] = {{status: xhr.status, body: xhr.responseText}};
                        if (++completedRegexRequests === regexRequests.length)
                            window.preventXhrProbe.regexResults = regexResults;
                    }};
                    xhr.open("GET", url, true);
                    xhr.send();
                }});
                const originalIncludes = String.prototype.includes;
                const originalCharCodeAt = String.prototype.charCodeAt;
                const originalMapGet = Map.prototype.get;
                try {{
                    String.prototype.includes = () => false;
                    String.prototype.charCodeAt = () => 0;
                    Map.prototype.get = () => undefined;
                    const tampered = new XMLHttpRequest();
                    tampered.onloadend = () => window.preventXhrProbe.intrinsicsTampered = {{status: tampered.status, body: tampered.responseText}};
                    tampered.open("GET", "/prevent-xhr-regex-hit", true);
                    tampered.send();
                }} finally {{
                    String.prototype.includes = originalIncludes;
                    String.prototype.charCodeAt = originalCharCodeAt;
                    Map.prototype.get = originalMapGet;
                }}
                """
            )
            wait_for(
                "return window.preventXhrProbe.results.length === 5 && window.preventXhrProbe.regexResults !== undefined && window.preventXhrProbe.intrinsicsTampered !== undefined && window.preventXhrProbe.reentrant !== undefined && window.preventXhrProbe.undefinedAsync !== undefined && window.preventXhrProbe.urlObject !== undefined && window.preventXhrProbe.customUrl !== undefined && window.preventXhrProbe.failedReopen !== undefined && window.preventXhrProbe.control !== undefined && window.preventXhrProbe.methodControl !== undefined && window.preventXhrProbe.lowercaseMethodControl !== undefined && window.preventXhrProbe.abortEvents.includes('abort') && window.preventXhrProbe.networkError.includes('error') && window.preventXhrProbe.noArgument !== undefined",
                "the intercepted and native XHR controls to complete",
            )
            xhr_probe = script("return window.preventXhrProbe")
            registry_probe = script("return window.preventXhrRegistryProbe")
            assert registry_probe == {
                "isFunction": True,
                "exposesRules": False,
                "exposesNative": False,
                "malformedRegistrationResults": [False, False],
            }, registry_probe
            assert [entry["type"] for entry in xhr_probe["results"]] == ["", "json", "arraybuffer", "blob", "document"], xhr_probe
            assert all(entry["status"] == 200 and entry["summary"] for entry in xhr_probe["results"]), xhr_probe
            assert all(entry["responseTextError"] == "InvalidStateError" for entry in xhr_probe["results"] if entry["type"]), xhr_probe
            assert xhr_probe["results"][0]["statusText"] == "OK", xhr_probe
            assert xhr_probe["results"][0]["contentType"] == "text/plain" and xhr_probe["results"][0]["length"] == "0", xhr_probe
            assert xhr_probe["results"][0]["responseURL"] == f"{origin}/prevent-xhr-blocked", xhr_probe
            assert xhr_probe["results"][0]["responseXMLIsResponse"] is False, xhr_probe
            assert xhr_probe["results"][1]["length"] == "2", xhr_probe
            assert all(entry["length"] == "0" for entry in xhr_probe["results"][2:]), xhr_probe
            assert xhr_probe["results"][4]["responseXMLIsResponse"] is True, xhr_probe
            assert xhr_probe["readyStates"] == [1, 2, 3, 4], xhr_probe
            assert xhr_probe["events"] == ["readystatechange:1:false", "readystatechange:2:true", "readystatechange:3:true", "readystatechange:4:true", "load:true", "loadend:true"], xhr_probe
            assert xhr_probe["sync"] == {"readyState": 4, "status": 200, "response": ""}, xhr_probe
            assert xhr_probe["undefinedAsyncImmediately"] is True and xhr_probe["undefinedAsync"] == {"status": 200}, xhr_probe
            assert xhr_probe["urlObject"] == {"status": 200}, xhr_probe
            assert xhr_probe["customUrl"] == {"status": 200} and xhr_probe["customUrlCoercions"] == 1, xhr_probe
            assert xhr_probe["failedReopenError"] and xhr_probe["failedReopen"] == {"status": 200}, xhr_probe
            assert xhr_probe["abortEvents"] == ["abort", "loadend"], xhr_probe
            assert xhr_probe["reentrant"] == {"sent": True, "status": 200}, xhr_probe
            assert xhr_probe["unextensibleError"] == "NetworkError", xhr_probe
            assert xhr_probe["ownResponseTypeError"] == "NetworkError", xhr_probe
            assert xhr_probe["control"] == {"status": 200, "body": "native-xhr-control"}, xhr_probe
            assert xhr_probe["methodControl"] == {"status": 200, "body": "native-xhr-post-control"}, xhr_probe
            # uBO's prevent-xhr matcher sees the original open() method argument; it does not
            # uppercase-normalize a lowercase spelling before matching `method:GET`.
            assert xhr_probe["lowercaseMethodControl"] == {"status": 200, "body": "must-not-reach-server"}, xhr_probe
            assert xhr_probe["networkError"] == ["error", "loadend"] and xhr_probe["networkErrorStatus"] == 0, xhr_probe
            assert xhr_probe["noArgument"] == {"status": 200, "body": "no-argument rule must stay inert"}, xhr_probe
            assert len(xhr_probe["regexResults"]) == 7 and all(entry["status"] == 200 for entry in xhr_probe["regexResults"]), xhr_probe
            assert xhr_probe["regexResults"][:3] == [{"status": 200, "body": ""}] * 3, xhr_probe
            assert xhr_probe["regexResults"][3] == {"status": 200, "body": "long nonmatching URL remains native"}, xhr_probe
            assert xhr_probe["regexResults"][4] == {"status": 200, "body": "worst-case near-match remains native"}, xhr_probe
            assert xhr_probe["regexResults"][5] == {"status": 200, "body": ""}, xhr_probe
            assert xhr_probe["regexResults"][6] == {"status": 200, "body": "unsupported regex stays inert"}, xhr_probe
            assert xhr_probe["intrinsicsTampered"] == {"status": 200, "body": ""}, xhr_probe
            assert Handler.count("/prevent-xhr-blocked") == 2, "the nonmatching POST and lowercase-method GET should reach the server"
            assert Handler.count("/prevent-xhr-blocked-reentrant") == 0
            assert Handler.count("/prevent-xhr-blocked-unextensible") == 0
            assert Handler.count("/prevent-xhr-blocked-own-response-type") == 0
            for path in (
                "/prevent-xhr-blocked-undefined-async",
                "/prevent-xhr-blocked-url-object",
                "/prevent-xhr-blocked-custom-url",
                "/prevent-xhr-blocked-failed-reopen",
            ):
                assert Handler.count(path) == 0, (path, Handler.count(path))
            assert Handler.count("/prevent-xhr-control") == 1
            assert Handler.count("/prevent-xhr-noarg") == 1
            for path in ("/prevent-xhr-regex-hit", "/prevent-xhr-regex-case", "/prevent-xhr-regex-escape"):
                assert Handler.count(path) == 0, (path, Handler.count(path))
            assert Handler.count("/prevent-xhr-regex-long-nonmatch") == 1
            assert Handler.count("/prevent-xhr-regex-worst-nonmatch") == 1
            assert Handler.count("/prevent-xhr-regex-many-matches") == 0
            assert Handler.count("/prevent-xhr-regex-unsupported") == 1

            # The cross-host child has an exact scriptlet exception, so its otherwise matching
            # request reaches the local server. The localhost parent policy is not inherited.
            command("url", {"url": f"{origin}/prevent-xhr-frame-parent"})
            wait_for("return window.preventXhrFrameResult !== null", "the XHR exception frame control")
            frame_xhr_result = script("return window.preventXhrFrameResult")
            assert frame_xhr_result == [
                {"status": 200, "response": "frame-exception-native-control"},
                {"status": 200, "response": "regex exception native control"},
            ], frame_xhr_result
            assert Handler.count("/prevent-xhr-blocked-frame") == 1
            assert Handler.count("/prevent-xhr-regex-exception") == 1

            # Scan bounds intentionally stop work for later scripts. These assertions pin the
            # disclosed streaming limitation: when the element, single-source, or aggregate
            # budget is exceeded, later matching script text can execute unfiltered.
            for budget_path in (
                "/remove-node-text-budget-elements",
                "/remove-node-text-budget-source",
                "/remove-node-text-budget-aggregate",
            ):
                command("url", {"url": f"{origin}{budget_path}"})
                wait_for(
                    "return window.removeNodeTextBudgetTargetRan === true",
                    f"the documented unfiltered tail after {budget_path.rsplit('-', 1)[-1]} budget exhaustion",
                )
                if budget_path.endswith("budget-source"):
                    wait_for("return window.removeNodeTextOversizedRan === true", "the oversized inline source to execute")

            # Each subdocument's own URL is the cosmetic exception request and document origin,
            # matching uBO's per-frame FrameStore behavior. The top-level origin must not leak into
            # the child decision: the domain=localhost exception below does not match its 127.0.0.1
            # frame origin, while the path-specific exception disables only that other child.
            command("url", {"url": f"{origin}/hide-frame-parent"})
            wait_for(
                "return window.childReports['child-exempt-specific'] !== undefined"
                " && window.childReports['child-domain-specific'] !== undefined",
                "cross-origin frame cosmetic reports",
            )
            frame_state = script(
                "return {"
                "parentSpecific: getComputedStyle(document.getElementById('parent-specific')).display,"
                "parentGeneric: getComputedStyle(document.getElementById('parent-generic')).display,"
                "exempt: window.childReports['child-exempt-specific'],"
                "domainNegative: window.childReports['child-domain-specific']"
                "}"
            )
            assert frame_state["parentSpecific"] == "none", frame_state
            assert frame_state["parentGeneric"] == "none", frame_state
            assert frame_state["exempt"]["specificDisplay"] != "none", frame_state
            assert frame_state["exempt"]["genericDisplay"] == "none", frame_state
            assert frame_state["domainNegative"]["specificDisplay"] == "none", frame_state
            assert frame_state["domainNegative"]["genericDisplay"] == "none", frame_state

            # The matching element is after more than the former 20k candidate batch.
            # Matching must resume in later tasks instead of silently truncating the tail.
            command("url", {"url": f"http://127.0.0.1:{server.server_port}/large-control"})
            wait_for("return window.largePageReady === true && window.largePageTimerRan === true", "unfiltered large-page control")
            large_page_counts = script("return [document.querySelectorAll('.filler').length, document.body.children.length]")
            assert large_page_counts[0] == 20500, large_page_counts
            control_state = script("return [window.largePageTimerRan, window.largePageTimerDelay, window.largePageTimerDuringBuild]")
            assert control_state[0] is True and control_state[2] is False, control_state

            command("url", {"url": f"{origin}/large"})
            wait_for("return window.largePageReady === true && window.largePageTimerRan === true", "filtered large-page construction")
            large_page_counts = script("return [document.querySelectorAll('.filler').length, document.body.children.length]")
            assert large_page_counts[0] == 20500, large_page_counts
            wait_for(
                "return document.getElementById('batch-tail') === null",
                "procedural matching to resume through the large document tail",
                timeout=20,
            )
            large_state = script("return [window.largePageTimerRan, window.largePageTimerDelay, window.largePageTimerDuringBuild]")
            assert large_state[0] is True and large_state[2] is False, large_state
            assert large_state[1] - control_state[1] < 1500, (control_state, large_state)

            # Matched no-filter control for the same mutation workload, to separate page-side mutation cost from
            # procedural evaluator work.
            command("url", {"url": f"http://127.0.0.1:{server.server_port}/churn-control"})
            wait_for("return window.ticks >= 5", "unfiltered mutation control to start")
            control_first = script("return window.ticks")
            time.sleep(1.5)
            control_second = script("return window.ticks")
            control_ticks = control_second - control_first

            # Bounded re-evaluation under constant mutations: the page keeps running and the filter still applies.
            command("url", {"url": f"{origin}/churn"})
            wait_for(
                "return getComputedStyle(document.getElementById('churn-target')).display === 'none'",
                "has-text to hide the target on a mutation-heavy page",
            )
            first = script("return window.ticks")
            time.sleep(1.5)
            second = script("return window.ticks")
            filtered_ticks = second - first
            print(f"mutation ticks in 1.5s: no-filter={control_ticks}, filtered={filtered_ticks}")
            assert filtered_ticks > 50, (control_ticks, first, second)

            # Element picker: pick, preview, save to personal filters.
            def click_at(element_id):
                rect = script(
                    "const r = document.getElementById(arguments[0]).getBoundingClientRect();"
                    "return [Math.round(r.left + r.width / 2), Math.round(r.top + r.height / 2)];",
                    element_id,
                )
                command(
                    "actions",
                    {
                        "actions": [
                            {
                                "type": "pointer",
                                "id": "mouse",
                                "parameters": {"pointerType": "mouse"},
                                "actions": [
                                    {"type": "pointerMove", "x": rect[0], "y": rect[1], "origin": "viewport"},
                                    {"type": "pointerDown", "button": 0},
                                    {"type": "pointerUp", "button": 0},
                                ],
                            }
                        ]
                    },
                )

            def press(key):
                command(
                    "actions",
                    {
                        "actions": [
                            {
                                "type": "key",
                                "id": "keyboard",
                                "actions": [{"type": "keyDown", "value": key}, {"type": "keyUp", "value": key}],
                            }
                        ]
                    },
                )

            def custom_filters():
                return json.loads(settings_path.read_text()).get("contentBlockers", {}).get("customFilters", "")

            def picker_open():
                return script("return document.querySelector('[data-ladybird-element-picker]') !== null")

            command("url", {"url": f"{origin}/picker"})

            # Cancel stores nothing.
            command("ladybird/start-element-picker", {"mode": "pick"})
            assert picker_open()
            click_at("advert")
            press("")  # Escape
            assert not picker_open()
            assert "#advert" not in custom_filters()

            # Pick and create.
            command("ladybird/start-element-picker", {"mode": "pick"})
            click_at("advert")
            press("")  # Enter
            wait_for(
                "return getComputedStyle(document.getElementById('advert')).display === 'none'",
                "the picked element to be hidden",
            )
            deadline = time.monotonic() + 10
            while "localhost###advert" not in custom_filters() and time.monotonic() < deadline:
                time.sleep(0.1)
            assert "localhost###advert" in custom_filters(), custom_filters()
            assert FILTERS.splitlines()[0] in custom_filters()

            # The saved rule applies after a reload, without the picker.
            command("refresh", {})
            wait_for(
                "return getComputedStyle(document.getElementById('advert')).display === 'none'"
                " && getComputedStyle(document.getElementById('other')).display !== 'none'",
                "the saved picker rule to apply after reload",
            )

            # Zapper removes elements temporarily and stores nothing.
            before = custom_filters()
            command("ladybird/start-element-picker", {"mode": "zap"})
            click_at("zapme")
            assert script("return document.getElementById('zapme') === null")
            press("")
            assert not picker_open()
            assert custom_filters() == before
            command("refresh", {})
            wait_for("return document.getElementById('zapme') !== null", "the zapped element to return after reload")
        finally:
            if session is not None and "original_rect" in locals():
                try:
                    request(port, "POST", f"/session/{session}/window/rect", original_rect)
                except Exception:
                    pass
            if session is not None:
                request(port, "DELETE", f"/session/{session}")
            process.terminate()
            process.wait(timeout=30)
            server.shutdown()
    print("PASS")


if __name__ == "__main__":
    main()
