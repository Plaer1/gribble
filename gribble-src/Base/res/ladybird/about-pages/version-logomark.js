"use strict";

{
    const mark = document.getElementById("logomark");
    const sweep = document.getElementById("sweep");
    const glint = document.getElementById("glint");
    const reducedMotion = matchMedia("(prefers-reduced-motion: reduce)");
    let frame;
    let start;

    function stop() {
        cancelAnimationFrame(frame);
        sweep.setAttribute("transform", "translate(-400 0)");
        glint.setAttribute("opacity", "0");
    }

    function animate(now) {
        const elapsed = now - start;
        if (elapsed >= 1020) {
            stop();
            return;
        }
        // Pause on the silver lenses, then catch the rim as the streak passes it.
        const travel = Math.max(0, Math.min(1, (elapsed - 260) / 510));
        sweep.setAttribute("transform", `translate(${-180 + 1700 * travel} 0)`);
        const flash = Math.max(0, Math.min((elapsed - 565) / 75, (1020 - elapsed) / 380));
        glint.setAttribute("opacity", Math.min(1, flash * 2));
        glint.setAttribute("transform", `rotate(${(elapsed - 640) / 12}) scale(${flash})`);
        frame = requestAnimationFrame(animate);
    }

    function play() {
        stop();
        if (reducedMotion.matches || document.hidden) return;
        start = performance.now();
        frame = requestAnimationFrame(animate);
    }

    mark.addEventListener("click", play);
    reducedMotion.addEventListener("change", stop);
    document.addEventListener("visibilitychange", () => {
        if (document.hidden) stop();
    });
    function playWhenVisible() {
        if (document.hidden) {
            document.addEventListener("visibilitychange", playWhenVisible, { once: true });
        } else {
            play();
        }
    }
    window.addEventListener("load", playWhenVisible, { once: true });
}
