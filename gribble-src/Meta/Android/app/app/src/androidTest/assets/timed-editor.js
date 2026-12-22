
// Only the test Hub answers this prompt. No deletion request reaches Android.
let timedRequest;
function confirm(message) {
    if (message.startsWith("review-data/")) {
        timedRequest = message;
        return true;
    }
    if (message !== "phone-settings-loaded") return false;
    const choose = range => {
        clearBrowsingDataTimeRange.value = range;
        clearBrowsingDataTimeRange.dispatchEvent(new Event("change"));
        if (clearBrowsingDataSiteData.checked || clearBrowsingDataCachedFiles.checked)
            throw Error("Storage selection carried across ranges");
    };
    clearBrowsingDataHistory.click();
    choose("lastHour");
    clearBrowsingDataSiteData.click();
    clearBrowsingDataCachedFiles.click();
    choose("all");
    if (!clearBrowsingDataRemoveData.disabled) throw Error("Empty removal enabled");
    choose("last4Hours");
    clearBrowsingDataSiteData.click();
    clearBrowsingDataCachedFiles.click();
    clearBrowsingDataRemoveData.click();
    if (timedRequest === "review-data/last4Hours/0011") alert("GRIBBLE-CHECK pass");
    else alert("Unexpected review " + timedRequest);
    return true;
}
waitForPhoneSettings();
