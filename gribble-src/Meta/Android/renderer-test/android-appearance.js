
// Browser-only settings. Android has no title-bar placement or hover toolbar.
{
    for (const id of ["mac-window-control-style", "mac-window-controls-on-left", "reset-window-controls",
        "show-menu-bar", "show-sidebar-button", "use-client-side-window-decorations", "bookmarks-bar-only-on-new-tab"])
        document.getElementById(id).closest(".card-group").style.setProperty("display", "none", "important");
    document.querySelector('#show-bookmarks-bar option[value="onHover"]').remove();
    document.querySelector('label[for="show-status-bar"]').textContent = uiText("Show loading progress");
    document.querySelector('label[for="brand-band-below-tabs"]').textContent = uiText("Show Gribble color bar");
    document.querySelector('label[for="low-motion"]').textContent = uiText("Pause background animation");
    const sizeLabel = document.querySelector('label[for="default-zoom-level"]');
    sizeLabel.textContent = uiText("Default website size");
    const explanation = document.createElement("p");
    explanation.className = "description";
    explanation.textContent = uiText("Regular tabs resize text. The Gribble tab zooms the entire page.");
    sizeLabel.append(explanation);
    const zoom = document.querySelector("#default-zoom-level");
    document.addEventListener("WebUIMessage", event => {
        if (event.detail.name !== "loadSettings") return;
        const value = event.detail.data.content?.defaultZoomLevelFactor;
        if (value == null) return;
        zoom.replaceChildren();
        const percent = Math.round(value * 100);
        for (let size = 50; size <= 300; ++size)
            if (size % 5 === 0 || size === percent)
                zoom.add(new Option(size + "%", String(size / 100)));
        zoom.value = String(percent / 100);
    });
}

for (const option of browserUIFontSize.options)
    if (option.value) option.textContent = option.value + " sp";
