/*
 * Copyright (c) 2026-present, the Ladybird developers.
 * SPDX-License-Identifier: BSD-2-Clause
 */

// The browser loads this entry point with the background modules in an isolated world.
// The asset callback reads only bundled emoji artwork and is scoped to this controller.
function createWebsiteBackground(loadEmojiAsset, emojiPackCount) {
    let host = null;
    let surface = null;
    let effect = null;
    let configureTimer = 0;
    let lowMotion = false;
    const nativeMotion = window.matchMedia("(prefers-reduced-motion: reduce)");
    const reducedMotion = {
        get matches() { return lowMotion || nativeMotion.matches; },
        addEventListener: (...args) => nativeMotion.addEventListener(...args),
        removeEventListener: (...args) => nativeMotion.removeEventListener(...args),
    };

    async function loadEmojiImage(file) {
        const asset = await loadEmojiAsset(file);
        if (!asset)
            throw new Error("Bundled emoji artwork is unavailable");
        return file.endsWith(".webp") ? createImageBitmap(new Blob([asset], { type: "image/webp" })) : asset;
    }

    function clear() {
        if (configureTimer) window.clearTimeout(configureTimer);
        configureTimer = 0;
        effect?.dispose();
        effect = null;
        host?.remove();
        host = null;
        surface = null;
    }

    return (action, serializedPreferences, reduceMotion) => {
        if (action === "clear") {
            clear();
            return false;
        }
        if (action === "focus") {
            effect?.syncActivity();
            return true;
        }

        const preferences = JSON.parse(serializedPreferences);
        if (!preferences.enabled || preferences.pattern === "none" || !OPEN_CLANK_EFFECT_PATTERNS.includes(preferences.pattern)) {
            clear();
            return false;
        }

        lowMotion = reduceMotion === true;
        if (!host?.isConnected) {
            clear();
            host = document.createElement("div");
            host.setAttribute("aria-hidden", "true");
            for (const [property, value] of Object.entries({
                position: "fixed", inset: "0", display: "block", "z-index": "-1",
                "pointer-events": "none", overflow: "hidden",
            }))
                host.style.setProperty(property, value, "important");

            const shadow = host.attachShadow({ mode: "closed" });
            surface = document.createElement("div");
            Object.assign(surface.style, { position: "absolute", inset: "0", pointerEvents: "none" });
            shadow.append(surface);
            document.documentElement.append(host);
        }
        host.style.setProperty("background-color", preferences.baseColor, "important");
        if (configureTimer) window.clearTimeout(configureTimer);
        // Native appearance can change during style computation. Defer canvas sizing
        // until the current style update has finished.
        configureTimer = window.setTimeout(() => {
            configureTimer = 0;
            if (!host?.isConnected) return;
            if (effect) {
                effect.updatePreferences(preferences);
                effect.syncActivity();
            } else {
                effect = createDashboardEffect({
                    host: surface, preferences, loadEmojiImage, emojiPackCount, useWidgetObstacles: false,
                    matchMedia: query => query === "(prefers-reduced-motion: reduce)" ? reducedMotion : window.matchMedia(query),
                });
            }
        }, 0);
        return true;
    };
}
