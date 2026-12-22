
// Isolated Hub only. Drop the complete settings replies until manual recovery.
let droppedReads = 0;
function holdSnapshot(event) {
    if (event.detail.name === "loadSettings" && event.detail.data?.appearance) {
        ++droppedReads;
        event.stopImmediatePropagation();
    }
}
document.addEventListener("WebUIMessage", holdSnapshot, true);
let attempted = false;
function confirm(message) {
    if (message !== "phone-settings-loaded") return false;
    if (!attempted || document.querySelector("main").inert || document.querySelector(".phone-settings-delay"))
        throw Error("Editor unlocked incorrectly");
    const home = document.getElementById("show-home-button");
    if (home.checked) throw Error("Unexpected home button state");
    document.addEventListener("WebUIMessage", function verify(event) {
        if (event.detail.name !== "loadSettings" || !event.detail.data?.appearance?.showHomeButton) return;
        document.removeEventListener("WebUIMessage", verify);
        alert("GRIBBLE-CHECK pass");
    });
    home.click();
    return true;
}
waitForPhoneSettings();
setTimeout(() => {
    const button = document.querySelector(".phone-settings-delay button");
    if (!button || !document.querySelector("main").inert || droppedReads < 3 || !button.getBoundingClientRect().width)
        return alert("GRIBBLE-CHECK missing recovery button or attempts " + droppedReads);
    attempted = true;
    document.removeEventListener("WebUIMessage", holdSnapshot, true);
    button.click();
}, 5800);
