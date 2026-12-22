#!/usr/bin/env python3
# SPDX-License-Identifier: BSD-2-Clause
"""Check Gribble's English-keyed catalogs without requiring a browser build."""

from collections import Counter
import json
from pathlib import Path
import re
import sys

ROOT = Path(__file__).resolve().parents[1] / "Base/res/ladybird"
SLOTS = re.compile(r"%[1-9]\d*(?:\$[ds])?|%[sd]|\{\}|\{\{.*?\}\}")


def unique_pairs(items):
    messages = {}
    for key, text in items:
        if key in messages:
            raise ValueError(f"Duplicate UI key {key!r}")
        if not key.strip() or not isinstance(text, str) or not text.strip():
            raise ValueError(f"Empty UI string for {key!r}")
        if Counter(SLOTS.findall(key)) != Counter(SLOTS.findall(text)):
            raise ValueError(f"Placeholders changed in {key!r} → {text!r}")
        messages[key] = text
    return messages


def main():
    catalogs = {}
    for language in ("zh-CN", "hi"):
        path = ROOT / "locales" / f"{language}.json"
        messages = json.loads(path.read_text(encoding="utf-8"), object_pairs_hook=unique_pairs)
        if not isinstance(messages, dict) or not messages:
            raise ValueError(f"Invalid catalog {path}")
        catalogs[language] = messages
    keys = set().union(*catalogs.values())
    for language, messages in catalogs.items():
        missing = keys.difference(messages)
        if missing:
            raise ValueError(f"{language} missing {sorted(missing)!r}")
    print(f"{len(keys)} matching English keys, placeholders intact")


if __name__ == "__main__":
    try:
        main()
    except ValueError as error:
        sys.exit(str(error))
