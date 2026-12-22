
// Settings only. Keep selectors and draft contents in the renderer. The phone
// receives a transient list of captions and replies with one index.
{
    let currentTicket = 0;
    let targets = [];
    function destinations() {
        const entries = [];
        function add(group, label, selector, tab = "appearance") {
            const element = document.querySelector(selector);
            if (!element || element.closest(".hidden, [hidden]:not(.tab-panel)")) return;
            entries.push({ group, label, selector, tab });
        }
        add(uiText("Appearance"), uiText("Dark Reader"), "#force-dark-controls");
        add(uiText("Appearance"), uiText("Background patterns"), "#new-tab-background-enabled");
        add(uiText("Appearance"), uiText("Dashboard widgets"), "#phone-dashboard");
        for (const button of document.querySelectorAll(".tab-button[data-tab]")) {
            const name = button.dataset.tab;
            if (button.hidden || getComputedStyle(button).display === "none") continue;
            add(uiText("Settings"), button.textContent.trim(), "#tab-" + name, name);
        }
        add(uiText("Settings"), uiText("Search settings"), "#settings-search", null);
        add(uiText("Tabs and startup"), uiText("Default browser engine · Gribble or WebView"), "#phone-engine", "tabs");
        add(uiText("Tabs and startup"), uiText("Show tab stacks · Second row, inline accordion or compact"), "#tab-stack-presentation", "tabs");
        for (const widget of document.querySelectorAll(".phone-widget"))
            add(uiText("Dashboard widgets"), widget.querySelector("label").textContent, "#" + widget.id);
        add(uiText("Advanced"), uiText("Gribble DNS · System, custom UDP, TLS and DNSSEC"), "#dns-upstream", "advanced");
        add(uiText("Tabs and startup"), uiText("When Gribble starts · Restore previous session, tiled panes and Back and Forward history"), "#startup-mode", "tabs");
        for (const [section,label] of [
            ["exceptions",uiText("Site exceptions · Export trusted hostnames")],
            ["lists",uiText("Filter lists · Manage subscriptions")],
            ["filters",uiText("My filters · Import and export custom filters")],
            ["advanced",uiText("Dynamic rules · Import and export")],
            ["log",uiText("Request log")]
        ]) {
            entries.push({ group:uiText("Content blocking"), label, selector:"#blocking-panel-" + section,
                tab:"blocking", section });
        }
        add(uiText("Search"), uiText("Export custom search engines"), "#search-export", "search");
        add(uiText("Appearance"), uiText("Browser colors"), "#color-theme");
        add(uiText("Appearance"), uiText("Default website size"), "#default-zoom-level");
        add(uiText("Appearance"), uiText("Website size overrides"), "#zoom-settings");
        add(uiText("Dark Reader"), uiText("Site overrides"), "#force-dark-settings");
        add(uiText("Dark Reader"), uiText("Test a site rule · URL, preset or profile"), "#force-dark-site-evaluation");
        add(uiText("Appearance"), uiText("Bookmarks bar"), "#show-bookmarks-bar");
        add(uiText("Background"), uiText("Pattern and ink color"), "#new-tab-background-pattern");
        add(uiText("Background"), uiText("Live pattern preview"), "#phone-pattern-preview");
        add(uiText("Background"), uiText("Intensity and size"), "#new-tab-background-intensity");
        add(uiText("Background"), uiText("Advanced pattern controls"), "#new-tab-background-advanced-controls");
        const picker = document.getElementById("new-tab-background-pattern");
        const pattern = picker.selectedOptions[0]?.textContent;
        for (const option of picker.options) {
            if (option.value === "none") continue;
            entries.push({ group: uiText("Background preview"), label: option.textContent.trim(),
                selector: "#phone-pattern-preview", tab: "appearance", preview: option.value });
        }
        for (const row of document.querySelectorAll(".new-tab-background-control-row")) {
            const label = row.querySelector("label");
            if (label && row.id) add(pattern ? uiText("Background ·") + " " + pattern : uiText("Background"), label.firstChild.textContent.trim(), "#" + CSS.escape(row.id));
        }
        add(uiText("Dark Reader"), uiText("This site"), "#force-dark-site-context");
        add(uiText("Dark Reader"), uiText("Current schedule and automation"), "#phone-schedule-status");
        add(uiText("Dark Reader"), uiText("Site fixes, import and export"), ".force-dark-actions");
        add(uiText("Dark Reader"), uiText("Named presets"), "#force-dark-preset-name");
        add(uiText("Dark Reader"), uiText("Site profiles"), "#force-dark-profile-url");
        add(uiText("Dark Reader"), uiText("Custom CSS"), "#force-dark-custom-css");
        add(uiText("Dark Reader"), uiText("Developer fixes"), "#force-dark-developer-fixes");
        for (const field of [...themeFields, ...siteFields, ...automationFields])
            add(uiText("Dark Reader"), field.label, '[data-force-dark-path="' + field.path + '"]');
        for (const label of document.querySelectorAll(".tab-panel .card-group > label[for]")) {
            const id = label.htmlFor;
            if (!phoneStaticControls.has(id) && !id.startsWith("phone-")) continue;
            const tab = label.closest(".tab-panel").id.slice(4);
            const section = entries.find(e => e.tab === tab && e.group === uiText("Settings"));
            const selector = "#" + CSS.escape(id);
            if (!section || entries.some(e => e.selector === selector)) continue;
            const control = document.getElementById(id);
            if (!control || control.disabled || control.type === "hidden" || control.closest("dialog, #force-dark-controls")) continue;
            let hidden = false;
            for (let parent = label; parent && !parent.matches(".tab-panel"); parent = parent.parentElement)
                if (parent.hidden || parent.style.display === "none" || parent.classList.contains("hidden")) hidden = true;
            if (hidden) continue;
            const title = Array.from(label.childNodes).filter(n => n.nodeType === Node.TEXT_NODE)
                .map(n => n.textContent).join(" ").replace(/\s+/g," ").trim();
            if (title && title.length <= 160) add(section.label, title, selector, tab);
        }
        return entries;
    }

    window.addEventListener("phoneSettingsJump", event => {
        const [index, ticket] = event.detail;
        // The last navigation index is reserved for the native Apply button.
        if (index === 511) {
            checkAndroidDraft().then(result => confirm("phone-apply/" + ticket + "/" + result),
                () => confirm("phone-apply/" + ticket + "/busy"));
            return;
        }
        if (index === -1) {
            if (document.querySelector("dialog[open]")) {
                confirm("finder-busy/" + ticket);
                return;
            }
            targets = destinations().slice(0, 511);
            currentTicket = ticket;
            confirm("finder/" + ticket + "/" + JSON.stringify(targets.map(t => [t.group, t.label])));
            return;
        }
        if (ticket !== currentTicket || !targets[index]) return;
        const { tab, selector, preview, section } = targets[index];
        targets = [];
        if (tab) document.getElementById("tab-button-" + tab).click();
        if (section) document.getElementById("blocking-tab-" + section).click();
        const target = document.querySelector(selector);
        if (!target) return;
        if (preview) target.dispatchEvent(new CustomEvent("previewPattern", { detail: preview }));
        const row = target.closest(".force-dark-profile-editor, .new-tab-background-control-row, .card-group.inline-container, .card-group.control-row") || target;
        const advanced = row.closest("#new-tab-background-advanced-controls");
        if (advanced && !advanced.open) advanced.dataset.phoneReveal = "true";
        for (let item = row; item; item = item.parentElement)
            if (item.localName === "details") item.open = true;
        requestAnimationFrame(() => requestAnimationFrame(() => {
            row.classList.add("phone-jump-target");
            row.scrollIntoView({ block: "start", inline: "nearest" });

            setTimeout(() => row.classList.remove("phone-jump-target"), 1800);
        }));
    });
}
