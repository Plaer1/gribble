async function launchFormChecks() {
    const get = id => document.getElementById(id);
    const check = (value,why) => { if (!value) throw Error(why); };
    const wait = async (test,why) => {
        for (let i=0;i<120;i++) {
            if (test()) return;
            await new Promise(done => setTimeout(done,60));
        }
        throw Error(why);
    };
    const mode = get("startup-mode");
    const pages = get("startup-pages");
    const home = get("startup-homepage");
    const newMode = get("new-tab-page-mode");
    const specific = get("specific-new-tab-page-url");
    const notice = () => get("phone-draft-review");
    function change(node,value) {
        node.value = value;
        node.dispatchEvent(new Event("change",{bubbles:true}));
    }
    await wait(() => mode.phoneCommit && VALIDATED_OPTIONS.theme && home.value==="about:newtab","seed");
    change(mode,"specific-pages");
    await new Promise(done=>setTimeout(done,250));
    check(mode.value==="specific-pages" && pages.getBoundingClientRect().width,"empty mode lost");
    check(await checkAndroidDraft()==="review" && notice()?.innerText.includes("at least one"),"missing pages");
    notice().querySelector("button").click();
    check(mode.value==="last-session","discard empty");
    change(newMode,"homepage");
    check(home.getBoundingClientRect().width,"homepage hidden");
    change(home,"https://login@example.org/");
    check(await checkAndroidDraft()==="review","credentials");
    notice().querySelector("button").click();
    check(home.value==="about:newtab","discard home");
    change(mode,"specific-pages");
    change(pages,"about:blank\nfile:///tmp/fixture");
    get("tab-button-appearance").click();
    check(await checkAndroidDraft()==="review" && notice()?.innerText.includes("line 2") && pages.getBoundingClientRect().width,"line number");
    change(pages,"about:newtab\n".repeat(33));
    check(await checkAndroidDraft()==="review" && notice()?.innerText.includes("32"),"list count");
    change(pages,"https://test.invalid/" + "é".repeat(850));
    check(await checkAndroidDraft()==="review","serialized length");
    change(pages,"http://one.invalid\nabout:blank\nabout:newtab\nhttps://two.invalid/read");
    change(newMode,"specific");
    specific.focus();
    specific.value="https://draft.invalid/focused";
    specific.dispatchEvent(new Event("input",{bubbles:true}));
    let refreshed=false;
    document.addEventListener("WebUIMessage",e=>{
        if (e.detail.name==="loadSettings" && e.detail.data.startup) refreshed=true;
    });
    ladybird.sendMessage("loadCurrentSettings");
    await wait(()=>refreshed,"refresh");
    check(specific.value.endsWith("/focused") && pages.value.includes("one.invalid"),"lost draft");
    specific.focus();
    const result=await checkAndroidDraft();
    check(result==="ready","commit "+result+" "+(notice()?.innerText||""));
    check(document.activeElement!==specific,"focus");
}
launchFormChecks().then(()=>alert("GRIBBLE-CHECK pass"),e=>alert("GRIBBLE-CHECK "+e.message));
