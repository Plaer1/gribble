import { normalizeBackgroundControls } from "./background-controls.js";

/*
 * Copyright (c) 2026-present, the Ladybird developers.
 * SPDX-License-Identifier: BSD-2-Clause
 */

const OWNED_ATTRIBUTE = "data-ladybird-browser-owned";
const CONFIG_ATTRIBUTE = "data-ladybird-browser-background";
const FALLBACK_ATTRIBUTE = "data-ladybird-newtab-background-fallback";
const THEME_ATTRIBUTE = "data-ladybird-browser-theme";
const LOW_MOTION_ATTRIBUTE = "data-ladybird-low-motion";
const WINDOW_BACKDROP_ATTRIBUTE = "data-ladybird-window-emoji-backdrop";

function defaultOpenClankPageColor() {
    return window.matchMedia("(prefers-color-scheme: dark)").matches ? "#191a1e" : "#f3eedb";
}
const ACTIVE_ATTRIBUTE = "data-ladybird-background-active";
const MAX_CONFIG_LENGTH = 16384;
const SUPPORTED_PATTERNS = Object.freeze([
    "none", "dots", "clanker-routefield", "clanker-kene-weave", "clanker-signal-weave",
    "clanker-lcars", "clanker-gem-drift", "clanker-emoji-drift", "clanker-matrix-rain",
    "clanker-emoji-rain", "clanker-starfield", "clanker-blueprint", "synapse", "rain", "constellations",
    "perlin-flow", "petals", "sparkles", "embers",
]);
const DEFAULT_PREFERENCES = Object.freeze({ enabled: false, pattern: "clanker-signal-weave", color: "", intensity: 0.2, size: 1.8 });
const root = document.documentElement;

let generation = 0;
let host = null;
let renderer = null;
let rendererHost = null;
let rendererLowMotion = false;
let disposed = !root.hasAttribute(OWNED_ATTRIBUTE);
let rootObserver = null;

function normalizedHex(value) {
    return typeof value === "string" && /^#[0-9a-f]{6}$/i.test(value) ? value.toLowerCase() : "";
}

function parseConfiguration(raw) {
    if (typeof raw !== "string" || raw.length === 0 || raw.length > MAX_CONFIG_LENGTH)
        return null;
    try {
        const parsed = JSON.parse(raw);
        if (!parsed || typeof parsed !== "object" || Array.isArray(parsed)) return null;
        return {
            baseColor: normalizedHex(parsed.baseColor),
            enabled: parsed.enabled === true,
            pattern: SUPPORTED_PATTERNS.includes(parsed.pattern) ? parsed.pattern : "none",
            color: normalizedHex(parsed.color),
            intensity: Number.isFinite(parsed.intensity) ? Math.max(0, Math.min(1, parsed.intensity)) : DEFAULT_PREFERENCES.intensity,
            size: Number.isFinite(parsed.size) ? Math.max(0.25, Math.min(3, parsed.size)) : DEFAULT_PREFERENCES.size,
            controls: normalizeBackgroundControls(parsed.controls),
        };
    } catch {
        return null;
    }
}

function currentConfiguration() {
    const canonical = root.getAttribute(CONFIG_ATTRIBUTE);
    let configuration;
    if (canonical !== null) {
        // A present canonical value, including an explicit disabled value, always wins over the New Tab-only fallback.
        configuration = parseConfiguration(canonical) ?? { ...DEFAULT_PREFERENCES, baseColor: "" };
    } else {
        configuration = parseConfiguration(root.getAttribute(FALLBACK_ATTRIBUTE)) ?? { ...DEFAULT_PREFERENCES, baseColor: "" };
    }
    return { ...configuration, lowMotion: root.getAttribute(LOW_MOTION_ATTRIBUTE) === "true" };
}

function ensureHost() {
    if (host?.isConnected) return host;
    if (host) {
        // Reattach the existing host instead of building a new one: its canvas holds the effect scene.
        root.append(host);
        return host;
    }
    host = document.createElement("div");
    host.id = "ladybird-browser-background-host";
    host.setAttribute("aria-hidden", "true");
    host.style.position = "fixed";
    host.style.inset = "0";
    host.style.zIndex = "-1";
    host.style.overflow = "hidden";
    host.style.pointerEvents = "none";
    root.append(host);
    return host;
}

function disposeRenderer() {
    renderer?.dispose();
    renderer = null;
    rendererHost = null;
    rendererLowMotion = false;
}

function clearHost() {
    disposeRenderer();
    host?.remove();
    host = null;
    root.style.removeProperty("--dashboard-base-color");
    root.removeAttribute(ACTIVE_ATTRIBUTE);
}

async function reconcile() {
    if (disposed) return;
    const currentGeneration = ++generation;
    // The native scene is shared by all eligible tiles in this window. Cancel an
    // in-flight import and release its previous local effect before doing any setup.
    if (root.hasAttribute(WINDOW_BACKDROP_ATTRIBUTE)) {
        clearHost();
        return;
    }
    const configuration = currentConfiguration();
    const hasPattern = configuration.enabled && configuration.pattern !== "none";
    const isActive = Boolean(configuration.baseColor) || hasPattern;

    if (configuration.baseColor)
        root.style.setProperty("--dashboard-base-color", configuration.baseColor);
    else
        root.style.setProperty("--dashboard-base-color", `var(--page, ${defaultOpenClankPageColor()})`);

    if (!isActive) {
        clearHost();
        return;
    }

    root.setAttribute(ACTIVE_ATTRIBUTE, "");
    const currentHost = ensureHost();
    if (!hasPattern) {
        disposeRenderer();
        return;
    }

    if (renderer && rendererHost === currentHost && rendererLowMotion === configuration.lowMotion) {
        renderer.updatePreferences(configuration);
        return;
    }

    disposeRenderer();
    let effectModule;
    try {
        effectModule = await import("./newtab/effects.js");
    } catch {
        if (currentGeneration === generation) disposeRenderer();
        return;
    }
    if (disposed || currentGeneration !== generation || host !== currentHost || !host.isConnected)
        return;
    rendererHost = currentHost;
    rendererLowMotion = configuration.lowMotion;
    renderer = effectModule.createDashboardEffect({
        host: currentHost,
        preferences: configuration,
        windowObject: window,
        documentObject: document,
        matchMedia: query => {
            const nativeQuery = window.matchMedia(query);
            if (query !== "(prefers-reduced-motion: reduce)") return nativeQuery;
            return {
                get matches() { return configuration.lowMotion || nativeQuery.matches; },
                addEventListener: (...args) => nativeQuery.addEventListener(...args),
                removeEventListener: (...args) => nativeQuery.removeEventListener(...args),
            };
        },
    });
}

function stopForUnownedDocument() {
    if (disposed) return;
    disposed = true;
    ++generation;
    rootObserver?.disconnect();
    colorSchemeQuery.removeEventListener?.("change", colorSchemeChanged);
    window.removeEventListener("pagehide", pageHidden);
    window.removeEventListener("pageshow", pageShown);
    clearHost();
}

const colorSchemeQuery = window.matchMedia("(prefers-color-scheme: light)");
const colorSchemeChanged = () => {
    // Rebuild the renderer's cached palette without creating a second controller.
    if (renderer) renderer.updatePreferences(currentConfiguration());
};
const pageHidden = event => {
    // A pagehide that keeps the document alive must leave the host and its effect scene resident:
    // tearing them down here is what made a non-emoji background rebuild cold when the tab came back.
    if (event.persisted)
        return;
    ++generation;
    disposeRenderer();
    host?.remove();
    host = null;
    disposed = true;
    rootObserver?.disconnect();
    colorSchemeQuery.removeEventListener?.("change", colorSchemeChanged);
    window.removeEventListener("pagehide", pageHidden);
    window.removeEventListener("pageshow", pageShown);
    root.style.removeProperty("--dashboard-base-color");
    root.removeAttribute(ACTIVE_ATTRIBUTE);
};
const pageShown = () => {
    if (!root.hasAttribute(OWNED_ATTRIBUTE)) return;
    disposed = false;
    void reconcile();
};

if (!disposed) {
    rootObserver = new MutationObserver(records => {
        if (!root.hasAttribute(OWNED_ATTRIBUTE)) {
            stopForUnownedDocument();
            return;
        }
        const canonicalIsPresent = root.hasAttribute(CONFIG_ATTRIBUTE);
        if (canonicalIsPresent && records.every(record => record.attributeName === FALLBACK_ATTRIBUTE))
            return;
        void reconcile();
    });
    rootObserver.observe(root, { attributes: true, attributeFilter: [OWNED_ATTRIBUTE, CONFIG_ATTRIBUTE, FALLBACK_ATTRIBUTE, THEME_ATTRIBUTE, LOW_MOTION_ATTRIBUTE, WINDOW_BACKDROP_ATTRIBUTE] });
    colorSchemeQuery.addEventListener?.("change", colorSchemeChanged);
    window.addEventListener("pagehide", pageHidden);
    window.addEventListener("pageshow", pageShown);
}
void reconcile();
