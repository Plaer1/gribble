
async function checkPolicySource() {
    function check(condition,label) { if (!condition) throw Error(label); }
    async function wait(label) {
        for (let i=0; i<120; ++i) {
            if (policyResult.textContent.includes(label)) return;
            await new Promise(resolve => setTimeout(resolve,75));
        }
        throw Error(label + " · " + policyResult.textContent.slice(0,100));
    }
    function enter(url) {
        policyInput.value=url;
        policyInput.dispatchEvent(new Event("input",{bubbles:true}));
        policyCheck.click();
    }
    await wait("Preset · Forest");
    const origin = document.getElementById("force-dark-site-summary");
    check(policyPanel.querySelector(".description").textContent.includes("without visiting"),"scope");
    check(origin.textContent==="https://example.com","origin");
    const filter = document.getElementById("phone-filter-profiles");
    filter.value="no-such-row";
    filter.dispatchEvent(new Event("input",{bubbles:true}));
    check(profilesList.children[1].hidden,"filtered");
    enter("https://example.com/docs/trial-only");
    await wait("Site profile 2");
    check(policyResult.textContent.includes("example.com/docs"),"matched pattern");
    policyPanel.scrollIntoView({block:"center"});
    alert("GRIBBLE-CHECK draft");
    await new Promise(resolve=>setTimeout(resolve,1800));
    check(policyPanel.scrollWidth<=policyPanel.clientWidth+1,"overflow");
    policyResult.querySelector("button").click();
    check(!profilesList.children[1].hidden && document.activeElement===profilesList.children[1],"jump");
    check(!hasActiveThemeDraft(),"unexpected draft");
    profilesList.children[1].querySelector(".android-theme-priority button").click();
    await wait("Site profile 1");
    check(policyResult.textContent.includes("example.com/docs"),"reordered pattern");
    enter("https://example.com/docs/trial-only");
    enter("https://unmatched.test/");
    await wait("Main theme");
    check(!policyResult.querySelector("button"),"stale match");
    for (const url of ["http://example.com","https://user@example.com","https://example.com/?a","https://example.com/#a"]) {
        enter(url);
        check(!lastSiteRequest && !policyURL && policyResult.textContent.includes("Enter an HTTPS"),"invalid input");
    }
    policyReset.click();
    await wait("Preset · Forest");
    check(policyInput.value===siteContext && origin.textContent===siteContext,"reset");
    policyResult.querySelector("button").click();
    check(document.activeElement===presetsList.children[0],"preset");
}
checkPolicySource().then(()=>alert("GRIBBLE-CHECK pass"),e=>alert("GRIBBLE-CHECK "+e.message));
