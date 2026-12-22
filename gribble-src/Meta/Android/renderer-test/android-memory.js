
// Added to the end of the desktop tabs.js module in the Android browser only.
// Keep both controls on one policy. WebView chooses its own process model.
const androidMemory = document.querySelector("#discard-hidden-tabs-after");
document.querySelector("#tab-processes").closest(".card-group").remove();
const androidMemoryNote = uiText("Hidden pages reload when selected. Active, private and loading tabs stay open. Form and media detection is best effort.");
document.querySelector('label[for="discard-hidden-tabs-after"] .description').textContent = androidMemoryNote;
document.querySelector('label[for="automatic-hibernation-policy"] .description').textContent = androidMemoryNote;

function showAndroidInterval() {
    const interval = TAB_SETTINGS.automaticHibernationEnabled ? Number(TAB_SETTINGS.automaticHibernationTimeoutMinutes) : 0;
    androidMemory.querySelector("[data-custom]")?.remove();
    if (![0, 30, 60, 120, 240, 480].includes(interval)) {
        const option = new Option(uiText("After %1 minutes", interval), String(interval));
        option.dataset.custom = "true";
        androidMemory.add(option);
    }
    androidMemory.value = String(interval);
}

androidMemory.addEventListener("change", () => {
    const minutes = Number(androidMemory.value);
    customHibernationDraft = null;
    TAB_SETTINGS.automaticHibernationEnabled = minutes > 0;
    if (minutes) TAB_SETTINGS.automaticHibernationTimeoutMinutes = minutes;
    saveTabSettings();
    loadSettings({tabs: TAB_SETTINGS});
});
automaticHibernationPolicy.addEventListener("change", showAndroidInterval);
automaticHibernationTimeout.addEventListener("change", showAndroidInterval);
document.addEventListener("WebUIMessage", event => {
    if (event.detail.name === "loadSettings" && event.detail.data.tabs) showAndroidInterval();
});

// Keep the desktop position as the wide-screen layout and stage the independent
// phone choice in the editor activity until the same Apply operation.
{
    const wideLabel = document.querySelector('label[for="tab-bar-position"]');
    wideLabel.firstChild.textContent = uiText("Wide screen tab bar");
    wideLabel.querySelector(".description").textContent =
        uiText("At 834 dp and wider. Unified puts navigation and tabs together on the left.");
    const group = document.createElement("div");
    group.className = "card-group inline-container";
    const label = document.createElement("label");
    label.htmlFor = "phone-tab-position";
    label.textContent = uiText("Phone tab bar");
    const phone = document.createElement("select");
    phone.id = label.htmlFor;
    phone.add(new Option(uiText("Tab list only"), "sheet"));
    phone.add(new Option(uiText("Top"), "top"));
    phone.add(new Option(uiText("Bottom"), "bottom"));
    group.append(label, phone);
    tabLayoutGroup.before(group);
    document.addEventListener("WebUILoaded", () => {
        phone.value = confirm("phone-tabs/is/top") ? "top" :
            confirm("phone-tabs/is/bottom") ? "bottom" : "sheet";
    });
    phone.addEventListener("change", () => confirm("phone-tabs/set/" + phone.value));
    const restoreBookmarks = () => document.querySelector("#show-bookmarks-bar").parentElement.classList.remove("hidden");
    tabBarPosition.addEventListener("change", restoreBookmarks);
    document.addEventListener("WebUIMessage", restoreBookmarks);
    // Keep the elements for desktop tabs.js, but exclude unmapped options
    // from both settings search and the Android finder.
    function omit(element) {
        element.hidden = true;
        element.style.setProperty("display", "none", "important");
    }
    for (const id of ["tabs-on-top", "vertical-tabs-expand-on-hover", "remove-tab-spacing-maximized",
        "align-next-close-button"])
        omit(document.getElementById(id).closest(".card-group"));
    document.querySelector('label[for="show-tab-preview-popup"] .description').textContent =
        uiText("Hover over a tab or choose Preview tab in its menu to see the title, address and a thumbnail when available. Sleeping tabs stay asleep.");
    document.querySelector('label[for="show-tab-memory-usage"] .description').textContent =
        uiText("Gribble estimates include shared processes. Android WebView has no per-tab estimate.");
    document.querySelector('label[for="tiling-enabled"] .description').textContent =
        uiText("Drag a tab icon from a tab bar onto a page or pane. Drop near a side for columns or near the top or bottom for rows.");
    const titleRow = document.createElement("div");
    titleRow.className = "card-group inline-container";
    const titleLabel = document.createElement("label");
    titleLabel.htmlFor = "show-title-bar-on-each-tile";
    titleLabel.textContent = uiText("Show a title bar on each tile");
    const titleToggle = document.createElement("input");
    titleToggle.type = "checkbox";
    titleToggle.id = titleLabel.htmlFor;
    titleToggle.setAttribute("switch", "");
    titleRow.append(titleLabel, titleToggle);
    document.getElementById("tiling-enabled").closest(".card-group").after(titleRow);
    tabBehaviorControls.push([titleToggle.id, "showTitleBarOnEachTile", "checked"]);
    titleToggle.addEventListener("change", () => {
        TAB_SETTINGS.showTitleBarOnEachTile = titleToggle.checked;
        saveTabSettings();
    });
    const dragHelp = document.createElement("p");
    dragHelp.className = "description";
    dragHelp.textContent = uiText("On a top or bottom bar, drag a tab icon onto another tab or stack. Release when the outline fills. Tab menus always allow grouping.");
    document.querySelector('label[for="stacking-enabled"]').append(dragHelp);
    const stackHelp = document.createElement("p");
    stackHelp.className = "description";
    const stacks = document.getElementById("tab-stack-presentation");
    const describeStacks = () => {
        stackHelp.textContent = stacks.value === "compact"
            ? uiText("On a top or bottom tab bar, tap the active stack to choose a tab.")
            : uiText("Applies to top and bottom tab bars. Side panels and the tab list keep their groups.");
    };
    document.querySelector('label[for="tab-stack-presentation"]').append(stackHelp);
    stacks.addEventListener("change", describeStacks);
    document.addEventListener("WebUIMessage", describeStacks);
    describeStacks();
    const middleButtonCard = document.getElementById("enable-autoscroll").closest(".card");
    omit(middleButtonCard.previousElementSibling);
    omit(middleButtonCard);
    document.querySelector('label[for="dim-hibernated-tabs"]').textContent = uiText("Dim sleeping tabs");
    document.querySelector('label[for="tab-inline-address-editing"] .description').textContent =
        uiText("Double tap a tab to edit its address. Tap once to select it.");
}
