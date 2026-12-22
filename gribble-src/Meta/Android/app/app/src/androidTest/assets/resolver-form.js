async function resolverFormChecks() {
    const get = id => document.getElementById(id);
    const check = (value,why) => { if (!value) throw Error(why); };
    const wait = async (test,why) => {
        for (let i=0;i<120;i++) {
            if (test()) return;
            await new Promise(done => setTimeout(done,60));
        }
        throw Error(why);
    };
    const mode=get("dns-upstream"), server=get("dns-server"), port=get("dns-port"), type=get("dns-type");
    const change=(field,value)=>{
        field.value=value;
        field.dispatchEvent(new Event("change",{bubbles:true}));
    };
    const apply=async (expected,why)=>{
        const result=await checkAndroidDraft();
        check(result===expected,why+" "+result);
    };
    await wait(()=>mode.phoneCommit && VALIDATED_OPTIONS.theme && port.value==="53","seed");
    change(mode,"custom");
    change(type,"tls");
    check(port.value==="853","TLS port");
    for (const bad of ["host:443","999.1.1.1","-invalid.org","[::1]","a..b",""]) {
        change(server,bad);
        await apply("review","bad "+bad);
    }
    get("phone-draft-review").querySelector("button").click();
    check(mode.value==="system","discard");
    change(mode,"custom");
    change(server,"::1");
    await apply("ready","IPv6");
    change(mode,"system");
    await apply("ready","system");
    change(mode,"custom");
    change(server," resolver.invalid ");
    change(port,"65536");
    get("tab-button-appearance").click();
    await apply("review","invalid port");
    check(get("phone-draft-review").innerText.includes("65535") && port.getBoundingClientRect().width,"port guidance");
    change(port,"8853");
    change(type,"tls");
    get("dnssec-toggle").click();
    change(mode,"system");
    change(mode,"custom");
    let refreshed=false;
    document.addEventListener("WebUIMessage",e=>{
        if (e.detail.name==="loadSettings" && e.detail.data.dnsSettings) refreshed=true;
    });
    ladybird.sendMessage("loadCurrentSettings");
    await wait(()=>refreshed,"refresh");
    check(port.value==="8853" && server.value.trim()==="resolver.invalid","lost draft");
    await apply("ready","save");
}
resolverFormChecks().then(()=>alert("GRIBBLE-CHECK pass"),e=>alert("GRIBBLE-CHECK "+e.message));
