
// One staged layout per editor. The dashboard contents never enter this page.
function installDashboard(initial, card, row, toggle, openPanel) {
    const host = card("appearance", uiText("Dashboard widgets"));
    host.id = "phone-dashboard";
    const { layout, defaults, titles } = initial.dashboard;
    const decode = text => text.split(",").map(item => ({
        key: item.slice(0,-2), visible: item.at(-2) === "1", full: item.at(-1) === "1",
    }));
    let slots = decode(layout);
    const note = document.createElement("p");
    note.className = "description";
    note.textContent = uiText("Choose what appears on the New Tab dashboard. Phones use one column. On wider screens, half-width widgets share two columns.");
    host.append(note);

    // Reuse the desktop Search control and its save handler in both sections.
    const original = document.getElementById("search-dashboard-field");
    const search = document.createElement("input");
    search.type = "checkbox";
    search.setAttribute("switch", "");
    row(host,"dashboard-search",uiText("Dashboard search"),null,search);
    const syncSearch = () => { search.checked = original.checked; };
    syncSearch();
    original.addEventListener("change",syncSearch);
    document.addEventListener("WebUIMessage", event => {
        if (["loadSettings","loadEngines"].includes(event.detail.name)) queueMicrotask(syncSearch);
    });
    search.addEventListener("change", () => {
        original.checked = search.checked;
        original.dispatchEvent(new Event("change", { bubbles:true }));
    });
    toggle(host,"dashboardFavorites",uiText("Show favorites"),uiText("Favorites appear above the widgets when you have saved links."));

    const list = document.createElement("div");
    list.className = "phone-widget-list";
    const status = document.createElement("p");
    status.className = "description";
    status.setAttribute("role","status");
    host.append(status,list);
    function stage(next, moved) {
        const encoded = next.map(s => s.key + Number(s.visible) + Number(s.full)).join(",");
        const saved = confirm("phone-control/widgets/" + encoded);
        if (saved) slots = next;
        render();
        if (!saved) status.textContent = uiText("Unable to update this layout. Try again.");
        if (saved && moved) {
            const index = slots.findIndex(s => s.key === moved);
            status.textContent = uiText("%1 moved to position %2.", titles[moved], index + 1);
            document.getElementById("phone-widget-" + moved).scrollIntoView({ block:"nearest" });
        }
    }
    function button(label, text, action) {
        const control = document.createElement("button");
        control.type = "button";
        control.className = "secondary-button";
        control.setAttribute("aria-label",label);
        control.textContent = text;
        control.addEventListener("click",action);
        return control;
    }
    function render() {
        const count = slots.filter(s => s.visible).length;
        status.textContent = uiText("%1 of %2 widgets shown", count, slots.length);
        list.replaceChildren();
        slots.forEach((slot,index) => {
            const name = titles[slot.key];
            const item = document.createElement("div");
            item.className = "phone-widget";
            item.id = "phone-widget-" + slot.key;
            const heading = document.createElement("label");
            heading.textContent = name;
            const visible = document.createElement("input");
            visible.type = "checkbox";
            visible.setAttribute("switch","");
            visible.checked = slot.visible;
            visible.id = heading.htmlFor = "widget-visible-" + slot.key;
            function update(patch) {
                stage(slots.map(s => s === slot ? { ...s, ...patch } : s));
            }
            visible.addEventListener("change", () => update({ visible:visible.checked }));
            const width = document.createElement("select");
            width.setAttribute("aria-label",uiText("%1 width", name));
            width.add(new Option(uiText("Half width"),"half"));
            width.add(new Option(uiText("Full width"),"full"));
            width.value = slot.full ? "full" : "half";
            width.disabled = !slot.visible;
            width.addEventListener("change", () => update({ full:width.value === "full" }));
            const moves = document.createElement("div");
            for (const [delta, glyph] of [[-1,"↑"], [1,"↓"]]) {
                const target = index + delta;
                const move = button(delta < 0 ? uiText("Move %1 up", name) : uiText("Move %1 down", name),glyph, () => {
                    const next = slots.slice();
                    next.splice(index,1);
                    next.splice(target,0,slot);
                    stage(next,slot.key);
                });
                move.disabled = target < 0 || target >= slots.length;
                moves.append(move);
            }
            item.append(heading,visible,width,moves);
            list.append(item);
        });
    }
    render();
    const privacy = document.createElement("p");
    privacy.className = "description";
    privacy.textContent = uiText("No-history tabs hide weather and keep separate notes until the last one closes. Reset only changes widget order, visibility and width.");
    host.append(privacy,button(uiText("Reset widgets"),uiText("Reset widgets"),() => stage(decode(defaults))));
    openPanel(host,"favorites",uiText("Manage favorites"),uiText("Choose a folder or edit custom links in Android."));
    openPanel(host,"dashboard-files",uiText("Dashboard files"),uiText("Review an import or export your dashboard in Android."));
}
