
// Only the browser package uses Android's WebView for ordinary sites.
document.querySelector('label[for="languages-settings"] .description').textContent =
    uiText("Set the order websites should use. Reload open pages. Older WebViews may use device languages outside direct address loads.");
const androidLanguageSummary = document.createElement("p");
androidLanguageSummary.className = "description";
languagesSettings.closest(".card-body").append(androidLanguageSummary);
document.addEventListener("WebUIMessage", event => {
    if (event.detail.name === "loadSettings" && event.detail.data.languages)
        androidLanguageSummary.textContent = LANGUAGES.map(languageDisplayName).join(" → ");
});
document.addEventListener("WebUILoaded", () => {
    for (const option of languagesSelect.options)
        if (option.value) option.textContent += " · " + option.value;
});
