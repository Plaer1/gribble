
async function checkHostLists() {
    const pause = ms => new Promise(resolve => setTimeout(resolve,ms));
    async function wait(condition, label) {
        for (let n=0; n<80; ++n) {
            if (condition()) return;
            await pause(60);
        }
        throw Error(label);
    }
    const filter = hostSettings.querySelector('input[type="search"]');
    const row = name => hostSettingsList.querySelector('[data-host="' + name + '.invalid"]');
    const update = (node,value,event="change") => {
        node.value = value;
        node.dispatchEvent(new Event(event,{bubbles:true}));
    };
    await wait(() => CONTENT.forceDarkPerHost?.["amber.invalid"] === true, "startup");
    document.getElementById("force-dark-settings").click();
    await wait(() => hostSettings.open && row("amber")?.querySelector("select"), "open dark");
    await pause(2400);
    if (hostSettingsList.scrollWidth > hostSettingsList.clientWidth + 1) throw Error("overflow");
    update(filter,"AMBER","input");
    if (!row("blue").hidden || row("amber").hidden) throw Error("filter");
    update(row("amber").querySelector("select"), "off");
    await wait(() => CONTENT.forceDarkPerHost["amber.invalid"]===false, "dark edit");
    hostSettingsResetAll.click();
    hostSettings.querySelector(".dialog-footer button").click();
    if (Object.keys(CONTENT.forceDarkPerHost).length !== 3) throw Error("cancel");
    hostSettingsResetAll.click();
    hostSettingsResetAll.click();
    await wait(() => !Object.keys(CONTENT.forceDarkPerHost).length, "reset category");
    hostSettings.close();
    await wait(() => location.hash==="#appearance","back");
    document.getElementById("zoom-settings").click();
    await wait(() => hostSettings.open && row("amber")?.querySelector("input"), "open size");
    if (filter.value || row("amber").querySelector("input").value!=="117") throw Error("exact size");
    update(row("amber").querySelector("input"),"301");
    if (row("amber").querySelector("input").value!=="117") throw Error("size limit");
    update(row("amber").querySelector("input"),"123");
    await wait(() => CONTENT.zoomPerHost["amber.invalid"]===1.23, "size edit");
    row("blue").querySelector("button").click();
    await wait(() => !CONTENT.zoomPerHost["blue.invalid"], "single reset");
    hostSettings.close();
}
checkHostLists().then(() => alert("GRIBBLE-CHECK pass"),error => alert("GRIBBLE-CHECK " + error.message));
