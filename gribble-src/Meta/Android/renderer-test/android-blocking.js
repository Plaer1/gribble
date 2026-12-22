
// The private editor shares flags with Android. Downloads and live request
// history belong to the browser process and never enter this profile.
{
    const hide = node => node.style.setProperty("display", "none", "important");
    const find = selector => document.querySelector(selector);
    hide(find("#blocking-auto-list-updates").parentElement);
    find("#content-blocker-disabled-sites-section .list-heading span").textContent = uiText("Off for these exact hosts · Add subdomains separately");
    for (const id of ["blocker-csp-reports", "blocker-prefetching"])
        find('label[for="' + id + '"]').append(" (Gribble renderer only)");
    find('label[for="blocker-website-scripts"]').textContent = uiText("Block external scripts on page reload");
    find('label[for="blocker-use-cosmetic-filters"] .description').textContent = uiText("Hide matching elements as pages change. Regular WebView tabs need JavaScript enabled.");
    for (const node of document.querySelectorAll(
        "#blocking-panel-lists .list-heading, #blocking-auto-list-updates-status, #content-blocking-procedural-status, " +
        "#import-local-content-blocker-list, #temporary-dynamic-content-blocking-rules"))
        hide(node);
    for (const [panel, key, caption, description] of [
        ["lists","filter-lists",uiText("Manage lists after Apply"),uiText("Choose installed lists here. Add, remove or update subscriptions in Android.")],
        ["log","blocking-log",uiText("Open log after Apply"),uiText("Review WebView and Gribble requests or change logging. No-history tabs are excluded.")]
    ]) {
        const intro = find("#blocking-panel-" + panel + " h2").nextElementSibling;
        intro.textContent = description;
        const button = document.createElement("button");
        button.className = "secondary-button";
        button.id = "android-" + key;
        button.textContent = caption;
        intro.after(button);
    }
    hide(find("#content-blocking-log-panel"));
    const temporary = find("#temporary-dynamic-content-blocking-rules");
    hide(temporary.previousElementSibling);
    temporary.previousElementSibling.previousElementSibling.textContent = uiText("Save changes here, then tap Apply to use these rules in normal and private tabs.");
    find('label[for="custom-content-blocker-filters"]').textContent = uiText("One rule per line, up to 65,536 characters. Save changes here, then tap Apply.");
    customFilters.maxLength = 65536;
    find("#blocking-list-category option[value=added]").remove();
    hide(find("#blocking-list-source").parentElement);

    // Filter before the desktop handler creates rows. Built-in rows use
    // its regular toggle without offering to delete the underlying files.
    document.addEventListener("WebUIMessage", event => {
        if (event.detail.name !== "loadSettings") return;
        const data = event.detail.data;
        if (!data.contentBlockerLists) return;
        data.contentBlockerLists = data.contentBlockerLists
            .filter(row => row.identifier.startsWith("android-"))
            .map(row => ({ ...row, builtIn: true, catalogSources: ["Android"], description: "" }));
    }, true);
}

// The native Apply button is outside this document. Review the editor's
// actual saved values, including edits made while a prior save was in flight.
{
    const root = document.getElementById("tab-blocking");
    const fields = [
        [customFilters, "filters", () => savedCustomFilters, uiText("Save your custom filters or discard the edit.")],
        [dynamicRules, "advanced", () => savedDynamicRules, uiText("Save your dynamic rules or discard the edit.")],
        [siteExceptionHostname, "exceptions", () => "", uiText("Add this hostname or discard the edit.")]
    ];
    const normalized = text => (text ?? "").replace(/\r\n?/g, "\n");
    let pendingDynamic = null;
    saveDynamicRules.addEventListener("click", () => {
        if (new TextEncoder().encode(dynamicRules.value).byteLength > maximumDynamicRulesSize) return;
        pendingDynamic = nextDynamicRulesRequestId - 1;
        saveDynamicRules.disabled = true;
    });
    function clearNotice() {
        const notice = document.getElementById("phone-draft-review");
        if (!notice) return;
        const entry = fields.find(([input]) => input === notice.phoneTarget);
        if (entry && entry[0].value === normalized(entry[2]())) notice.remove();
    }
    document.addEventListener("WebUIMessage", event => {
        if (event.detail.name === "dynamicContentBlockingRulesResult" &&
            event.detail.data?.requestId === pendingDynamic) {
            pendingDynamic = null;
            saveDynamicRules.disabled = false;
        }
        clearNotice();
    });
    root.addEventListener("input",clearNotice);
    root.addEventListener("click",clearNotice);
    root.phoneReview = review => {
        if (pendingCustomFiltersRequest || pendingDynamic !== null) return "busy";
        for (const [input,section,saved,message] of fields) {
            if (input.value === normalized(saved())) continue;
            activateBlockingPanel(section);
            return review(input,message,() => {
                input.value = saved();
                if (input === siteExceptionHostname) siteExceptionStatus.textContent = "";
                else (input === customFilters ? customFiltersStatus : dynamicRulesStatus).textContent = "";
            },"blocking");
        }
        return "ready";
    };
    document.querySelector("#blocking-panel-advanced .blocking-panel-intro").textContent =
        uiText("Dynamic rules apply to both regular and no-history tabs.");
}
