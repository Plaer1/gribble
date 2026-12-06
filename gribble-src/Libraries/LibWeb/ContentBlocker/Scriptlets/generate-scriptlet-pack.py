#!/usr/bin/env python3
#
# Copyright (c) 2026-present, the Ladybird developers.
#
# SPDX-License-Identifier: BSD-2-Clause
#
# Builds Base/res/ladybird/content-blocking/scriptlet-resources.json from the scriptlet sources in this directory.
# The browser merges that pack with redirect resources at startup. Executable payload changes must also update
# Libraries/LibFetch/ContentBlocker/Rust/scriptlet-resource-manifest.json and rebuild the browser before admission.

import base64
import json
import re
import sys

from pathlib import Path

# (resource name, source file, kind, aliases, dependencies). Names and aliases follow uBlock Origin's scriptlet
# names so that lists written for uBO and Brave select the same behavior.
SCRIPTLETS = [
    ("ladybird-pattern.fn", "ladybird-pattern.fn.js", "fn/javascript", [], []),
    ("ladybird-defuse-timer.fn", "ladybird-defuse-timer.fn.js", "fn/javascript", [], ["ladybird-pattern.fn"]),
    ("ladybird-dom-cleanup.fn", "ladybird-dom-cleanup.fn.js", "fn/javascript", [], []),
    ("set-constant.js", "set-constant.js", "application/javascript", ["set.js", "set-constant", "set"], []),
    ("abort-on-property-read.js", "abort-on-property-read.js", "application/javascript", ["aopr.js", "aopr"], []),
    ("abort-on-property-write.js", "abort-on-property-write.js", "application/javascript", ["aopw.js", "aopw"], []),
    (
        "abort-current-script.js",
        "abort-current-script.js",
        "application/javascript",
        ["acs.js", "acs", "abort-current-inline-script.js", "acis.js", "acis"],
        ["ladybird-pattern.fn"],
    ),
    ("json-prune.js", "json-prune.js", "application/javascript", ["json-prune"], []),
    (
        "no-setTimeout-if.js",
        "no-setTimeout-if.js",
        "application/javascript",
        ["nostif.js", "nostif", "prevent-setTimeout.js", "setTimeout-defuser.js"],
        ["ladybird-defuse-timer.fn", "ladybird-pattern.fn"],
    ),
    (
        "no-setInterval-if.js",
        "no-setInterval-if.js",
        "application/javascript",
        ["nosiif.js", "nosiif", "prevent-setInterval.js", "setInterval-defuser.js"],
        ["ladybird-defuse-timer.fn", "ladybird-pattern.fn"],
    ),
    ("no-fetch-if.js", "no-fetch-if.js", "application/javascript", ["prevent-fetch.js", "no-fetch-if"], ["ladybird-pattern.fn"]),
    ("prevent-xhr.js", "prevent-xhr.js", "application/javascript", ["no-xhr-if.js", "no-xhr-if"], []),
    ("remove-attr.js", "remove-attr.js", "application/javascript", ["ra.js", "ra"], ["ladybird-dom-cleanup.fn"]),
    ("remove-class.js", "remove-class.js", "application/javascript", ["rc.js", "rc"], ["ladybird-dom-cleanup.fn"]),
    (
        "prevent-addEventListener.js",
        "prevent-addEventListener.js",
        "application/javascript",
        ["addEventListener-defuser.js", "aeld.js", "aeld"],
        ["ladybird-pattern.fn"],
    ),
    (
        "prevent-window-open.js",
        "prevent-window-open.js",
        "application/javascript",
        ["nowoif.js", "nowoif", "no-window-open-if.js", "window.open-defuser.js"],
        ["ladybird-pattern.fn"],
    ),
]


def function_source(path):
    lines = path.read_text().splitlines()
    while lines and (lines[0].startswith("//") or lines[0].strip() == ""):
        lines.pop(0)
    source = "\n".join(lines).strip() + "\n"
    if not re.match(r"^function\s+[A-Za-z_$][\w$]*\s*\(", source):
        raise SystemExit(f"{path.name}: a scriptlet must be a single function declaration")
    return source


def main():
    directory = Path(__file__).resolve().parent
    output = directory.parents[3] / "Base/res/ladybird/content-blocking/scriptlet-resources.json"
    if len(sys.argv) > 1:
        output = Path(sys.argv[1])
    resources = []
    for name, file, kind, aliases, dependencies in SCRIPTLETS:
        source = function_source(directory / file)
        resources.append(
            {
                "name": name,
                "aliases": aliases,
                "kind": {"mime": kind},
                "content": base64.b64encode(source.encode()).decode(),
                "dependencies": dependencies,
            }
        )
    output.write_text(json.dumps({"version": 1, "resources": resources}, indent=1) + "\n")


if __name__ == "__main__":
    main()
