async function checkRuleFiles() {
    const get = id => document.getElementById(id);
    const check = (ok,why) => { if (!ok) throw Error(why); };
    async function wait(test, why) {
        for (let i=0;i<100;i++) {
            if (await test()) return;
            await new Promise(done => setTimeout(done,60));
        }
        throw Error(why);
    }
    const filters = get("custom-content-blocker-filters");
    const rules = get("dynamic-content-blocking-rules");
    await wait(() => get("tab-blocking").phoneReview && VALIDATED_OPTIONS.theme && filters.value.includes("first.invalid"),"seed");
    get("tab-button-blocking").click();
    get("blocking-tab-filters").click();
    const group = get("save-custom-content-blocker-filters").parentElement;
    check(group.scrollWidth <= group.clientWidth + 1, "action overflow");
    check(get("save-custom-content-blocker-filters").getBoundingClientRect().width >= 100,"narrow button");
    get("tab-button-appearance").click();
    filters.value = "||asset.invalid^";
    rules.value = "broken";
    check(await checkAndroidDraft()==="review","custom guard");
    const notice = () => get("phone-draft-review");
    check(notice()?.phoneTarget === filters && filters.getBoundingClientRect().width,"custom visible");
    get("save-custom-content-blocker-filters").click();
    await wait(() => !get("save-custom-content-blocker-filters").disabled, "custom reply");
    check(await checkAndroidDraft()==="review","dynamic guard");
    check(notice()?.phoneTarget === rules && rules.getBoundingClientRect().width,"dynamic visible");
    const save = get("save-dynamic-content-blocking-rules");
    save.click();
    await wait(() => !save.disabled,"bad rule reply");
    check(await checkAndroidDraft()==="review","invalid rule lost");
    notice().querySelector("button").click();
    check(rules.value==="" && await checkAndroidDraft()==="ready","discard");
    rules.value = "source.invalid dynamic.invalid * block";
    save.click();
    await wait(() => !save.disabled,"dynamic reply");
    check(await checkAndroidDraft()==="ready","saved");
    const host = get("content-blocker-exception-host");
    host.value = "example.org";
    check(await checkAndroidDraft()==="review" && notice()?.phoneTarget===host && host.getBoundingClientRect().width,"host");
    notice().querySelector("button").click();
    filters.value = "unwanted";
    get("revert-custom-content-blocker-filters").click();
    check(filters.value==="||asset.invalid^" && await checkAndroidDraft()==="ready","revert");
}
checkRuleFiles().then(()=>alert("GRIBBLE-CHECK pass"),e=>alert("GRIBBLE-CHECK "+e.message));
