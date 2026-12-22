// Android has one Apply button. Keep partial text and empty page lists local
// until the whole form is valid, even when another section refreshes settings.
const launchInputs = [
    [startupHomepage, "homepageURL"],
    [startupStartPage, "startPageURL"],
    [specificNewTabPageURL, "specificNewTabPageURL"],
];
let launchSeed;
let awaitingStartup;
let revision = 0;
function showLaunchFields() {
    updateStartupVisibility();
    if (newTabPageMode.value === "homepage")
        startupHomepage.closest(".card-group").classList.remove("hidden");
}
for (const field of [startupMode, newTabPageMode, lazyRestoreTabs, startupPages, ...launchInputs.map(([node]) => node)]) {
    function edited() {
        revision++;
        const notice = document.getElementById("phone-draft-review");
        if (notice?.phoneTarget === field.closest(".card-group")) notice.remove();
    }
    field.addEventListener("input",edited);
    field.addEventListener("change",edited);
}
startupMode.addEventListener("change",showLaunchFields);
newTabPageMode.addEventListener("change",showLaunchFields);

function launchURL(raw) {
    const value = raw.trim();
    if (value === "about:newtab" || value === "about:blank") return value;
    if (!/^https?:\/\//i.test(value) || /[\x00-\x1f\\]/.test(value)) return null;
    try {
        const url = new URL(value.replace(/^http:/i,"https:"));
        if (url.username || url.password || !url.hostname || /%(?![0-9a-f]{2})/i.test(url.href)) return null;
        if (!url.hostname.startsWith("[") && url.hostname.split(".").some(part =>
            part.length > 63 || /[^a-z0-9-]|^-|-$/.test(part))) return null;
        return new TextEncoder().encode(url.href).length <= 4096 ? url.href : null;
    } catch { return null; }
}
function sameStartup(a,b) {
    return a.mode === b.mode && a.newTabPageMode === b.newTabPageMode &&
        a.lazyRestoreTabs === b.lazyRestoreTabs &&
        launchInputs.every(([,key]) => a[key] === b[key]) &&
        JSON.stringify(a.startupURLs) === JSON.stringify(b.startupURLs);
}
document.addEventListener("WebUIMessage", event => {
    const data = event.detail.data;
    if (event.detail.name !== "loadSettings" || !data?.startup) return;
    if (!launchSeed) {
        loadSettings(data);
        launchSeed = data.startup;
        showLaunchFields();
    }
    if (awaitingStartup && sameStartup(data.startup,startupSettings)) awaitingStartup(data.startup);
});

startupMode.phoneCommit = async review => {
    if (!launchSeed || awaitingStartup) return "busy";
    const next = { mode: startupMode.value, lazyRestoreTabs: lazyRestoreTabs.checked,
        newTabPageMode: newTabPageMode.value, startupURLs: [] };
    function problem(field, message, discard) {
        const row = field.closest(".card-group");
        row.classList.remove("hidden");
        return review(row,message,() => { discard(); showLaunchFields(); },"tabs");
    }
    const guidance = uiText("Use an HTTPS address without a login, about:newtab or about:blank. Each address can use up to 4096 bytes.");
    for (const [field,key] of launchInputs) {
        next[key] = launchURL(field.value);
        if (!next[key]) return problem(field,guidance,() => { field.value = launchSeed[key]; });
    }
    const restoreList = () => {
        startupPages.value = launchSeed.startupURLs.join("\n");
        if (!startupPages.value && startupMode.value === "specific-pages") {
            startupMode.value = launchSeed.mode;
            startupMode.dispatchEvent(new Event("change",{bubbles:true}));
        }
    };
    for (const [index,line] of startupPages.value.split("\n").entries()) {
        if (!line.trim()) continue;
        if (next.startupURLs.length === 32) return problem(startupPages,uiText("Choose up to 32 startup pages."),restoreList);
        const url = launchURL(line);
        if (!url) return problem(startupPages,uiText("Check line") + " " + (index+1) + ". " + guidance,restoreList);
        next.startupURLs.push(url);
    }
    if (next.mode === "specific-pages" && !next.startupURLs.length)
        return problem(startupPages,uiText("Enter at least one startup page or choose another startup mode."),restoreList);
    if (sameStartup(next,launchSeed)) return "ready";
    const submitted = revision;
    Object.assign(startupSettings,next);
    return new Promise(resolve => {
        const timer = setTimeout(() => {
            awaitingStartup = null;
            resolve("busy");
        },2200);
        awaitingStartup = saved => {
            clearTimeout(timer);
            awaitingStartup = null;
            launchSeed = saved;
            resolve(revision === submitted ? "ready" : "busy");
        };
        saveStartupSettings();
    });
};
