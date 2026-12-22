
// Exercised only in an isolated Android Hub draft.
async function checkInlinePreview() {
    const card = document.getElementById("phone-pattern-preview");
    const art = card.querySelector(".phone-pattern-art");
    const [back, next] = card.querySelectorAll("button");
    const pause = ms => new Promise(resolve => setTimeout(resolve, ms));
    async function wait(condition, label) {
        for (let n = 0; n < 70; n++) {
            if (condition()) return;
            await pause(75);
        }
        throw Error(label + " " + card.innerText + " " + art.getBoundingClientRect().top);
    }
    const scene = () => APPEARANCE.newTabBackground;
    const pixels = () => {
        const canvas = art.querySelector("canvas");
        if (!canvas || !canvas.width || !canvas.height) return 0;
        const data = canvas.getContext("2d").getImageData(0, 0, canvas.width, canvas.height).data;
        let total = 0;
        for (let i = 3; i < data.length; i+=16) total += data[i];
        return total;
    };
    await wait(() => scene()?.pattern === "clanker-lcars", "draft");
    await pause(300);
    card.scrollIntoView({block:"center"});
    await wait(() => pixels() > 0 && card.innerText.includes("Preview only"), "paint");
    if (card.scrollWidth > card.clientWidth + 1 || scene().enabled) throw Error("layout or switch");
    const [expand,motion] = card.querySelectorAll(".phone-pattern-tools button");
    const small = art.getBoundingClientRect().height;
    if (!motion.disabled || motion.textContent !== "Still") throw Error("low motion");
    const compactWidth = card.clientWidth;
    const height = () => art.querySelector("canvas")?.height;
    const firstHeight = height();
    expand.click();
    await wait(() => height() > firstHeight && pixels() > 0, "large canvas");
    await wait(() => card.getBoundingClientRect().bottom <= innerHeight + 2, "center preview");
    if (art.getBoundingClientRect().height <= small || card.scrollWidth > card.clientWidth + 1 ||
        card.getBoundingClientRect().bottom > innerHeight + 2) throw Error("expanded layout " + JSON.stringify(card.getBoundingClientRect()));
    if (card.clientWidth < card.parentElement.clientWidth * .90) throw Error("expanded width");
    await pause(900);
    expand.click();
    await wait(() => card.clientWidth === compactWidth && height() === firstHeight && pixels() > 0, "small canvas");
    const original = pixels();
    const slider = newTabBackgroundIntensity;
    const start = slider.value;
    slider.value = slider.min;
    slider.dispatchEvent(new Event("input", {bubbles:true}));
    await wait(() => pixels() < original, "live gain");
    if (scene().intensity !== 0.85) throw Error("committed gain");
    slider.value = start;
    slider.dispatchEvent(new Event("input", {bubbles:true}));
    await wait(() => pixels() > 0, "restore");
    await pause(2500);
    async function step(button, pattern) {
        const reply = new Promise(resolve => {
            function listener(event) {
                if (event.detail.name !== "loadSettings" || event.detail.data?.appearance?.newTabBackground?.pattern !== pattern) return;
                document.removeEventListener("WebUIMessage",listener);
                resolve();
            }
            document.addEventListener("WebUIMessage", listener);
        });
        button.click();
        await reply;
    }
    const [dismiss, use] = card.querySelectorAll(".phone-pattern-actions button");
    const tryStars = () => card.dispatchEvent(new CustomEvent("previewPattern",{detail:"clanker-starfield"}));
    lowMotion.click();
    await wait(() => !motion.disabled && APPEARANCE.lowMotion === false, "allow animation");
    expand.click();
    tryStars();
    await wait(() => pixels() > 0 && card.innerText.includes("Starfield"), "trial paint");
    if (scene().pattern !== "clanker-lcars" || newTabBackgroundPattern.value !== "clanker-lcars" ||
        !use.getBoundingClientRect().width || card.scrollWidth > card.clientWidth + 1) throw Error("trial changed selection or overflowed");
    await pause(400);
    motion.click();
    await wait(() => motion.textContent === "Resume", "pause");
    const frozen = pixels();
    await pause(400);
    if (!frozen || pixels() !== frozen || APPEARANCE.lowMotion) throw Error("frame moved");
    motion.click();
    await wait(() => pixels() !== frozen && motion.textContent === "Pause", "resume animation");
    expand.click();
    lowMotion.click();
    await wait(() => motion.disabled && APPEARANCE.lowMotion, "restore low motion");
    next.click();
    await wait(() => !card.innerText.includes("Starfield"), "trial browse");
    if (scene().pattern !== "clanker-lcars") throw Error("trial arrow changed draft");
    dismiss.click();
    await wait(() => card.innerText.includes("LCARS") && !use.getBoundingClientRect().width, "dismiss trial");
    tryStars();
    await step(use,"clanker-starfield");
    if (scene().enabled || newTabBackgroundPattern.value !== "clanker-starfield") throw Error("changed switch");
    newTabBackgroundPattern.value = "clanker-lcars";
    newTabBackgroundPattern.dispatchEvent(new Event("change",{bubbles:true}));
    await wait(() => scene().pattern === "clanker-lcars", "restore");
    await step(back,"clanker-signal-weave");
    await step(next,"clanker-lcars");
    newTabBackgroundPattern.value = "none";
    newTabBackgroundPattern.dispatchEvent(new Event("change",{bubbles:true}));
    await wait(() => !art.firstChild && card.innerText.includes("Base color only"), "none");
    await pause(300);
    newTabBackgroundPattern.value = "clanker-starfield";
    newTabBackgroundPattern.dispatchEvent(new Event("change",{bubbles:true}));
    card.scrollIntoView({block:"center"});
    await wait(() => pixels() > 0 && scene().pattern === "clanker-starfield", "starfield");
    await pause(1800);
    newTabBackgroundPattern.value = "clanker-emoji-drift";
    newTabBackgroundPattern.dispatchEvent(new Event("change",{bubbles:true}));
    card.scrollIntoView({block:"center"});
    await wait(() => pixels() > 0 && scene().pattern === "clanker-emoji-drift", "emoji");
    await pause(2500);
    window.scrollTo(0, document.documentElement.scrollHeight);
    await wait(() => art.getBoundingClientRect().bottom <= 0 && !art.firstChild, "offscreen cleanup");
    card.scrollIntoView({block:"center"});
    await wait(() => pixels() > 0, "scroll back");
    document.getElementById("tab-button-tabs").click();
    await wait(() => !art.firstChild, "hidden section");
    document.getElementById("tab-button-appearance").click();
    card.scrollIntoView({block:"center"});
    await wait(() => pixels() > 0, "return");
}
checkInlinePreview().then(() => alert("GRIBBLE-CHECK pass"),
    error => alert("GRIBBLE-CHECK " + error.message));
