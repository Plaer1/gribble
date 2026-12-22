
// The Android permission broker accepts saved choices for HTTPS origins only.
{
    const find = selector => document.querySelector(selector);
    find("#notifications-policy").closest(".card-group").style.setProperty("display", "none", "important");
    find('label[for="geolocation-policy"] .description').textContent = uiText("Sites can ask for approximate location.");
    find('label[for="autoplay-policy"] .description').textContent =
        uiText("Reload after changing autoplay. Gribble uses its own playback policy. In regular tabs, blocking muted video requires JavaScript and WebView document-start support.");
    const note = document.createElement("p");
    note.className = "description";
    note.textContent = uiText("Turn off a permission to block future requests on all sites. Android still checks device permissions. Close active tabs to end access.");
    find("#tab-permissions .card-body").append(note);

    function checkOrigin(event) {
        if (event.type === "keydown" && event.key !== "Enter") return;
        const input = siteSettingsInput.value.trim();
        const url = URL.parse(input.includes("://") ? input : "https://" + input);
        if (!url || url.protocol !== "https:" || url.username || url.password || url.port === "0" ||
            !input || input.startsWith("/") || input.includes("\\") || input.includes("@")) {
            event.stopImmediatePropagation();
            event.preventDefault();
            siteSettingsInput.setCustomValidity(uiText("Enter an HTTPS website, such as https://example.com."));
            siteSettingsInput.reportValidity();
            return;
        }
        siteSettingsInput.value = url.origin;
    }
    siteSettingsAdd.addEventListener("click", checkOrigin, true);
    siteSettingsInput.addEventListener("keydown", checkOrigin, true);
}

// The headless editor has no location service. Requests on real pages go
// through Android's approximate location broker after Apply.
document.addEventListener("WebUIMessage", event => {
    if (event.detail.name === "loadFeatures")
        document.querySelector("#geolocation-policy").disabled = false;
});
siteSettingsList.before(siteSettingsInput.closest(".dialog-controls"));
siteSettings.querySelector(".dialog-body > label").textContent = uiText("HTTPS site exceptions");
