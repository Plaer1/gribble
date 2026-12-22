
// Runs only in the test profile. Listen for the actual Hub reply to each edit.
async function exerciseBackgroundEditor() {
    const check = (value, name) => { if (!value) throw Error(name); };
    const received = (accept, name) => new Promise((resolve, reject) => {
        const timeout = setTimeout(() => {
            document.removeEventListener("WebUIMessage", listener);
            reject(Error("No reply for " + name));
        }, 4000);
        function listener(event) {
            const scene = event.detail.data?.appearance?.newTabBackground;
            if (event.detail.name !== "loadSettings" || !scene || !accept(scene)) return;
            clearTimeout(timeout);
            document.removeEventListener("WebUIMessage", listener);
            resolve(scene);
        }
        document.addEventListener("WebUIMessage", listener);
    });
    const initial = APPEARANCE.newTabBackground || await received(() => true, "startup");
    let count = 0;
    for (const [pattern, definitions] of Object.entries(BACKGROUND_EFFECT_CONTROLS)) {
        for (const definition of definitions) {
            const value = initial.controls?.[pattern]?.[definition.key];
            const expected = pattern === "clanker-signal-weave" && definition.key === "snakeSpeed" ? 232.5 :
                pattern === "clanker-signal-weave" && definition.key === "snakePaintTrail" ? true :
                pattern === "clanker-emoji-rain" && definition.key === "splashRainSpeed" ? 0.33 :
                pattern === "clanker-matrix-rain" && definition.key === "splashColorVariance" ? 0.32 : definition.default;
            check(value === expected, pattern + "/" + definition.key + " got " + value);
            count++;
        }
    }
    check(count === 166, "registry size " + count);
    const change = async (node, value, accept) => {
        check(node?.isConnected, "missing control " + value);
        const reply = received(accept, node.id + "=" + value);
        node.value = String(value);
        node.dispatchEvent(new Event("change", {bubbles:true}));
        return reply;
    };
    const pick = name => change(newTabBackgroundPattern, name, scene => scene.pattern === name);
    const field = key => document.getElementById("background-control-" + newTabBackgroundPattern.value + "-" + key);
    const edit = (key, value) => change(field(key), value,
        scene => scene.controls?.[scene.pattern]?.[key] === value);
    check(field("visualMode")?.tagName === "SELECT" && !field("statusSweepDirection"), "classic menu");
    await edit("visualMode", "status-sweep");
    check(!field("sensitivity") && field("statusSweepDirection")?.tagName === "SELECT", "status menu");
    await edit("statusSweepDirection", "rtl");
    await edit("mode", 3);
    await edit("sweepStyle", 2);
    await pick("clanker-signal-weave");
    await edit("snakeCount", 22);
    await edit("signalActivity", 75);
    await pick("clanker-kene-weave");
    const reset = received(scene => !scene.controls?.["clanker-kene-weave"], "reset");
    newTabBackgroundResetControls.click();
    await reset;
    check(field("weaveIntensity").value === "13" && field("snakePaintTrail").checked, "theme defaults");
    check(field("snakeCount").value === "8", "Kene light defaults");
    await pick("clanker-matrix-rain");
    await edit("splashRainSpeed", 0.45);
    const rainReset = received(scene => !scene.controls?.["clanker-matrix-rain"], "rain reset");
    newTabBackgroundResetControls.click();
    await rainReset;
    check(field("splashRainSpeed").value === "1.6", "Matrix rain reset");
    await pick("clanker-starfield");
    check(field("heading") && !field("symmetry") && !field("centerX"), "parallel field");
    await change(field("heading"), -15, scene => scene.controls[scene.pattern].heading === 345);
    await edit("projection", "perspective");
    check(!field("heading") && field("symmetry") && !field("orientation"), "perspective field");
    await edit("symmetry", "kaleidoscope");
    await edit("orientation", -45);
    await edit("headStyle", "ascii");
    await change(field("centerX"), 35, scene => scene.controls[scene.pattern].centerX === 0.35);
    await pick("rain");
    await edit("speedGain", 123.5);
    check(newTabBackgroundAdvancedControls.open, "basic controls folded");
    await pick("clanker-gem-drift");
    await edit("gemSizeFloor", 22);
    await edit("gemSizeVariation", 90);
    check(field("gemSizeFloor").value === "50" && field("gemSizeCeiling").value === "150", "size limits");
    await pick("clanker-lcars");
    const opened = received(scene => scene.controls?.["clanker-lcars"]?.advancedSettings === true, "open");
    newTabBackgroundAdvancedControls.open = true;
    await opened;
    field("visualMode").scrollIntoView({block:"center"});
    check(newTabBackgroundControlList.scrollWidth <= newTabBackgroundControlList.clientWidth + 1, "layout overflow");
}
exerciseBackgroundEditor().then(() => alert("GRIBBLE-CHECK pass"),
    error => alert("GRIBBLE-CHECK " + error.message));
