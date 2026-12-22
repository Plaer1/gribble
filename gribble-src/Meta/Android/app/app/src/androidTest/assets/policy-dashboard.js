
async function dashboardPolicyCheck() {
    for (let i=0; i<120 && !OPTIONS.presets?.length; i++) await new Promise(resolve=>setTimeout(resolve,75));
    if (siteContext || policyInput.value || policyPanel.hidden ||
        !document.getElementById("force-dark-site-context").hidden ||
        !document.getElementById("force-dark-export-css").hidden) throw Error("dashboard context");
    policyInput.value = "https://example.com/docs";
    policyCheck.click();
    for (let i=0; i<120 && !policyResult.textContent.includes("Site profile 2"); i++)
        await new Promise(resolve=>setTimeout(resolve,75));
    if (!policyResult.textContent.includes("Site profile 2")) throw Error("dashboard match");
    policyReset.click();
    if (policyInput.value || policyURL || policyResult.textContent) throw Error("dashboard clear");
}
dashboardPolicyCheck().then(()=>alert("GRIBBLE-CHECK pass"),e=>alert("GRIBBLE-CHECK "+e.message));
