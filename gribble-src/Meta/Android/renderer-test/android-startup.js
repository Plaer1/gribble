// Only DesktopSettingsActivity starts this gate. The standard desktop modules
// issue the initial reads on WebUILoaded and still own their response handlers.
function waitForPhoneSettings() {
    const pending = new Map([
        ["loadFeatures", "loadFeatures"],
        ["loadSettings", "loadCurrentSettings"],
        ["loadEngines", "loadAvailableEngines"],
    ]);
    const panels = document.querySelectorAll("body > nav, body > main");
    for (const panel of panels) panel.inert = true;
    let notice;
    const timers = [];
    function retry() {
        if (!globalThis.ladybird?.sendMessage) return;
        for (const request of pending.values()) ladybird.sendMessage(request, {});
    }
    function delayed() {
        notice = document.createElement("div");
        notice.className = "phone-settings-delay";
        notice.setAttribute("role", "status");
        notice.textContent = uiText("Still waiting for Gribble settings.") + " ";
        const button = document.createElement("button");
        button.type = "button";
        button.className = "secondary-button";
        button.textContent = uiText("Try again");
        button.onclick = retry;
        notice.append(button);
        document.body.append(notice);
    }
    function cleanup() {
        for (const timer of timers) clearTimeout(timer);
        document.removeEventListener("WebUIMessage", receive);
        window.removeEventListener("pagehide", cleanup);
        notice?.remove();
    }
    function receive(event) {
        const { name, data } = event.detail;
        // Settings broadcasts can carry just one changed section.
        if (name === "loadSettings" && !(data?.appearance && data.content && data.tabs)) return;
        if (!pending.delete(name) || pending.size) return;
        cleanup();
        // Finish the other modules' listeners and queued DOM updates first.
        setTimeout(() => {
            for (const panel of panels) panel.inert = false;
            confirm("phone-settings-loaded");
        }, 0);
    }
    document.addEventListener("WebUIMessage", receive);
    window.addEventListener("pagehide", cleanup);
    timers.push(setTimeout(retry, 1500), setTimeout(retry, 4500), setTimeout(delayed, 5000));
}
