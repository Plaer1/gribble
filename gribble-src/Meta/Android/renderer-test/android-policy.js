// Android settings only. A trial address is never the target of site edits or exports.
const policyPanel = document.getElementById("force-dark-site-evaluation");
const policyResult = document.getElementById("force-dark-site-evaluation-result");
policyPanel.hidden = false;
policyPanel.querySelector("h4").textContent = uiText("Test a site rule");
policyPanel.querySelector(".description").textContent =
    uiText("Check a site or path locally without visiting it. The page’s own dark theme can still affect the result.");
const policyTools = document.createElement("div");
policyTools.id = "phone-policy-tools";
policyTools.innerHTML = `
    <label for="phone-policy-url"></label>
    <input type="url" id="phone-policy-url" placeholder="https://example.org/news" autocomplete="off" spellcheck="false" maxlength="2048">
    <button type="button" class="secondary-button" id="phone-policy-reset"></button>
    <button type="button" class="primary-button" id="phone-policy-check"></button>`;
policyResult.before(policyTools);
policyResult.setAttribute("role","status");
const policyInput = policyTools.querySelector("input");
const policyReset = policyTools.querySelector("#phone-policy-reset");
const policyCheck = policyTools.querySelector("#phone-policy-check");
policyTools.querySelector("label").textContent = uiText("HTTPS address");
policyCheck.textContent = uiText("Check rule");
let policyURL = siteContext;
policyInput.value = siteContext;
policyReset.textContent = siteContext ? uiText("Current site") : uiText("Clear");

function clearPolicy(message = "") {
    lastSiteRequest = "";
    policyResult.textContent = message;
}
function evaluateCurrentSite() {
    if (!policyURL) return;
    clearPolicy(uiText("Checking rule…"));
    if (pendingOptionRequests.size) return;
    lastSiteRequest = nextRequestId("site-policy");
    ladybird.sendMessage("evaluateForceDarkSite", {
        requestId:lastSiteRequest, url:policyURL, topURL:policyURL, isTopFrame:true
    });
}

policyInput.oninput = () => {
    policyURL = "";
    clearPolicy();
};
policyInput.onkeydown = event => {
    if (event.key === "Enter") {
        event.preventDefault();
        policyCheck.click();
    }
};
policyReset.onclick = () => {
    policyInput.value = policyURL = siteContext;
    clearPolicy();
    evaluateCurrentSite();
};
policyCheck.onclick = () => {
    const text = policyInput.value.trim();
    policyURL = "";
    try {
        const parsed = new URL(text);
        if (!/^https:\/\//i.test(text) || parsed.protocol !== "https:" || !parsed.hostname ||
            parsed.username || parsed.password || /[?#]/.test(text) || parsed.href.length > 2048)
            throw Error();
        policyURL = parsed.href;
    } catch {
        clearPolicy(uiText("Enter an HTTPS address without a login, query or fragment."));
        return;
    }
    policyInput.value = policyURL;
    policyInput.blur();
    evaluateCurrentSite();
};

// A failed save also needs a new evaluation of the restored options.
document.addEventListener("WebUIMessage", event => {
    if (event.detail.name === "forceDarkOptionsResult" && pendingOptionRequests.has(event.detail.data?.requestId))
        queueMicrotask(() => { if (!pendingOptionRequests.size && !lastSiteRequest) evaluateCurrentSite(); });
});
function renderSitePolicy(result) {
    if (!result.ok) {
        clearPolicy(result.error || uiText("Unable to check this address."));
        return;
    }
    const source = result.themeSource;
    const title = document.createElement("strong");
    const detail = document.createElement("div");
    const engines = { dynamicTheme:uiText("Dynamic"), staticTheme:uiText("Static"), cssFilter:uiText("CSS filter"), svgFilter:uiText("SVG filter") };
    const state = result.enabled ? uiText("Recoloring on") : uiText("Recoloring off");
    const reasons = {
        "default":uiText("Default settings"), "explicit-host-choice":uiText("Manual site choice"),
        "automation":uiText("Schedule"), "enabled-for-site":uiText("Enabled sites"), "disabled-for-site":uiText("Disabled sites"),
        "site-already-dark":uiText("Known dark site"), "native-dark-theme-detected":uiText("Site’s own dark theme"),
        "pdf-disabled":uiText("PDF recoloring off"), "protected-page":uiText("Protected page")
    };
    detail.textContent = [state, reasons[result.reason] || result.reason?.replace(/-/g," "),
        engines[result.theme?.engine], result.theme?.mode === 0 ? uiText("Light") : uiText("Dark")].filter(Boolean).join(" · ");
    policyResult.replaceChildren(title,detail);
    title.textContent = source?.group === "theme" ? uiText("Main theme") : uiText("Site policy");
    if (!["presets","customThemes"].includes(source?.group)) return;
    const preset = source.group === "presets";
    const row = VALIDATED_OPTIONS[source.group]?.[source.index];
    const pattern = (preset ? row?.urls : row?.url)?.[source.pattern];
    if (!pattern) return;
    title.textContent = preset ? uiText("Preset ·") + " " + row.name : uiText("Site profile") + " " + (source.index + 1);
    const match = document.createElement("div");
    match.textContent = uiText("Matched pattern ·") + " " + pattern;
    const jump = document.createElement("button");
    jump.type = "button";
    jump.className = "secondary-button";
    jump.textContent = preset ? uiText("Show preset") : uiText("Show site profile");
    jump.onclick = () => {
        const list = preset ? presetsList : profilesList;
        const target = list.children[source.index];
        if (!target || pendingOptionRequests.size || row !== VALIDATED_OPTIONS[source.group]?.[source.index]) {
            evaluateCurrentSite();
            return;
        }
        list.revealTheme(target);
        target.tabIndex = -1;
        target.focus();
        target.scrollIntoView({block:"center"});
    };
    policyResult.append(match,jump);
}
