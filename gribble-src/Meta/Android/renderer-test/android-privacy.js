
// Do not offer the editor profile's passkeys, service jobs or disk usage.
{
    const hide = node => node.style.setProperty("display", "none", "important");
    const passkeys = passkeysShow.closest(".card").previousElementSibling;
    hide(passkeys);
    hide(passkeysShow.closest(".card"));
    hide(browsingDataTotalSize);
    hide(clearBrowsingDataCachedFilesSize);
    hide(clearBrowsingDataSiteDataSize);
    document.querySelector('label[for="global-privacy-control-toggle"] .description').textContent =
        uiText("Ask sites not to sell or share your data. Reload open pages. Older WebViews may send the header only on direct address loads.");
    document.querySelector('label[for="clear-browsing-data-history"] .description').textContent =
        uiText("Includes recently closed tabs and the blocking log. Open tabs stay open.");
    document.querySelector('label[for="clear-browsing-data-download-history"] .description').textContent =
        uiText("Files stay on your device. Undated records require All time.");
    const queue = document.createElement("p");
    queue.className = "description";
    queue.setAttribute("role", "status");
    browsingDataSettings.closest(".card-body").append(queue);
    const clear = document.createElement("button");
    clear.className = "secondary-button";
    clear.textContent = uiText("Cancel review");
    clear.hidden = true;
    clear.addEventListener("click", () => {
        if (confirm("review-data/cancel")) {
            clear.hidden = true;
            queue.textContent = "";
        }
    });
    queue.after(clear);
    const options = [clearBrowsingDataHistory, clearBrowsingDataDownloadHistory, clearBrowsingDataSiteData, clearBrowsingDataCachedFiles];
    for (const control of options) control.checked = control === clearBrowsingDataHistory;
    const note = document.createElement("p");
    note.className = "description";
    clearBrowsingDataRemoveData.parentElement.before(note);
    clearBrowsingDataRemoveData.textContent = uiText("Review after Apply");
    function describeRange() {
        note.textContent = (clearBrowsingDataTimeRange.value === "all"
            ? uiText("Site data and cache include WebView and open Gribble tabs.")
            : uiText("Site data and cache cover open Gribble tabs only. Choose All time to include WebView."))
            + " " + uiText("Tap Apply to review in Android before clearing.");
        setRemoveDataEnabledState();
    }
    clearBrowsingDataTimeRange.addEventListener("change", () => {
        // A change to All time must not silently add WebView to a selection.
        clearBrowsingDataSiteData.checked = clearBrowsingDataCachedFiles.checked = false;
        describeRange();
    });
    describeRange();
    clearBrowsingDataRemoveData.addEventListener("click", event => {
        event.stopImmediatePropagation();
        event.preventDefault();
        const bits = options.map(input => input.checked ? "1" : "0").join("");
        if (confirm("review-data/" + clearBrowsingDataTimeRange.value + "/" + bits)) {
            queue.textContent = uiText("Tap Apply to review your selection. Nothing has been removed.");
            clear.hidden = false;
            browsingDataSettingsDialog.close();
        }
    }, true);
}
