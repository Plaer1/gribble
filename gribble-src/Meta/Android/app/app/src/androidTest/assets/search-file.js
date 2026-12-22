async function checkSearchExport() {
    const get = id => document.getElementById(id);
    const check = (value,why) => { if (!value) throw Error(why); };
    async function wait(test, why) {
        for (let n=0;n<120;n++) {
            if (test()) return;
            await new Promise(done => setTimeout(done,60));
        }
        throw Error(why);
    }
    await wait(() => get("search-engine-edit-form").phoneReview && get("search-list").children.length && VALIDATED_OPTIONS.theme, "startup");
    const edit = (id,text) => {
        const node = get("search-custom-" + id);
        node.value = text;
        node.dispatchEvent(new Event("input",{bubbles:true}));
    };
    check(get("search-export").textContent === "Export after Apply","export action");
    edit("name","Unsaved engine");
    get("tab-button-appearance").click();
    check(await checkAndroidDraft() === "review", "unsaved");
    const notice = get("phone-draft-review");
    check(notice && notice.closest("#tab-search") && notice.getBoundingClientRect().width, "review panel");
    notice.querySelector("button").click();
    check(!get("search-custom-name").value && await checkAndroidDraft() === "ready","discard");
    edit("name","Fixture engine");
    edit("nickname","fixtureengine");
    edit("url","http://fixture.invalid/search?q=%s");
    get("search-custom-add").click();
    check(get("search-edit-status").textContent.includes("HTTPS"),"HTTP accepted");
    edit("url","https://fixture.invalid/search?q=%s");
    get("search-custom-add").click();
    await wait(() => get("search-list").textContent.includes("Fixture engine"),"saved engine");
    check(await checkAndroidDraft() === "ready","saved guard");
}
checkSearchExport().then(() => alert("GRIBBLE-CHECK pass"), e=>alert("GRIBBLE-CHECK "+e.message));
