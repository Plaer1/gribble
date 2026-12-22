
// Keep the original rows in place so the Hub's first-match ordering, edit
// closures and draft validation always address the original indices.
function installThemeFilter(list, preset) {
    const box = document.createElement("div");
    box.className = "phone-theme-filter";
    const input = document.createElement("input");
    input.type = "search";
    input.id = preset ? "phone-filter-presets" : "phone-filter-profiles";
    input.placeholder = preset ? uiText("Filter by preset or site") : uiText("Filter by site or preset");
    input.setAttribute("aria-label", input.placeholder);
    input.autocomplete = "off";
    const clear = document.createElement("button");
    clear.type = "button";
    clear.className = "secondary-button";
    clear.textContent = uiText("Clear");
    const count = document.createElement("span");
    count.className = "description";
    count.setAttribute("role", "status");
    box.append(input, clear, count);
    list.before(box);
    function filter() {
        const words = input.value.toLowerCase().split(/\s+/).filter(Boolean);
        const rows = Array.from(list.children);
        box.hidden = rows.length < 2 && !input.value;
        let matches = 0;
        for (const row of rows) {
            const name = preset ? row.querySelector("input").value :
                row.querySelector("select").selectedOptions[0]?.textContent || "";
            const text = (name + " " + row.querySelector("textarea").value).toLowerCase();
            row.hidden = !words.every(word => text.includes(word));
            if (!row.hidden) ++matches;
            for (const button of row.querySelectorAll(".android-theme-priority button")) {
                if (button.phoneBlocked === undefined) button.phoneBlocked = button.disabled;
                button.disabled = words.length > 0 || button.phoneBlocked;
            }
        }
        clear.disabled = !input.value;
        count.textContent = !words.length ? "" : !matches ? uiText("No matches") :
            uiText("%1 of %2 · Clear to reorder", matches, rows.length);
    }
    input.addEventListener("input", filter);
    clear.onclick = () => { input.value = ""; filter(); };
    list.revealTheme = row => { if (row.hidden) clear.click(); };
    new MutationObserver(filter).observe(list, {childList:true});
    filter();
}

installThemeFilter(presetsList, true);
installThemeFilter(profilesList, false);

// Delegate to the original row actions to retain validation and pending saves.
{
    const bar = document.createElement("div");
    bar.id = "phone-theme-draft";
    const title = document.createElement("strong");
    const cancel = document.createElement("button");
    const save = document.createElement("button");
    save.type = cancel.type = "button";
    save.className = "primary-button";
    cancel.className = "secondary-button";
    save.textContent = uiText("Save theme");
    cancel.textContent = uiText("Cancel");
    bar.append(title, cancel, save);
    bar.hidden = true;
    themeControls.before(bar);

    let owner = null;
    function sync() {
        if (!hasActiveThemeDraft()) {
            bar.hidden = true;
            if (owner) {
                const row = owner.list.children[owner.index];
                owner = null;
                if (row) {
                    row.parentElement.revealTheme(row);
                    row.scrollIntoView({block:"center"});
                }
            }
            return;
        }
        const preset = activePresetIndex >= 0;
        const list = preset ? presetsList : profilesList;
        const index = preset ? activePresetIndex : activeProfileIndex;
        const row = list.children[index];
        if (!row) return;
        const opening = !owner || owner.list !== list || owner.index !== index;
        owner = { list, index };
        const identity = preset ? OPTIONS.presets[index].name : OPTIONS.customThemes[index].url[0];
        title.textContent = (preset ? uiText("Editing preset ·") + " " : uiText("Editing site profile ·") + " ") + identity;
        for (const [button, action] of [[save, row.phoneActions.edit], [cancel, row.phoneActions.cancel]]) {
            button.disabled = !action || action.disabled;
            button.onclick = () => action?.click();
        }
        bar.hidden = false;
        if (opening) bar.scrollIntoView({block:"start"});
    }
    const observer = new MutationObserver(sync);
    for (const list of [presetsList, profilesList]) observer.observe(list, {childList:true});
}
