// Only the private desktop editor handles these synchronous yes/no messages.
// Its network manager remains disabled regardless of the phone preferences.
const master = document.querySelector("#allow-services-network-access");
const lists = document.querySelector("#filter-list-updates");
const dark = document.querySelector("#update-checks");
document.querySelector('label[for="update-checks"]').firstChild.textContent = uiText("Dark Reader compatibility updates");
document.querySelector("#update-checks-description").textContent = uiText("Check GitHub at the interval set in Dark Reader.");
master.closest(".card").previousElementSibling.textContent =
    uiText("Allow dashboard weather, filter updates and Dark Reader checks. Manual updates remain available when paused.");
document.querySelector('label[for="filter-list-updates"] .description').textContent =
    uiText("Check enabled subscriptions when Gribble starts, at most once a day.");

function render() {
    dark.disabled = !master.checked;
    lists.disabled = !master.checked;
    document.dispatchEvent(new Event("phoneServicesChanged"));
    document.querySelector("#services-paused-note").classList.toggle("hidden", master.checked);
}
function stage() {
    confirm("phone-services/" + Number(master.checked) + Number(lists.checked) + Number(dark.checked));
    render();
}
master.addEventListener("change", stage);
lists.addEventListener("change", stage);
dark.addEventListener("change", stage);
document.addEventListener("WebUILoaded", () => {
    dark.checked = confirm("phone-services/dark");
    master.checked = confirm("phone-services/enabled");
    lists.checked = confirm("phone-services/lists");
    render();
});
