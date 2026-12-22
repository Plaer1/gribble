
// Retain the desktop variable editor only for switches handled by Android.
{
    const root = document.querySelector("#tab-advanced");
    const cache = root.querySelector("#browsing-data-settings-max-disk-cache-size");
    const unit = root.querySelector("#browsing-data-settings-max-disk-cache-unit");
    const setMaximum = () => { cache.max = String(unit.value === "GiB" ? 8589934591 : 8796093022207); };
    unit.addEventListener("change", setMaximum, true);
    document.addEventListener("WebUIMessage", event => {
        if (event.detail.name === "loadSettings") queueMicrotask(setMaximum);
    });
    root.querySelector('label[for="browsing-data-settings-max-disk-cache-size"] .description').textContent =
        uiText("HTTP cache per regular Gribble tab. Gribble can use less when storage is low. No-history tabs skip this cache.");
    const note = document.createElement("p");
    note.className = "description";
    note.textContent = uiText("WebView manages its own DNS and disk cache. Remote debugging is available in Gribble’s Android developer tools.");
    const button = document.createElement("button");
    button.className = "secondary-button";
    button.textContent = uiText("Developer tools after Apply");
    button.id = "android-advanced";
    root.append(note, button);
    const descriptions = new Map([
        ["debug.ui.show_advanced_debug_menu", uiText("Put inspection shortcuts at the top of the browser menu.")],
        ["debug.ui.show_tab_performance_monitor", uiText("Gribble shows CPU, memory, transfer rates and frame rate. Regular tabs show page timing and resource count with JavaScript enabled.")]
    ]);
    configFilter.placeholder = uiText("Find a developer setting");
    document.addEventListener("WebUIMessage", event => {
        if (event.detail.name !== "loadSettings") return;
        for (const row of configList.querySelectorAll(".config-row")) {
            const key = row.querySelector("input, textarea").id;
            if (!descriptions.has(key)) {
                row.style.setProperty("display", "none", "important");
                continue;
            }
            row.querySelector(".description").textContent = descriptions.get(key);
            row.dataset.filterText = (key + " " + row.textContent).toLowerCase();
        }
        applyFilter();
    });
}
