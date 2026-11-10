// Copyright (c) 2026-present, the Ladybird developers.
// SPDX-License-Identifier: BSD-2-Clause
//
// Runs a DOM cleanup now, at DOMContentLoaded and after later mutations (coalesced, at most every 100 ms).
function ladybirdDomCleanup(cleanup) {
    let scheduled = false;
    const run = () => {
        scheduled = false;
        try {
            cleanup();
        } catch {
        }
    };
    const schedule = () => {
        if (scheduled)
            return;
        scheduled = true;
        setTimeout(run, 100);
    };
    run();
    if (document.readyState === "loading")
        document.addEventListener("DOMContentLoaded", run, { once: true });
    new MutationObserver(schedule).observe(document, { childList: true, subtree: true, attributes: true });
}
