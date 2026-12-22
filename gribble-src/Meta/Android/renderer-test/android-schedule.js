
// Settings-only extension of force-dark.js. Keep the desktop wire values.
{
    const labels = {
        "automation.mode": { none: uiText("None"), system: uiText("System appearance"), time: uiText("Local time"), location: uiText("Sunset to sunrise") },
        "automation.behavior": { OnOff: uiText("Turn recoloring on and off"), Scheme: uiText("Switch light and dark modes") },
    };
    for (const field of automationFields) {
        if (labels[field.path])
            field.options = field.options.map(value => ({ value, label: labels[field.path][value] }));
        if (field.path === "time.activation" || field.path === "time.deactivation")
            field.description = uiText("Local time in 24-hour format (HH:MM).");
        if (field.path === "location.latitude")
            field.description = uiText("A nearby city is enough. Coordinates are saved in appearance backups.");
    }

    const summary = document.createElement("div");
    summary.className = "force-dark-field";
    summary.id = "phone-schedule-status";
    summary.setAttribute("role", "status");
    const heading = document.createElement("strong");
    const explanation = document.createElement("div");
    explanation.className = "description";
    summary.append(heading, explanation);
    automationControls.before(summary);

    function describe(title, text) {
        heading.textContent = title;
        explanation.textContent = text;
    }
    function refresh() {
        const { automation, time, location } = VALIDATED_OPTIONS || {};
        if (!automation) return;
        if (automation.mode === "none") {
            describe(uiText("No schedule"), uiText("Choose a schedule source to automate website appearance."));
            return;
        }
        if (!automation.enabled) {
            describe(uiText("Schedule paused"), uiText("Enable scheduled appearance to resume with your saved settings."));
            return;
        }
        if (automation.mode === "location" && (location.latitude == null || location.longitude == null)) {
            describe(uiText("Waiting for coordinates"), uiText("Set both latitude and longitude. No automatic change is applied yet."));
            return;
        }
        if (typeof phoneScheduleActive !== "function") {
            describe(uiText("Schedule enabled"), labels["automation.mode"][automation.mode]);
            return;
        }
        const active = phoneScheduleActive({ automation, time, location });
        const scheme = automation.behavior === "Scheme";
        const title = scheme ? (active ? uiText("Dark mode selected") : uiText("Light mode selected")) :
            (active ? uiText("Recoloring scheduled on") : uiText("Recoloring scheduled off"));
        let detail = labels["automation.mode"][automation.mode];
        if (automation.mode === "time") {
            detail += time.activation === time.deactivation ? " " + uiText("· Matching times stay inactive all day.") :
                " · " + time.activation + " – " + time.deactivation +
                (time.activation > time.deactivation ? " " + uiText("the next day.") : ".");
        } else detail += ".";
        if (scheme && !masterEnabled.checked) detail += " " + uiText("Turn on Force dark mode to apply the selected colors.");
        if (VALIDATED_OPTIONS.changeBrowserTheme) detail += active ? " " + uiText("Browser theme follows dark mode.") : " " + uiText("Browser theme follows light mode.");
        describe(title, detail + " " + uiText("Site overrides take priority."));
    }

    let timer;
    function sync(clockChanged = false) {
        clearTimeout(timer);
        if (document.hidden || !panel.open || !panel.getClientRects().length) return;
        refresh();
        const schedule = VALIDATED_OPTIONS?.automation;
        if (!schedule?.enabled || schedule.mode === "none") return;
        if (clockChanged && policyURL) evaluateCurrentSite();
        timer = setTimeout(() => sync(true), 60000 - Date.now() % 60000);
    }
    const update = () => sync();
    document.addEventListener("WebUIMessage", event => {
        if (event.detail.name === "forceDarkOptionsResult" || event.detail.data?.content) update();
    });
    panel.addEventListener("toggle", update);
    masterEnabled.addEventListener("change", update);
    window.addEventListener("hashchange", update);
    document.addEventListener("visibilitychange", () => sync(true));
    matchMedia("(prefers-color-scheme: dark)").addEventListener("change", () => sync(true));
    window.addEventListener("pagehide", () => clearTimeout(timer));
}
