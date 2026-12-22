
// Extend content.js's two host dialogs. Only the temporary settings Hub receives edits.
{
    const filter = document.createElement("input");
    filter.type = "search";
    filter.placeholder = uiText("Filter sites");
    filter.setAttribute("aria-label", filter.placeholder);
    const summary = hostSettings.querySelector(".dialog-body p");
    summary.after(filter);
    const footer = hostSettingsResetAll.parentElement;
    const cancel = document.createElement("button");
    cancel.className = "secondary-button";
    cancel.textContent = uiText("Cancel");
    cancel.hidden = true;
    footer.prepend(cancel);
    let total = 0;

    function clearPrompt() {
        cancel.hidden = true;
        hostSettingsResetAll.textContent = uiText("Reset all (%1)", total);
    }
    cancel.onclick = clearPrompt;
    hostSettingsResetAll.addEventListener("click", event => {
        if (!cancel.hidden) {
            clearPrompt();
            return;
        }
        event.stopImmediatePropagation();
        cancel.hidden = false;
        hostSettingsResetAll.textContent = uiText("Confirm reset of all %1", total);
    }, true);
    function applyFilter() {
        const query = filter.value.trim().toLowerCase();
        const rows = hostSettingsList.querySelectorAll("[data-host]");
        total = rows.length;
        let shown = 0;
        for (const row of rows) {
            row.hidden = !row.dataset.host.toLowerCase().includes(query);
            if (!row.hidden) ++shown;
        }
        summary.textContent = query ? (shown ? uiText("%1 of %2 sites", shown, total) : uiText("No matching sites")) +
            ". " + uiText("Reset all includes hidden sites.") : uiText("Use default removes one override. Tap Apply to save changes.");
        clearPrompt();
    }
    filter.oninput = applyFilter;
    hostSettings.addEventListener("close", () => {
        filter.value = "";
        clearPrompt();
    });

    function makeEditable(row) {
        const setting = CURRENT_HOST_SETTING;
        const host = row.dataset.host;
        let url;
        try { url = new URL("https://" + host + "/"); } catch { return; }
        if (url.hostname !== host || url.username || url.password || url.port || url.pathname !== "/" ||
            url.search || url.hash || host.length > 255) return;
        const value = CONTENT[HOST_SETTINGS[setting].key][host];
        const old = row.querySelector(".dialog-list-item-value");
        const dark = setting === "force-dark";
        const control = document.createElement(dark ? "select" : "input");
        control.setAttribute("aria-label", dark ? uiText("Recolor %1", host) : uiText("Size in percent for %1", host));
        if (dark) {
            control.add(new Option(uiText("Always on"), "on"));
            control.add(new Option(uiText("Always off"), "off"));
            control.value = value ? "on" : "off";
        } else {
            control.type = "number";
            control.min = "50";
            control.max = "300";
            control.step = "1";
            control.value = String(Math.round(value * 100));
        }
        control.onchange = () => {
            if (!dark && (!Number.isInteger(control.valueAsNumber) || control.valueAsNumber < 50 || control.valueAsNumber > 300)) {
                control.value = String(Math.round(value * 100));
                return;
            }
            const fields = dark ? { enabled: control.value === "on" } : { percent: control.valueAsNumber };
            ladybird.sendMessage("setAndroidSiteAppearance", { setting, origin: url.origin, ...fields });
        };
        old.replaceChildren(control);
        if (!dark) old.append("%");
    }
    new MutationObserver(() => {
        for (const row of hostSettingsList.querySelectorAll("[data-host]")) makeEditable(row);
        applyFilter();
    }).observe(hostSettingsList, { childList: true });
}
