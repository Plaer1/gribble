
// Runs in the trusted settings document, in appearance.js's module scope.
// Render a copy of the draft, including uncommitted gain slider positions.
{
    const card = document.createElement("div");
    card.id = "phone-pattern-preview";
    card.className = "card-group new-tab-background-control";
    card.dataset.filterText = "live pattern preview background gallery";
    const host = document.createElement("div");
    host.className = "phone-pattern-art";
    host.setAttribute("aria-hidden", "true");
    const bar = document.createElement("div");
    const caption = document.createElement("div");
    caption.setAttribute("role", "status");
    const name = document.createElement("strong");
    const detail = document.createElement("div");
    detail.className = "description";
    caption.append(name, detail);
    const picker = newTabBackgroundPattern;
    let trial = null;
    const actions = document.createElement("div");
    actions.className = "phone-pattern-actions";
    const keep = document.createElement("button");
    const choose = document.createElement("button");
    keep.type = choose.type = "button";
    keep.className = "secondary-button";
    keep.textContent = uiText("Dismiss");
    choose.className = "primary-button";
    choose.textContent = uiText("Use pattern");
    actions.append(keep, choose);
    actions.hidden = true;
    function centerCard() {
        requestAnimationFrame(() => requestAnimationFrame(() => {
            if (card.getBoundingClientRect().height)
                card.scrollIntoView({ block: "center", behavior: "instant" });
        }));
    }
    function preview(option) {
        trial = option;
        actions.hidden = !trial;
        if (card.classList.contains("expanded")) centerCard();
        schedule();
    }
    card.addEventListener("previewPattern", event => {
        const option = Array.from(picker.options).find(item => item.value === event.detail);
        if (option) preview(option === picker.selectedOptions[0] ? null : option);
    });
    keep.onclick = () => preview(null);
    choose.onclick = () => {
        if (!trial) return;
        picker.value = trial.value;
        picker.dispatchEvent(new Event("change", { bubbles: true }));
    };
    picker.addEventListener("change", () => preview(null));
    // Advanced controls always belong to the selected draft pattern.
    newTabBackgroundAdvancedControls.addEventListener("toggle", () => {
        if (trial && newTabBackgroundAdvancedControls.open) preview(null);
    });
    document.addEventListener("click", event => {
        if (trial && event.target.closest?.(".tab-button, #new-tab-background-advanced-controls")) preview(null);
    }, true);
    function arrow(step, label) {
        const button = document.createElement("button");
        button.type = "button";
        button.className = "secondary-button";
        button.setAttribute("aria-label", label);
        button.textContent = step < 0 ? "←" : "→";
        button.onclick = () => {
            if (trial) {
                const index = (trial.index + step + picker.length) % picker.length;
                preview(picker.options[index]);
                return;
            }
            picker.selectedIndex = (picker.selectedIndex + step + picker.length) % picker.length;
            picker.dispatchEvent(new Event("change", { bubbles: true }));
        };
        return button;
    }
    bar.append(arrow(-1, uiText("Previous pattern")), caption, arrow(1, uiText("Next pattern")));
    bar.className = "phone-pattern-bar";
    const tools = document.createElement("div");
    tools.className = "phone-pattern-tools";
    const expand = document.createElement("button");
    const motion = document.createElement("button");
    for (const button of [expand, motion]) {
        button.type = "button";
        button.className = "secondary-button";
        tools.append(button);
    }
    host.id = "phone-pattern-art";
    expand.setAttribute("aria-controls", host.id);
    expand.setAttribute("aria-expanded", "false");
    expand.textContent = uiText("Expand");
    expand.onclick = () => {
        const large = card.classList.toggle("expanded");
        expand.setAttribute("aria-expanded", String(large));
        expand.textContent = large ? uiText("Shrink") : uiText("Expand");
        centerCard();
        schedule();
    };
    // Pause the existing renderer at its current frame. This never writes lowMotion.
    const reduced = matchMedia("(prefers-reduced-motion: reduce)");
    let paused = false;
    motion.textContent = uiText("Pause");
    motion.onclick = () => {
        paused = !paused;
        effect?.setVisible(!paused);
        schedule();
    };
    reduced.addEventListener("change", schedule);
    card.append(host, bar, actions, tools);
    picker.closest(".card-group").after(card);

    let effect, createEffect, frame, still;
    let loading = false;
    let failed = false;
    let lastScene = "", lastWidth, lastHeight;
    const light = matchMedia("(prefers-color-scheme: light)");
    function release() {
        effect?.dispose();
        effect = null;
        paused = false;
        lastScene = "";
    }
    function draw() {
        frame = 0;
        const rect = host.getBoundingClientRect();
        if (document.hidden || !rect.width || !rect.height || rect.bottom <= 0 || rect.top >= innerHeight) {
            release();
            return;
        }
        const scene = currentNewTabBackground();
        const theme = APPEARANCE.interfaceTheme === "light" ||
            (APPEARANCE.interfaceTheme !== "dark" && light.matches) ? "light" : "dark";
        if (theme !== host.dataset.theme || still !== lowMotion.checked) release();
        host.dataset.theme = theme;
        still = lowMotion.checked;
        host.style.backgroundColor = newTabBackgroundBaseAuto.checked ? "var(--page)" : newTabBackgroundBaseColor.value;
        const option = trial || picker.selectedOptions[0];
        const pattern = option?.textContent || uiText("None");
        if (name.textContent !== pattern) name.textContent = pattern;
        const plain = option?.value === "none";
        const fixed = plain || option?.value === "dots" || still || reduced.matches;
        if (fixed && paused) {
            paused = false;
            effect?.setVisible(true);
        }
        motion.disabled = fixed || !effect || failed;
        const motionLabel = fixed ? uiText("Still") : paused ? uiText("Resume") : uiText("Pause");
        if (motion.textContent !== motionLabel) motion.textContent = motionLabel;
        const status = trial ? (uiText("%1 still selected", picker.selectedOptions[0].textContent)) : plain ? uiText("Base color only") : !newTabBackgroundEnabled.checked ? uiText("Preview only · Off") :
            still ? uiText("Still preview") : uiText("Preview");
        const label = status + " · " + ((option?.index ?? -1) + 1) + " / " + picker.length;
        if (detail.textContent !== label) detail.textContent = label;
        if (plain) {
            release();
            return;
        }
        if (failed) {
            detail.textContent = uiText("Preview unavailable");
            return;
        }
        if (loading) return;
        if (!createEffect) {
            loading = true;
            import("../newtab/effects.js").then(module => {
                createEffect = module.createDashboardEffect;
                loading = false;
                schedule();
            }).catch(unavailable);
            return;
        }
        const preferences = { ...scene, pattern: option?.value || "none", enabled: true,
            color: newTabBackgroundAutoColor.checked ? "" : newTabBackgroundColor.value,
            intensity: rawFromGain(newTabBackgroundIntensity.valueAsNumber, BACKGROUND_GAIN_BASELINES.intensity),
            size: rawFromGain(newTabBackgroundSize.valueAsNumber, BACKGROUND_GAIN_BASELINES.size) };
        // Scrolling within the same visible scene should not rebuild its palette.
        const key = JSON.stringify([preferences.pattern, preferences.color, preferences.intensity,
            preferences.size, preferences.controls?.[preferences.pattern], APPEARANCE.colorTheme]);
        if (key === lastScene) {
            if (paused && (rect.width !== lastWidth || rect.height !== lastHeight)) {
                effect.setVisible(true);
                effect.setVisible(false);
            }
            lastWidth = rect.width;
            lastHeight = rect.height;
            return;
        }
        lastWidth = rect.width;
        lastHeight = rect.height;
        lastScene = key;
        try {
            // A new pattern or edited gain needs a fresh paint, even after pausing.
            if (paused) {
                effect.setVisible(true);
                paused = false;
                motion.textContent = uiText("Pause");
            }
            if (effect) effect.updatePreferences(preferences);
            else effect = createEffect({ host, preferences, useWidgetObstacles: false,
                matchMedia: query => still && query.includes("reduced-motion") ? { matches: true } : matchMedia(query) });
            motion.disabled = fixed;
        } catch {
            unavailable();
        }
    }
    function unavailable() {
        failed = true;
        motion.disabled = true;
        release();
        detail.textContent = uiText("Preview unavailable");
    }
    function schedule() {
        if (!frame) frame = requestAnimationFrame(draw);
    }
    document.addEventListener("WebUIMessage", event => {
        if (event.detail.name === "loadSettings") schedule();
    });
    for (const type of ["input", "change", "click", "scroll", "toggle"])
        document.addEventListener(type, schedule, true);
    document.addEventListener("visibilitychange", () => document.hidden ? release() : schedule());
    light.addEventListener("change", schedule);
    window.addEventListener("resize", schedule);
    window.addEventListener("pagehide", release);
    window.addEventListener("pageshow", schedule);
    schedule();
}
