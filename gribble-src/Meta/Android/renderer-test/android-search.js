
// Android exports the committed catalog through the document picker after Apply.
searchExport.removeEventListener("click", exportCustomSearchEngines);
searchDialog.querySelector(".search-workbench-heading .description").textContent =
    uiText("Export saves custom engines, including hidden ones, to a JSON file. Built-in engines are excluded.");
const backupCaption = uiText("Export after Apply");
searchExport.textContent = backupCaption;
searchExport.addEventListener("click", () => {
    const cancel = searchExport.getAttribute("aria-pressed") === "true";
    if (confirm((cancel ? "cancel-panel/" : "open-panel/") + "search-export"))
        document.dispatchEvent(new CustomEvent("androidPanelChanged", { detail: cancel ? "" : "search-export" }));
});
document.addEventListener("androidPanelChanged", event => {
    const selected = event.detail === "search-export";
    searchExport.setAttribute("aria-pressed", String(selected));
    searchExport.textContent = selected ? uiText("Cancel export") : backupCaption;
});
const engineForm = document.getElementById("search-engine-edit-form");
engineForm.phoneReview = review => {
    if (customEngineEditPending || customEngineResetPending || engineRemovalPendingId !== null || orderRefreshPending)
        return "busy";
    if (!searchDraftDirty) return "ready";
    return review(engineForm, uiText("Save or discard the search engine edit before applying settings."),
        () => searchCustomCancel.click(), "search");
};
function clearSearchReview() {
    const notice = document.getElementById("phone-draft-review");
    if (!searchDraftDirty && notice?.phoneTarget === engineForm) notice.remove();
}
document.addEventListener("WebUIMessage", clearSearchReview);
searchDialog.addEventListener("click", clearSearchReview);
