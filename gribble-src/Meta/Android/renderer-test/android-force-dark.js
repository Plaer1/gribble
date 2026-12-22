
// File and network actions belong to the browser, outside the temporary Hub.
{
    const pending = document.createElement("p");
    pending.className = "description";
    pending.setAttribute("role", "status");
    const actions = document.querySelector(".force-dark-actions");
    actions.before(pending);
    function stageAction(key, label, target) {
        if (!confirm("open-panel/" + key)) return;
        document.dispatchEvent(new CustomEvent("androidPanelChanged", { detail: key }));
        const cancel = document.createElement("button");
        cancel.type = "button";
        cancel.className = "secondary-button";
        cancel.textContent = uiText("Cancel action");
        cancel.onclick = () => {
            confirm("cancel-panel/" + key);
            target.replaceChildren();
        };
        target.append(uiText("Tap Apply to %1.", label) + " ", cancel);
    }
    for (const [id, key, label] of [
        ["export-css","dark-css",uiText("save the current page’s generated CSS")],
        ["import","dark-import",uiText("choose a settings file")],
        ["export","dark-export",uiText("save a settings backup")],
        ["update-data","dark-update",uiText("review the compatibility update")],
        ["reset-data","dark-restore",uiText("review restoring bundled data")],
    ]) {
        const button = document.getElementById("force-dark-" + id);
        button.addEventListener("click", event => {
            event.stopImmediatePropagation();
            event.preventDefault();
            stageAction(key, label, pending);
        }, true);
    }

    const preview = document.createElement("button");
    preview.className = "secondary-button";
    preview.textContent = uiText("Full-screen preview after Apply");
    const hint = document.createElement("p");
    hint.className = "description";
    hint.setAttribute("role", "status");
    document.addEventListener("androidPanelChanged", () => {
        pending.replaceChildren();
        hint.replaceChildren();
    });
    preview.addEventListener("click", () => {
        stageAction("scene", uiText("save and open the background gallery"), hint);
    });
    document.querySelector("#new-tab-background-advanced-controls").after(preview,hint);

    // The phone's update opt-in is separate from portable appearance files.
    const service = document.querySelector("#update-checks");
    function syncAutomatic() {
        const control = automationControls.querySelector("#fd-updates-automatic");
        if (!control) return;
        control.checked = service.checked;
        control.disabled = service.disabled;
        const note = control.closest(".force-dark-field").querySelector(".description");
        if (note) note.textContent = service.disabled ? uiText("Paused in Privacy and security.") :
            uiText("Check GitHub for site fixes when Gribble starts. Shared with Privacy and security.");
    }
    automationControls.addEventListener("change", event => {
        if (event.target.id !== "fd-updates-automatic") return;
        event.stopImmediatePropagation();
        service.checked = event.target.checked;
        service.dispatchEvent(new Event("change"));
    }, true);
    new MutationObserver(syncAutomatic).observe(automationControls, { childList: true });
    document.addEventListener("phoneServicesChanged", syncAutomatic);
}

// Describe the page renderer actually used in this build.
themeControls.previousElementSibling.textContent =
    uiText("Regular tabs need JavaScript for recoloring. The Gribble tab and preview use Gribble’s own renderer.");
themeFields.find(field => field.path === "theme.engine").description =
    uiText("Gribble uses native painting for Dynamic mode. WebView uses bundled Dark Reader for Dynamic mode.");
document.querySelector("#force-dark-custom-css .description").textContent =
    uiText("Add local CSS directly here, up to 128 KiB. External @import rules are rejected.");
document.querySelector("#force-dark-developer-fixes .description").textContent =
    uiText("Local compatibility rules stay on this device.");

siteFields.find(field => field.path === "enableForPDF").label = uiText("Recolor PDFs in Gribble’s built-in viewer");
siteFields.find(field => field.path === "enableForFilePages").label = uiText("Recolor local HTML opened in Gribble");
document.querySelector(".force-dark-export-help").textContent =
    uiText("Apply to export the current page’s generated rules and custom CSS. Live changes made by Dark Reader are excluded.");

document.addEventListener("WebUILoaded", () => {
    const target = location.hash === "#force-dark-controls" ? panel :
        new URLSearchParams(location.search).has("background") ?
            document.querySelector("#new-tab-background-enabled").closest(".card-group") : null;
    if (target) requestAnimationFrame(() => target.scrollIntoView({block:"start"}));
}, {once:true});

// Report the data Hub actually accepted, including a fallback to the bundled copy.
function androidDataStatus(status) {
    if (status.error) return status.error;
    const installed = status.source === "cache";
    const source = installed ? uiText("Installed site fixes") : uiText("Bundled site fixes");
    const date = installed && status.updatedAt ? " · " + new Date(status.updatedAt).toLocaleDateString() : "";
    const revision = status.dataRevision ? " · Data ID " + String(status.dataRevision).slice(0,12) : "";
    return source + date + revision;
}

// The Android host supplies a regular HTTPS origin only. Keep the pattern lists
// independent of the host choice, which takes precedence in Gribble's policy.
if (siteContext) {
    const host = new URL(siteContext).hostname;
    const choice = document.createElement("select");
    choice.id = "phone-site-appearance";
    choice.add(new Option(uiText("Use default"), "default"));
    choice.add(new Option(uiText("Always on"), "on"));
    choice.add(new Option(uiText("Always off"), "off"));
    const label = document.createElement("label");
    label.htmlFor = choice.id;
    label.textContent = uiText("Recolor this site");
    const note = document.createElement("p");
    note.className = "description";
    const group = document.createElement("div");
    group.className = "force-dark-field";
    group.style.gridColumn = "1 / -1";
    group.append(label,choice,note);
    document.querySelector("#force-dark-site-summary").after(group);

    const size = document.createElement("select");
    size.id = "phone-site-size";
    const title = document.createElement("label");
    title.htmlFor = size.id;
    title.textContent = uiText("Website size for") + " " + host;
    title.style.overflowWrap = "anywhere";
    const row = document.createElement("div");
    row.className = "card-group inline-container";
    row.append(title,size);
    document.querySelector("#default-zoom-level").closest(".card-group").after(row);

    function save(setting, value, fields) {
        if (value === "default")
            ladybird.sendMessage("resetHostSetting", {setting, host});
        else
            ladybird.sendMessage("setAndroidSiteAppearance", {setting, origin:siteContext, ...fields});
    }
    choice.addEventListener("change", () => save("force-dark",choice.value,{enabled:choice.value === "on"}));
    size.addEventListener("change", () => save("zoom",size.value,{percent:Number(size.value)}));
    document.addEventListener("WebUIMessage", event => {
        if (event.detail.name !== "loadSettings") return;
        const content = event.detail.data?.content;
        if (!content) return;
        const manual = content.forceDarkPerHost?.[host];
        choice.value = typeof manual === "boolean" ? (manual ? "on" : "off") : "default";
        note.textContent = choice.value === "default" ?
            uiText("Follows your schedule and site lists. A manual choice applies to this host on all ports.") :
            uiText("This choice overrides the master switch, schedule and lists. Select Use default to follow them again.");
        const current = Math.round(content.zoomPerHost?.[host] * 100);
        const base = Math.round(content.defaultZoomLevelFactor * 100);
        size.replaceChildren(new Option(uiText("Default (") + base + "%)", "default"));
        for (let n = 50; n <= 300; ++n)
            if ((n % 5 === 0 && n !== base) || n === current)
                size.add(new Option(n + "%", String(n)));
        size.value = Number.isFinite(current) ? String(current) : "default";
        evaluateCurrentSite();
    });
}

// An empty control color leaves the page alone. "auto" generates a Gribble rule.
// Palette fields always require an explicit color, including in theme drafts.
function androidColorField(definition, labelNode, fieldValue, commit) {
    const { path, label, defaultValue } = definition;
    const optional = path === "theme.selectionColor" || path === "theme.scrollbarColor";
    const group = document.createElement("div");
    group.className = "android-theme-color";
    const mode = document.createElement("select");
    const pair = document.createElement("div");
    pair.className = "force-dark-range-pair";
    const swatch = document.createElement("input");
    swatch.type = "color";
    swatch.setAttribute("aria-label", label);
    const text = document.createElement("input");
    text.type = "text";
    text.maxLength = 7;
    text.spellcheck = false;
    text.setAttribute("aria-label", uiText("%1 hex value", label));
    const hint = document.createElement("p");
    hint.className = "description";
    hint.setAttribute("role", "status");
    const current = fieldValue() ?? defaultValue;
    swatch.value = text.value = validColor(current) ? current : defaultValue;
    if (optional) {
        mode.id = labelNode.htmlFor;
        mode.add(new Option(uiText("Website default"), ""));
        mode.add(new Option(uiText("Automatic"), "auto"));
        mode.add(new Option(uiText("Custom"), "custom"));
        mode.value = validColor(current) ? "custom" : current;
        const sync = () => {
            pair.hidden = mode.value !== "custom";
            hint.textContent = mode.value === "" ? uiText("Leave the website’s colors alone.") :
                mode.value === "auto" ? uiText("Use Gribble’s colors.") : "";
        };
        sync();
        mode.addEventListener("change", () => {
            sync();
            commit(mode.value === "custom" ? swatch.value : mode.value);
        });
        group.append(mode);
    } else {
        swatch.id = labelNode.htmlFor;
    }
    swatch.addEventListener("input", () => { text.value = swatch.value; });
    swatch.addEventListener("change", () => {
        hint.textContent = "";
        text.value = swatch.value;
        commit(swatch.value.toLowerCase());
    });
    text.addEventListener("change", () => {
        let value = text.value.trim().toLowerCase().replace(/^#/, "");
        if (/^[a-f0-9]{3}$/.test(value))
            value = value.split("").map(digit => digit + digit).join("");
        if (!validColor("#" + value)) {
            text.value = swatch.value;
            hint.textContent = uiText("Enter 3 or 6 hex digits. The previous color is unchanged.");
            return;
        }
        hint.textContent = "";
        swatch.value = text.value = "#" + value;
        commit(text.value);
    });
    pair.append(swatch, text);
    group.append(pair, hint);
    return group;
}

// Rebuilding the preset list would discard unsubmitted name and pattern inputs.
function androidDetailsSaved(notice) {
    for (const [i, element] of Array.from(presetsList.children).entries()) {
        const preset = OPTIONS.presets[i];
        if (element.querySelector("input").value !== preset.name ||
            element.querySelector("textarea").value !== textFromList(preset.urls)) {
            const message = uiText("Save details for preset %1 first.", i + 1);
            presetsList.revealTheme(element);
            if (notice) notice.textContent = message;
            else {
                report(message, true);
                element.scrollIntoView({ block: "center" });
                element.querySelector("input").focus();
            }
            return false;
        }
    }
    return true;
}

function androidPriority(row, group, index, edit, cancel) {
    row.phoneActions = { edit, cancel };
    const rows = OPTIONS[group];
    if (rows.length < 2) return;
    const kind = group === "presets" ? uiText("preset") : uiText("site profile");
    const actions = document.createElement("div");
    actions.className = "android-theme-priority";
    const position = document.createElement("strong");
    position.textContent = (group === "presets" ? uiText("Preset") + " " : uiText("Site profile") + " ") + (index + 1);
    actions.append(position);
    const notice = document.createElement("p");
    notice.className = "description";
    notice.setAttribute("role", "status");
    for (const delta of [-1, 1]) {
        const target = index + delta;
        const direction = delta === -1 ? uiText("up") : uiText("down");
        const button = document.createElement("button");
        button.type = "button";
        button.className = "secondary-button";
        button.textContent = uiText("Move") + " " + direction;
        button.setAttribute("aria-label", uiText("Move") + " " + kind + " " + (index + 1) + " " + direction);
        button.disabled = hasActiveThemeDraft() || target < 0 || target >= rows.length;
        button.addEventListener("click", () => {
            if (hasActiveThemeDraft() || rows !== OPTIONS[group]) return;
            if (pendingOptionRequests.size) {
                notice.textContent = uiText("Wait for the previous change, then try again.");
                return;
            }
            if (!androidDetailsSaved(notice)) return;
            [rows[index], rows[target]] = [rows[target], rows[index]];
            saveOptions(uiText("Changing %1 priority…", kind), group);
            if (group === "presets") renderPresets();
            else renderProfiles();
        });
        actions.append(button);
    }
    actions.append(notice);
    row.prepend(actions);
}

presetsList.closest(".force-dark-profile-editor").querySelector(".force-dark-editor-heading .description").textContent =
    uiText("The first matching preset applies when no site profile matches.");
profilesList.closest(".force-dark-profile-editor").querySelector(".force-dark-editor-heading .description").textContent =
    uiText("The first matching profile wins. Copy a preset or use the current theme.");
