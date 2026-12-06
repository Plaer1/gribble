// ==UserScript==
// @name GitHub Repository File List
// @namespace https://ladybird.org/gribble
// @version 1.0.0
// @description Show or hide GitHub's repository file rows from the latest commit header.
// @match https://github.com/*/*
// @run-at document-idle
// @grant none
// @noframes
// ==/UserScript==

(() => {
    const listingSelector = '[data-testid="directory-content"]';
    const hiddenSelector = "data-gribble-file-list-collapsed";
    let listing;
    let pathname;
    let collapsed = false;
    let style;
    let button;

    function sync() {
        if (pathname !== location.pathname) {
            pathname = location.pathname;
            collapsed = false;
        }
        const nextListing = document.querySelector(listingSelector);
        const actions = nextListing && document.querySelector('[data-testid="latest-commit-details"]')?.parentElement;
        if (listing !== nextListing || !actions)
            listing?.removeAttribute(hiddenSelector);
        listing = nextListing;
        if (!actions) {
            button?.remove();
            return;
        }

        if (!style?.isConnected) {
            style = document.createElement("style");
            style.textContent = `[${hiddenSelector}] tr.react-directory-row,
                [${hiddenSelector}] tr[data-testid="view-all-files-row"] { display: none !important; }`;
            document.head.append(style);
        }
        if (!listing.id)
            listing.id = "gribble-repository-file-list";

        if (!button) {
            button = document.createElement("button");
            button.type = "button";
            button.className = "Button Button--iconOnly Button--invisible";
            button.dataset.gribbleRepositoryFileList = "";

            const svg = document.createElementNS("http://www.w3.org/2000/svg", "svg");
            svg.setAttribute("viewBox", "0 0 16 16");
            svg.setAttribute("width", "16");
            svg.setAttribute("height", "16");
            svg.setAttribute("aria-hidden", "true");
            const path = document.createElementNS(svg.namespaceURI, "path");
            path.setAttribute("d", "M6 3.5 10.5 8 6 12.5");
            path.setAttribute("fill", "none");
            path.setAttribute("stroke", "currentColor");
            path.setAttribute("stroke-width", "1.5");
            path.setAttribute("stroke-linecap", "round");
            path.setAttribute("stroke-linejoin", "round");
            svg.append(path);
            button.append(svg);
            button.addEventListener("click", () => {
                collapsed = !collapsed;
                sync();
            });
        }
        if (button.parentElement !== actions)
            actions.append(button);

        listing.toggleAttribute(hiddenSelector, collapsed);
        button.setAttribute("aria-controls", listing.id);
        button.setAttribute("aria-expanded", String(!collapsed));
        const label = collapsed ? "Expand file list" : "Collapse file list";
        button.setAttribute("aria-label", label);
        button.title = label;
        button.firstElementChild.style.transform = collapsed ? "" : "rotate(90deg)";
    }

    let frame;
    const schedule = () => {
        if (frame === undefined) {
            frame = requestAnimationFrame(() => {
                frame = undefined;
                sync();
            });
        }
    };
    new MutationObserver(schedule).observe(document.documentElement, { childList: true, subtree: true });
    document.addEventListener("turbo:load", schedule);
    document.addEventListener("pjax:end", schedule);
    window.addEventListener("popstate", schedule);
    sync();
})();
