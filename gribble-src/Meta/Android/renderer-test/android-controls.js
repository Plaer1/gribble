
// Called by DesktopSettingsActivity after extracting the private settings resources.
function installPhoneControls(initial) {
    function card(tab, title) {
        const heading = document.createElement("h3");
        heading.className = "card-title";
        heading.textContent = title;
        const container = document.createElement("div");
        container.className = "card";
        const body = document.createElement("div");
        body.className = "card-body";
        container.append(body);
        document.querySelector("#tab-" + tab).append(heading, container);
        return body;
    }
    function row(parent, key, title, note, control) {
        const group = document.createElement("div");
        group.className = "card-group inline-container control-row";
        const label = document.createElement("label");
        label.htmlFor = control.id = "phone-" + key;
        label.textContent = title;
        if (note) {
            const description = document.createElement("p");
            description.className = "description";
            description.textContent = note;
            label.append(description);
        }
        group.append(label, control);
        parent.append(group);
        return control;
    }
    function toggle(parent, key, title, note) {
        const input = document.createElement("input");
        input.type = "checkbox";
        input.setAttribute("switch", "");
        input.checked = initial[key];
        input.addEventListener("change", () => {
            if (!confirm("phone-control/" + key + "/" + input.checked)) input.checked = !input.checked;
        });
        return row(parent,key,title,note,input);
    }
    function openPanel(parent, key, title, note) {
        const button = document.createElement("button");
        button.className = "secondary-button";
        button.textContent = uiText("Open after Apply");
        androidPanelButton(button,key);
        row(parent,key,title,note,button);
    }
    openPanel(card("mouse",uiText("Long press")),"touch",uiText("Web context menu"),
        uiText("Choose radial actions or Android text selection. Adjust menu size, labels and command order in Quick settings."));
    document.addEventListener("WebUILoaded", () => {
        for (const [id,key] of [
            ["export-content-blocker-exceptions","hosts-export"],
            ["export-custom-content-blocker-filters","filters-export"],
            ["import-custom-content-blocker-filters","filters-import"],
            ["export-dynamic-content-blocker-rules","rules-export"],
            ["import-dynamic-content-blocker-rules","rules-import"]
        ]) {
            const button = document.getElementById(id);
            button.textContent = key.endsWith("-import") ? uiText("Import after Apply") : uiText("Export after Apply");
            androidPanelButton(button,key,true);
        }
        for (const [id,key] of [["android-feedback","feedback"], ["android-advanced","advanced"],
                ["android-filter-lists","filter-lists"], ["android-blocking-log","blocking-log"]]) {
            const button = document.getElementById(id);
            if (button) androidPanelButton(button,key);
        }
    }, { once:true });
    const pattern = document.querySelector("#new-tab-background-pattern").closest(".card-group");
    const loading = toggle(pattern.parentElement,"loadingWallpaper",uiText("Emoji Drift while loading"),
        uiText("When Emoji Drift is on, show it briefly while pages load. Tap to reveal the page."));
    pattern.after(loading.closest(".card-group"));
    installDashboard(initial,card,row,toggle,openPanel);
    installEngineControls(initial,row,toggle);
    const bars = document.getElementById("always-show-scrollbars").closest(".card-group");
    const fading = toggle(bars.parentElement,"webViewScrollbars",uiText("Show fading scrollbars in WebView"),
        uiText("Applies when Always show scrollbars is off."));
    bars.after(fading.closest(".card-group"));
    const privacy = document.querySelector("#global-privacy-control-toggle").closest(".card-body");
    const cookies = toggle(privacy,"cookies",uiText("Accept cookies"),uiText("Both cookie switches apply to WebView. Turning this off keeps existing cookies. Each Gribble tab has separate temporary cookies."));
    const third = toggle(privacy,"thirdParty",uiText("Allow third-party cookies"));
    const syncCookies = () => { third.disabled = !cookies.checked; };
    cookies.addEventListener("change",syncCookies);
    syncCookies();
    toggle(document.querySelector("#browsing-data-settings").closest(".card-body"),
        "historyOff",uiText("Skip history for new tabs"),initial.isolated ?
            uiText("No-history WebView tabs share separate storage until the last one closes. Each no-history Gribble tab has its own temporary storage.") :
            uiText("This WebView shares cookies and storage with regular tabs. Only history is skipped."));

    const pages = card("permissions",uiText("Websites"));
    const js = toggle(pages,"javascript",uiText("JavaScript"),uiText("Dark Reader and page enhancements need JavaScript. Reload open pages after changing."));
    toggle(pages,"storage",uiText("Site storage"),uiText("Allow websites in WebView tabs to use DOM storage."));
    toggle(pages,"images",uiText("Load images"));
    toggle(pages,"desktop",uiText("Request desktop sites"),uiText("Changing the browser identity may reload open pages."));
    const scripts = card("permissions",uiText("Scripts and styles"));
    const builtins = [
        toggle(scripts,"comic",uiText("Comic Clankify Everything!"),uiText("Apply Comic Clank to websites on reload.")),
        toggle(scripts,"github",uiText("GitHub file list")),
        toggle(scripts,"youtube",uiText("YouTube windowed fullscreen"))
    ];
    const syncScripts = () => { for (const control of builtins) control.disabled = !js.checked; };
    js.addEventListener("change",syncScripts);
    syncScripts();
    openPanel(scripts,"scripts",uiText("Edit user script"),uiText("Review or edit code in Android. Opening the editor does not run it."));

    const memory = document.querySelector("#discard-hidden-tabs-after").closest(".card-body");
    toggle(memory,"pause",uiText("Pause hidden pages"),uiText("Ask WebView to pause work while a page is off screen."));
    openPanel(memory,"memory",uiText("Manage memory"),uiText("Review options for discarding inactive tabs and clearing the memory cache."));

    const translation = document.createElement("select");
    for (const [code, name] of Object.entries(initial.languages)) translation.add(new Option(name,code));
    let target = translation.value = initial.translation;
    translation.addEventListener("change", () => {
        if (confirm("phone-control/translation/" + translation.value)) target = translation.value;
        else translation.value = target;
    });
    row(card("languages",uiText("Translation")),"translation",uiText("Translate into"),
        uiText("Choosing Translate in Gribble sends the current page address to Google Translate. Changing this preference sends nothing."),translation);
}

// The last requested panel replaces the previous destination in the host.
// All modules share this document, including the independently loaded tabs.
function androidPanelButton(button,key,replaceDesktop = false) {
    const caption = button.textContent;
    let selected = false;
    document.addEventListener("androidPanelChanged", event => {
        selected = event.detail === key;
        button.textContent = selected ? uiText("Cancel action") : caption;
    });
    button.addEventListener("click", event => {
        if (replaceDesktop) {
            event.stopImmediatePropagation();
            event.preventDefault();
        }
        if (confirm((selected ? "cancel-panel/" : "open-panel/") + key))
            document.dispatchEvent(new CustomEvent("androidPanelChanged", { detail: selected ? "" : key }));
    }, replaceDesktop);
}
