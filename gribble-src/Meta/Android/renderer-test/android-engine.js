
// Browser-only choices are staged in the activity, outside the Hub's profile.
function installEngineControls(initial, row, toggle) {
    const tabs = document.getElementById("tab-tabs");
    const engine = document.createElement("select");
    engine.add(new Option(uiText("Android System WebView"),"webview"));
    engine.add(new Option(uiText("Gribble · Experimental"),"gribble"));
    let saved = initial.gribbleByDefault ? "gribble" : "webview";
    engine.value = saved;
    const body = document.createElement("div");
    body.className = "card-body";
    const card = document.createElement("div");
    card.className = "card";
    card.append(body);
    const heading = document.createElement("h3");
    heading.className = "card-title";
    heading.textContent = uiText("Browser engine");
    tabs.prepend(heading,card);
    row(body,"engine",uiText("Default browser engine"),
        uiText("For new regular and no-history tabs. Existing tabs keep their engine. Local HTML opens in WebView."),engine);
    engine.parentElement.dataset.filterText = "renderer gribble webview";
    if (initial.tabEngine) {
        const current = document.createElement("p");
        current.className = "description";
        current.textContent = uiText("Current tab engine ·") + " " + initial.tabEngine;
        body.append(current);
    }
    const warning = document.createElement("p");
    warning.className = "description";
    warning.textContent = uiText("Gribble supports HTTPS and uses extra memory per tab. Each tab has separate temporary cookies. Avoid sensitive sites while testing.");
    body.append(warning);
    warning.hidden = saved !== "gribble";
    engine.addEventListener("change", () => {
        if (confirm("phone-control/gribbleByDefault/" + (engine.value === "gribble"))) saved = engine.value;
        engine.value = saved;
        warning.hidden = saved !== "gribble";
    });

    const mode = document.getElementById("startup-mode");
    const lazy = document.getElementById("lazy-restore-tabs").closest(".card-group");
    const label = lazy.querySelector("label");
    label.firstChild.textContent = uiText("Load restored WebView tabs when selected");
    label.querySelector(".description").textContent =
        uiText("Restore saves regular WebView HTTPS addresses, stacks and split layouts. Visible panes load at launch. No-history tabs stay out of the session.");
    const restore = toggle(lazy.parentElement,"restoreGribble",uiText("Reopen Gribble tabs"),
        uiText("Also save regular Gribble HTTPS addresses. Visible panes load at launch and other Gribble tabs load on selection. Each starts with fresh cookies."));
    const group = restore.closest(".card-group");
    const history = toggle(lazy.parentElement,"restoreGribbleHistory",uiText("Restore Back and Forward"),
        uiText("Save up to 32 regular HTTPS addresses per Gribble tab. Skips form submissions and page contents."));
    const historyGroup = history.closest(".card-group");
    lazy.after(group,historyGroup);
    function syncMode() {
        const hide = mode.value !== "last-session";
        lazy.classList.toggle("hidden",hide);
        group.classList.toggle("hidden",hide);
        historyGroup.classList.toggle("hidden",hide || !restore.checked);
    }
    restore.addEventListener("change",syncMode);
    mode.addEventListener("change",syncMode);
    document.addEventListener("WebUIMessage",event => {
        if (event.detail.name === "loadSettings" && event.detail.data.startup) queueMicrotask(syncMode);
    });
    syncMode();
}
