
// Attached to force-dark.js only in the integrated Android settings page.
// The desktop editor rebuilds rows on every validated theme change. Preserve
// local edits by preset id while the saved name and patterns remain unchanged.
function pendingPresetDetails() {
    const edits = new Map();
    for (const row of presetsList.children) {
        const saved = row.phoneSaved;
        if (!saved) continue;
        const name = row.querySelector("input").value;
        const urls = row.querySelector("textarea").value;
        if (!row.phoneSubmitting && (name !== saved.name || urls !== saved.urls))
            edits.set(saved.id, { saved, name, urls, row });
    }
    return edits;
}

function restorePresetDetails(row, preset, edits) {
    const saved = { id: preset.id, name: preset.name || "", urls: textFromList(preset.urls) };
    row.phoneSaved = saved;
    const edit = edits.get(saved.id);
    if (edit && edit.saved.name === saved.name && edit.saved.urls === saved.urls) {
        row.querySelector("input").value = edit.name;
        row.querySelector("textarea").value = edit.urls;
    }
}

function reviewAndroidDraft(target, message, discard, tab = "appearance") {
    target.parentElement?.revealTheme?.(target);
    document.getElementById("tab-button-" + tab).click();
    for (let parent = target; parent; parent = parent.parentElement)
        if (parent.localName === "details") parent.open = true;

    const notice = document.createElement("div");
    notice.id = "phone-draft-review";
    notice.className = "force-dark-status";
    notice.setAttribute("role", "alert");
    notice.textContent = message;
    if (discard) {
        const button = document.createElement("button");
        button.className = "secondary-button";
        button.type = "button";
        button.textContent = uiText("Discard this edit");
        button.onclick = () => { discard(); notice.remove(); };
        notice.append(button);
    }
    if (target.parentElement === presetsList || target.parentElement === profilesList) target.prepend(notice);
    else target.before(notice);
    notice.phoneTarget = target;
    requestAnimationFrame(() => requestAnimationFrame(() => notice.scrollIntoView({block:"start"})));
    return "review";
}

async function checkAndroidDraft() {
    if (document.querySelector("dialog[open]")) return "dialog";
    document.getElementById("phone-draft-review")?.remove();
    // Native toolbar clicks don't move DOM focus. Deliver change before
    // checking the Hub's pending requests and the local theme draft.
    document.activeElement?.blur();
    const deadline = performance.now() + 4500;
    while (pendingOptionRequests.size && performance.now() < deadline)
        await new Promise(resolve => setTimeout(resolve, 40));
    if (pendingOptionRequests.size) return "busy";
    const engines = document.getElementById("search-engine-edit-form")?.phoneReview?.(reviewAndroidDraft);
    if (engines && engines !== "ready") return engines;
    const blocking = document.getElementById("tab-blocking")?.phoneReview?.(reviewAndroidDraft);
    if (blocking && blocking !== "ready") return blocking;
    if (hasActiveThemeDraft()) {
        const row = activeProfileIndex >= 0 ? profilesList.children[activeProfileIndex] : presetsList.children[activePresetIndex];
        return reviewAndroidDraft(row, uiText("Choose Save theme or Cancel in this row before tapping Apply."));
    }
    const edit = pendingPresetDetails().values().next().value;
    if (edit) {
        return reviewAndroidDraft(edit.row, uiText("Choose Save details to keep your changes to this preset."), () => {
            edit.row.querySelector("input").value = edit.saved.name;
            edit.row.querySelector("textarea").value = edit.saved.urls;
        });
    }
    const name = document.getElementById("force-dark-preset-name");
    const urls = document.getElementById("force-dark-preset-urls");
    if (name.value.trim() || urls.value.trim())
        return reviewAndroidDraft(name.parentElement, uiText("Choose Save current theme to create this preset."),
            () => { name.value = urls.value = ""; });
    const site = document.getElementById("force-dark-profile-url");
    const origin = siteContext.replace(/\/$/, "");
    if (site.value.trim() && site.value.trim() !== origin)
        return reviewAndroidDraft(site.parentElement, uiText("Add this site profile before tapping Apply."), () => { site.value = origin; });
    const css = VALIDATED_OPTIONS.theme?.stylesheet || "";
    if (customStylesheet.value !== css.replace(/\r\n?/g, "\n"))
        return reviewAndroidDraft(customStylesheet, uiText("Gribble could not save this stylesheet. Correct it or discard this edit."),
            () => { customStylesheet.value = css; });
    const startup = await document.getElementById("startup-mode")?.phoneCommit?.(reviewAndroidDraft);
    if (startup && startup !== "ready") return startup;
    return document.getElementById("dns-upstream")?.phoneCommit?.(reviewAndroidDraft) ?? "ready";
}

// New preset and profile forms live outside the lists that renderAll rebuilds.
// Remove their guidance when the form clears, including after a successful save.
function clearResolvedReview() {
    const notice = document.getElementById("phone-draft-review");
    if (!notice) return;
    const target = notice.phoneTarget;
    if (target === customStylesheet) {
        if (!pendingOptionRequests.size && customStylesheet.value === (VALIDATED_OPTIONS.theme?.stylesheet || "").replace(/\r\n?/g, "\n"))
            notice.remove();
    } else if (target?.classList.contains("force-dark-inline-form")) {
        if (![...target.querySelectorAll("input, textarea")].some(input => input.value.trim())) notice.remove();
    }
}
for (const id of ["force-dark-save-preset", "force-dark-add-profile"])
    document.getElementById(id).addEventListener("click", clearResolvedReview);
panel.addEventListener("input", clearResolvedReview);
document.addEventListener("WebUIMessage", clearResolvedReview);
