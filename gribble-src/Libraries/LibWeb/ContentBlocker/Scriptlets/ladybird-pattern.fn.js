// Copyright (c) 2026-present, the Ladybird developers.
// SPDX-License-Identifier: BSD-2-Clause
//
// Returns a predicate for a uBO-style needle: "/regex/flags" or a plain substring. A leading "!" negates it.
// An empty needle matches everything.
function ladybirdPattern(needle) {
    needle = String(needle === undefined ? "" : needle);
    let negated = false;
    if (needle.startsWith("!")) {
        negated = true;
        needle = needle.slice(1);
    }
    let test;
    const match = /^\/(.+)\/([dgimsuvy]*)$/s.exec(needle);
    if (match !== null) {
        let regex;
        try {
            regex = new RegExp(match[1], match[2].replace(/[gy]/g, ""));
        } catch {
            regex = null;
        }
        test = regex === null ? () => false : value => regex.test(String(value));
    } else if (needle === "") {
        test = () => true;
    } else {
        test = value => String(value).includes(needle);
    }
    return negated ? value => !test(value) : test;
}
