// ==UserScript==
// @name YouTube Windowed Fullscreen
// @namespace ladybird
// @version 1.3.0
// @description Expand the current YouTube player to the browser content viewport without leaving the watch page.
// @match https://www.youtube.com/*
// @match https://youtube.com/*
// @run-at document-idle
// @noframes
// @grant none
// ==/UserScript==

(() => {
    "use strict";

    const BUTTON_ATTRIBUTE = "data-ladybird-windowed-fullscreen";
    const VIDEO_ID_PATTERN = /^[A-Za-z0-9_-]{11}$/;
    const OBSERVED_STYLE_PROPERTIES = [
        "position", "top", "right", "bottom", "left", "width", "height",
        "min-width", "min-height", "max-width", "max-height", "object-fit",
        "z-index", "margin", "margin-top", "transform"
    ];

    let active = null;
    let controlsObserver = null;
    let playerObserver = null;
    let appObserver = null;
    let resizeFrame = 0;
    let scanFrame = 0;
    let disposed = false;

    const isYouTubeHost = () => location.hostname === "youtube.com" || location.hostname === "www.youtube.com";
    const isWatchRoute = () => {
        if (!isYouTubeHost() || location.pathname !== "/watch")
            return false;
        return VIDEO_ID_PATTERN.test(new URLSearchParams(location.search).get("v") || "");
    };

    const getPlayerParts = () => {
        const flexy = document.querySelector("ytd-watch-flexy");
        const fullBleed = document.querySelector("#full-bleed-container");
        const moviePlayer = document.querySelector("#movie_player");
        const masthead = document.querySelector("#masthead-container");
        const pageManager = document.querySelector("ytd-page-manager");
        const video = moviePlayer?.querySelector("video");
        const sizeButton = moviePlayer?.querySelector(".ytp-size-button");
        if (!flexy || !fullBleed || !moviePlayer || !masthead || !pageManager || !video || !sizeButton)
            return null;
        return { flexy, fullBleed, moviePlayer, masthead, pageManager, video, sizeButton };
    };

    const isTheater = flexy => flexy.hasAttribute("theater");

    const captureProperties = (element, properties = OBSERVED_STYLE_PROPERTIES) => {
        const values = new Map();
        for (const property of properties) {
            values.set(property, {
                value: element.style.getPropertyValue(property),
                priority: element.style.getPropertyPriority(property),
            });
        }
        return values;
    };

    const restoreProperties = (element, values) => {
        for (const [property, saved] of values) {
            if (saved.value)
                element.style.setProperty(property, saved.value, saved.priority);
            else
                element.style.removeProperty(property);
        }
    };

    const setImportant = (element, property, value) => element.style.setProperty(property, value, "important");

    const visibleNativeMenu = () => [...document.querySelectorAll(".ytp-popup, .ytp-settings-menu, .ytp-panel")]
        .some(element => {
            const style = getComputedStyle(element);
            return style.display !== "none" && style.visibility !== "hidden" && element.getBoundingClientRect().width > 0;
        });

    const isEditableTarget = target => target instanceof Element && !!target.closest(
        "input, textarea, select, [contenteditable=''], [contenteditable='true'], [role='textbox']"
    );

    const waitForTheaterState = (parts, desired) => new Promise((resolve, reject) => {
        if (isTheater(parts.flexy) === desired) {
            resolve();
            return;
        }
        let timer = 0;
        const observer = new MutationObserver(() => {
            if (isTheater(parts.flexy) !== desired)
                return;
            observer.disconnect();
            clearTimeout(timer);
            resolve();
        });
        observer.observe(parts.flexy, { attributes: true, attributeFilter: ["theater"] });
        timer = setTimeout(() => {
            observer.disconnect();
            reject(new Error("YouTube theater mode did not finish changing"));
        }, 2000);
    });

    const waitForPlayerInFullBleed = parts => new Promise((resolve, reject) => {
        if (parts.fullBleed.contains(parts.moviePlayer)) {
            resolve();
            return;
        }
        let timer = 0;
        const observer = new MutationObserver(() => {
            if (!parts.fullBleed.contains(parts.moviePlayer))
                return;
            observer.disconnect();
            clearTimeout(timer);
            resolve();
        });
        observer.observe(parts.flexy, { childList: true, subtree: true });
        timer = setTimeout(() => {
            observer.disconnect();
            reject(new Error("YouTube did not move the current player into full-bleed layout"));
        }, 2000);
    });

    const collectFullBleedSizingChain = parts => {
        const chain = [parts.fullBleed];
        let current = parts.moviePlayer;
        while (current && current !== parts.fullBleed) {
            chain.push(current);
            current = current.parentElement;
        }
        if (current !== parts.fullBleed)
            throw new Error("The current player is not a descendant of YouTube's full-bleed host");
        const videoContainer = parts.moviePlayer.querySelector(".html5-video-container");
        if (videoContainer)
            chain.push(videoContainer);
        return [...new Set(chain)];
    };

    const makeWindowIcon = () => {
        const namespace = "http://www.w3.org/2000/svg";
        const svg = document.createElementNS(namespace, "svg");
        svg.setAttribute("viewBox", "0 0 24 24");
        svg.setAttribute("aria-hidden", "true");
        svg.setAttribute("focusable", "false");
        const path = document.createElementNS(namespace, "path");
        path.setAttribute("d", "M5 3.75h14A2.25 2.25 0 0 1 21.25 6v12A2.25 2.25 0 0 1 19 20.25H5A2.25 2.25 0 0 1 2.75 18V6A2.25 2.25 0 0 1 5 3.75ZM4.25 8h15.5V6A.75.75 0 0 0 19 5.25H5a.75.75 0 0 0-.75.75v2Zm15.5 1.5H4.25V18c0 .414.336.75.75.75h14a.75.75 0 0 0 .75-.75V9.5ZM7 13h1.5v-1.5H10v-1.5H7V13Zm10 0h-1.5v-1.5H14v-1.5h3V13ZM7 15h1.5v1.5H10V18H7v-3Zm10 0h-1.5v1.5H14V18h3v-3Z");
        path.setAttribute("fill", "currentColor");
        svg.append(path);
        return svg;
    };

    const updateButtonState = button => {
        const pressed = !!active;
        button.setAttribute("aria-pressed", String(pressed));
        button.setAttribute("aria-label", pressed ? "Exit windowed fullscreen" : "Windowed fullscreen");
        button.title = pressed ? "Exit windowed fullscreen" : "Windowed fullscreen";
    };

    const currentButton = () => document.querySelector(`[${BUTTON_ATTRIBUTE}]`);

    const disconnectPlayerControls = () => {
        controlsObserver?.disconnect();
        controlsObserver = null;
    };

    const observePlayerControls = (parts, controls, button) => {
        disconnectPlayerControls();
        const { moviePlayer, flexy, fullBleed, masthead, pageManager, sizeButton, video } = parts;
        controlsObserver = new MutationObserver(() => {
            if (!moviePlayer.isConnected || !flexy.isConnected || !fullBleed.isConnected
                || !masthead.isConnected || !pageManager.isConnected
                || !moviePlayer.contains(video) || !moviePlayer.contains(sizeButton)
                || !moviePlayer.contains(controls) || !controls.contains(button))
                scheduleScan();
        });
        controlsObserver.observe(moviePlayer, { childList: true, subtree: true });

        // A detached player does not report its own removal. Watch direct changes
        // along the owning branches without observing unrelated subtrees.
        const observedParents = new Set([moviePlayer]);
        for (const node of [moviePlayer, flexy, fullBleed, masthead, pageManager]) {
            for (let parent = node.parentNode; parent && !observedParents.has(parent); parent = parent.parentNode) {
                observedParents.add(parent);
                controlsObserver.observe(parent, { childList: true });
            }
        }
    };

    const mountButton = controls => {
        const existing = controls.querySelector(`[${BUTTON_ATTRIBUTE}]`);
        if (existing) {
            updateButtonState(existing);
            return existing;
        }
        document.querySelectorAll(`[${BUTTON_ATTRIBUTE}]`).forEach(button => button.remove());
        const button = document.createElement("button");
        button.type = "button";
        button.className = "ytp-button";
        button.setAttribute(BUTTON_ATTRIBUTE, "");
        button.setAttribute("aria-pressed", "false");
        button.append(makeWindowIcon());
        button.addEventListener("click", () => {
            if (active) {
                if (!active.leaving)
                    void leaveWindowedMode("button");
                return;
            }
            void enterWindowedMode();
        });
        updateButtonState(button);
        const fullscreenButton = controls.querySelector(".ytp-fullscreen-button");
        const insertionParent = fullscreenButton?.parentElement;
        if (insertionParent && controls.contains(insertionParent))
            insertionParent.insertBefore(button, fullscreenButton);
        else
            controls.append(button);
        return button;
    };

    const setViewportLayout = (state, alignAtOrigin = false) => {
        const { masthead, pageManager } = state.parts;
        const viewportHeight = Math.max(1, window.innerHeight);
        const width = Math.max(1, document.documentElement.clientWidth);

        // Put the masthead above the content origin and remove YouTube's normal top
        // offset so the full-bleed player begins at document and viewport origin.
        setImportant(masthead, "position", "absolute");
        setImportant(masthead, "top", `${-state.mastheadHeight}px`);
        setImportant(masthead, "left", "0px");
        setImportant(masthead, "right", "0px");
        setImportant(masthead, "width", "100%");
        setImportant(masthead, "z-index", "1000");
        setImportant(pageManager, "margin-top", "0px");

        for (const element of state.sizedElements) {
            setImportant(element, "width", `${width}px`);
            setImportant(element, "height", `${viewportHeight}px`);
            setImportant(element, "min-width", `${width}px`);
            setImportant(element, "min-height", `${viewportHeight}px`);
            setImportant(element, "max-width", "none");
            setImportant(element, "max-height", "none");
        }
        setImportant(state.parts.video, "width", "100%");
        setImportant(state.parts.video, "height", "100%");
        setImportant(state.parts.video, "position", "relative");
        setImportant(state.parts.video, "left", "0px");
        setImportant(state.parts.video, "top", "0px");
        setImportant(state.parts.video, "margin", "0px");
        setImportant(state.parts.video, "transform", "none");
        setImportant(state.parts.video, "max-width", "none");
        setImportant(state.parts.video, "max-height", "none");
        setImportant(state.parts.video, "object-fit", "contain");
        state.parts.moviePlayer.style.setProperty("background", "#000", "important");
        updateMastheadVisibility(state);
        if (alignAtOrigin)
            window.scrollTo({ left: 0, top: 0, behavior: "instant" });
    };

    // The masthead rides above the video while the pointer is over the player, wearing the same
    // translucent treatment the player controls use so it reads over the picture instead of
    // covering it. Leaving the player slides it back out.
    const MASTHEAD_BACKGROUND = "rgba(0, 0, 0, 0.55)";
    const MASTHEAD_BLUR = "blur(12px)";
    const MASTHEAD_BACKGROUNDS = ["background-color", "background-image"];
    const MASTHEAD_STYLE_PROPERTIES = [...OBSERVED_STYLE_PROPERTIES, ...MASTHEAD_BACKGROUNDS, "backdrop-filter", "transition"];

    const setMastheadVisible = (state, visible) => {
        const { masthead } = state.parts;
        if (!masthead.isConnected)
            return;
        setImportant(masthead, "top", visible ? "0px" : `${-state.mastheadHeight}px`);
        setImportant(masthead, "background-color", MASTHEAD_BACKGROUND);
        setImportant(masthead, "background-image", "none");
        setImportant(masthead, "backdrop-filter", MASTHEAD_BLUR);
        setImportant(masthead, "transition", "top 160ms ease");
    };

    const updateMastheadVisibility = state => {
        // YouTube applies this class when it hides the cursor and player controls.
        setMastheadVisible(state, state.mastheadHovered && !state.parts.moviePlayer.classList.contains("ytp-autohide"));
    };

    const attachMastheadHover = state => {
        // The nested YouTube masthead and its backing can each paint an opaque layer.
        const masthead = state.parts.masthead.querySelector("ytd-masthead") || document.querySelector("ytd-masthead#masthead");
        if (masthead) {
            for (const element of [masthead, masthead.querySelector("#background")]) {
                if (!element)
                    continue;
                state.mastheadBackgrounds.set(element, captureProperties(element, MASTHEAD_BACKGROUNDS));
                setImportant(element, "background-color", "transparent");
                setImportant(element, "background-image", "none");
            }
        }
        const updateHover = event => {
            const target = event?.type === "mouseleave" ? event.relatedTarget : event?.target;
            state.mastheadHovered = [state.parts.moviePlayer, state.parts.masthead].some(element =>
                target instanceof Node ? element.contains(target) : !event && element.matches(":hover"));
            updateMastheadVisibility(state);
        };
        // Hovering the controls keeps the bar up; hovering the bar itself keeps it up too.
        for (const element of [state.parts.moviePlayer, state.parts.masthead]) {
            if (!element.isConnected)
                continue;
            element.addEventListener("mouseenter", updateHover);
            element.addEventListener("mouseleave", updateHover);
        }
        state.updateMastheadHover = updateHover;
        state.mastheadObserver = new MutationObserver(() => updateMastheadVisibility(state));
        state.mastheadObserver.observe(state.parts.moviePlayer, { attributes: true, attributeFilter: ["class"] });
        updateHover();
    };

    const detachMastheadHover = state => {
        state.mastheadObserver?.disconnect();
        if (state.updateMastheadHover) {
            for (const element of [state.parts.moviePlayer, state.parts.masthead]) {
                element.removeEventListener("mouseenter", state.updateMastheadHover);
                element.removeEventListener("mouseleave", state.updateMastheadHover);
            }
        }
        for (const [element, styles] of state.mastheadBackgrounds)
            restoreProperties(element, styles);
    };

    const scheduleResize = () => {
        if (!active || active.entering || active.leaving || resizeFrame)
            return;
        resizeFrame = requestAnimationFrame(() => {
            resizeFrame = 0;
            if (active && !active.leaving)
                setViewportLayout(active);
        });
    };

    const enterWindowedMode = async () => {
        if (active || !isWatchRoute() || document.fullscreenElement)
            return;
        const parts = getPlayerParts();
        if (!parts)
            return;
        const controls = parts.moviePlayer.querySelector(".ytp-right-controls");
        if (!controls)
            return;
        const state = {
            parts,
            sizedElements: [],
            savedStyles: new Map(),
            mastheadStyles: captureProperties(parts.masthead, MASTHEAD_STYLE_PROPERTIES),
            mastheadBackgrounds: new Map(),
            movieBackground: {
                value: parts.moviePlayer.style.getPropertyValue("background"),
                priority: parts.moviePlayer.style.getPropertyPriority("background"),
            },
            originalTheater: isTheater(parts.flexy),
            originalTheaterAttribute: parts.flexy.getAttribute("theater"),
            routeURL: location.href,
            mastheadHeight: parts.masthead.getBoundingClientRect().height,
            pageManagerStyles: captureProperties(parts.pageManager),
            mastheadHovered: false,
            updateMastheadHover: null,
            entering: true,
            leaving: false,
            scrollX: window.scrollX,
            scrollY: window.scrollY,
            video: parts.video,
            videoSource: parts.video.currentSrc,
        };
        active = state;
        const button = currentButton();
        if (button)
            updateButtonState(button);
        try {
            if (!state.originalTheater) {
                parts.sizeButton.click();
                await waitForTheaterState(parts, true);
            }
            await waitForPlayerInFullBleed(parts);
            if (!active || active !== state || state.leaving || !parts.video.isConnected || !parts.flexy.isConnected || !isWatchRoute())
                throw new Error("The YouTube watch page changed while entering windowed mode");
            if (state.pendingExit)
                throw new Error("Windowed mode was canceled while YouTube changed its player layout");
            if (!parts.fullBleed.contains(parts.moviePlayer) || getPlayerParts()?.moviePlayer !== parts.moviePlayer)
                throw new Error("YouTube did not keep the current player in its full-bleed layout");
            state.sizedElements = collectFullBleedSizingChain(parts);
            state.savedStyles = new Map(state.sizedElements.map(element => [element, captureProperties(element)]));
            state.savedStyles.set(parts.video, captureProperties(parts.video));
            setViewportLayout(state, true);
            attachMastheadHover(state);
            playerObserver?.disconnect();
            playerObserver = new MutationObserver(() => {
                if (active === state && (!state.parts.moviePlayer.isConnected || !state.video.isConnected
                    || !isTheater(state.parts.flexy) || !state.parts.fullBleed.contains(state.parts.moviePlayer))) {
                    leaveWindowedMode("player-replaced");
                    scheduleScan();
                }
            });
            playerObserver.observe(state.parts.flexy, { childList: true, subtree: true, attributes: true, attributeFilter: ["theater"] });
            state.entering = false;
        } catch {
            state.entering = false;
            if (state.pendingExit)
                await leaveWindowedMode(state.pendingExit.reason, state.pendingExit.restoreScroll);
            else
                await leaveWindowedMode("entry-failed", false);
        }
    };

    const leaveWindowedMode = async (reason, restoreScroll = true) => {
        const state = active;
        if (!state || state.leaving)
            return;
        if (state.entering) {
            state.pendingExit ||= { reason, restoreScroll };
            return;
        }
        state.leaving = true;
        if (reason === "player-replaced" || reason === "route-exit" || reason === "navigation-start" || reason === "page-hide") {
            disconnectPlayerControls();
        }
        playerObserver?.disconnect();
        playerObserver = null;
        if (resizeFrame) {
            cancelAnimationFrame(resizeFrame);
            resizeFrame = 0;
        }
        detachMastheadHover(state);
        restoreProperties(state.parts.moviePlayer, new Map([["background", state.movieBackground]]));
        for (const [element, values] of state.savedStyles) {
            if (element.isConnected)
                restoreProperties(element, values);
        }
        if (state.parts.masthead.isConnected)
            restoreProperties(state.parts.masthead, state.mastheadStyles);
        if (state.parts.pageManager.isConnected)
            restoreProperties(state.parts.pageManager, state.pageManagerStyles);
        if (state.parts.flexy.isConnected && isTheater(state.parts.flexy) !== state.originalTheater) {
            const sizeButton = state.parts.moviePlayer.querySelector(".ytp-size-button") || state.parts.sizeButton;
            if (sizeButton.isConnected)
                sizeButton.click();
            try {
                await waitForTheaterState(state.parts, state.originalTheater);
            } catch {
                // Keep the exact saved inline layout even if YouTube's native control stopped responding.
            }
        }
        if (state.parts.flexy.isConnected) {
            if (state.originalTheaterAttribute === null)
                state.parts.flexy.removeAttribute("theater");
            else
                state.parts.flexy.setAttribute("theater", state.originalTheaterAttribute);
        }
        if (active === state)
            active = null;
        document.querySelectorAll(`[${BUTTON_ATTRIBUTE}]`).forEach(updateButtonState);
        if (restoreScroll && state.parts.pageManager.isConnected && location.href === state.routeURL)
            window.scrollTo({ left: state.scrollX, top: state.scrollY, behavior: "instant" });
        if (reason === "player-replaced" || reason === "route-exit"
            || (reason === "navigation-start" && location.href !== state.routeURL))
            scheduleScan();
    };

    const scheduleScan = () => {
        if (scanFrame || disposed)
            return;
        scanFrame = requestAnimationFrame(() => {
            scanFrame = 0;
            if (active?.leaving)
                return;
            if (!isWatchRoute()) {
                if (active)
                    void leaveWindowedMode("route-exit", false);
                document.querySelectorAll(`[${BUTTON_ATTRIBUTE}]`).forEach(button => button.remove());
                disconnectPlayerControls();
                appObserver?.disconnect();
                appObserver = null;
                return;
            }
            const parts = getPlayerParts();
            if (active && (active.video !== parts?.video || active.videoSource !== parts?.video?.currentSrc))
                void leaveWindowedMode("player-replaced");
            const controls = parts?.moviePlayer.querySelector(".ytp-right-controls");
            if (controls) {
                const button = mountButton(controls);
                observePlayerControls(parts, controls, button);
                appObserver?.disconnect();
                appObserver = null;
            } else if (!appObserver) {
                disconnectPlayerControls();
                appObserver = new MutationObserver(scheduleScan);
                appObserver.observe(document.querySelector("ytd-app") || document.documentElement, { childList: true, subtree: true });
            }
        });
    };

    const onEscape = event => {
        if (event.key !== "Escape" || !active || event.defaultPrevented || event.isComposing || isEditableTarget(event.target))
            return;
        if (active.leaving || document.fullscreenElement || visibleNativeMenu())
            return;
        event.preventDefault();
        void leaveWindowedMode("escape");
    };

    const onNavigationStart = () => {
        if (active)
            void leaveWindowedMode("navigation-start", false);
        document.querySelectorAll(`[${BUTTON_ATTRIBUTE}]`).forEach(button => button.remove());
        disconnectPlayerControls();
        appObserver?.disconnect();
        appObserver = null;
    };

    const onPageHide = () => {
        disposed = true;
        if (active)
            void leaveWindowedMode("page-hide", false);
        disconnectPlayerControls();
        playerObserver?.disconnect();
        appObserver?.disconnect();
        appObserver = null;
        if (resizeFrame)
            cancelAnimationFrame(resizeFrame);
        if (scanFrame)
            cancelAnimationFrame(scanFrame);
    };

    document.addEventListener("keydown", onEscape, true);
    window.addEventListener("resize", scheduleResize, { passive: true });
    window.addEventListener("pagehide", onPageHide, { once: true });
    window.addEventListener("popstate", scheduleScan);
    window.addEventListener("hashchange", scheduleScan);
    for (const eventName of ["yt-navigate-start", "yt-navigate-finish", "yt-page-data-updated"]) {
        document.addEventListener(eventName, eventName === "yt-navigate-start" ? onNavigationStart : scheduleScan);
    }

    scheduleScan();
})();
