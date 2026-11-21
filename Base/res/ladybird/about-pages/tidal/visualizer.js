/*
 * Copyright (c) 2026-present, Gribble contributors.
 * SPDX-License-Identifier: BSD-2-Clause
 */

const waveformCount = 128;
const spectrumCount = 64;

function finiteSamples(value, count, minimum) {
    if (!Array.isArray(value) || value.length !== count ||
        value.some(sample => !Number.isFinite(sample)))
        return null;
    return value.map(sample => Math.min(1, Math.max(minimum, sample)));
}

function amplitude(value) {
    if (value <= .00025)
        return 0;
    return Math.min(1, Math.max(0, (20 * Math.log10(value) + 72) / 72));
}

// Both canvases consume the same bounded frame. The frame shape can also be used by a separate renderer.
export function createVisualizer({ dock, dockCanvas, fullCanvas, dialog, stage, status, enabled, expand, mode, fullscreen }) {
    let wanted = false;
    let active = false;
    let generation = null;
    let frame = null;
    let raf = 0;
    let lastFrameTimestamp = null;
    let waterfall = [];
    const maximumHistory = 160;
    let waterfallCanvas;
    let waterfallContext;
    let waterfallPixels;
    let unavailable = false;
    const paintedSurfaces = new Map();
    let observer = null;
    let observing = false;

    function clear() {
        if (!raf && !frame && !paintedSurfaces.size)
            return;
        if (raf)
            cancelAnimationFrame(raf);
        raf = 0;
        frame = null;
        lastFrameTimestamp = null;
        waterfall = [];
        for (const [canvas, context] of paintedSurfaces)
            context.clearRect(0, 0, canvas.width, canvas.height);
        paintedSurfaces.clear();
    }

    function statusText() {
        const text = unavailable ? "Analysis is unavailable in this window." :
            !wanted ? "Analysis is off." :
            !active ? "Play a track in this tab to start analysis." : "";
        if (status.textContent !== text)
            status.textContent = text;
        status.hidden = !text;
        expand.disabled = !wanted;
        enabled.disabled = unavailable;
        enabled.checked = wanted;
    }

    function updateSurface(canvas) {
        const cssWidth = canvas.clientWidth;
        const cssHeight = canvas.clientHeight;
        if (cssWidth < 1 || cssHeight < 1)
            return null;
        const scale = Math.min(2, Math.max(1, devicePixelRatio || 1));
        const width = Math.min(2560, Math.ceil(cssWidth * scale));
        const height = Math.min(1440, Math.ceil(cssHeight * scale));
        if (width !== canvas.width || height !== canvas.height) {
            canvas.width = width;
            canvas.height = height;
        }
        const context = canvas.getContext("2d");
        return context ? { context, width, height, color: getComputedStyle(canvas).color } : null;
    }

    function drawWave({ context, width, height, color }, wave) {
        const margin = Math.min(width, height) * .08;
        const innerWidth = width - 2 * margin;
        const center = height / 2;
        context.strokeStyle = color;
        context.globalAlpha = .22;
        context.beginPath();
        context.moveTo(margin, center);
        context.lineTo(width - margin, center);
        context.stroke();
        context.globalAlpha = 1;
        context.lineWidth = Math.max(1.5, width / 640);
        context.beginPath();
        wave.forEach((value, index) => {
            const x = margin + index / (wave.length - 1) * innerWidth;
            const y = center - value * (center - margin);
            if (index === 0)
                context.moveTo(x, y);
            else
                context.lineTo(x, y);
        });
        context.stroke();
    }

    function drawSpectrum({ context, width, height, color }, spectrum) {
        const gap = Math.max(1, Math.floor(width / 220));
        const space = width / spectrum.length;
        context.fillStyle = color;
        spectrum.forEach((value, index) => {
            const tall = Math.max(1, Math.round(amplitude(value) * (height - 2)));
            context.globalAlpha = value ? .42 + amplitude(value) * .58 : .15;
            context.fillRect(Math.round(index * space), height - tall, Math.max(1, space - gap), tall);
        });
        context.globalAlpha = 1;
    }

    function drawSpectrogram({ context, width, height, color }) {
        if (!waterfallContext) {
            waterfallCanvas = document.createElement("canvas");
            waterfallCanvas.width = maximumHistory;
            waterfallCanvas.height = spectrumCount;
            waterfallContext = waterfallCanvas.getContext("2d");
            if (!waterfallContext)
                return;
            waterfallPixels = waterfallContext.createImageData(maximumHistory, spectrumCount);
        }
        const rgb = /^rgba?\(\s*(\d+)\s*,\s*(\d+)\s*,\s*(\d+)/.exec(color)?.slice(1, 4).map(Number)
            ?? [93, 189, 165];
        const pixels = waterfallPixels.data;
        pixels.fill(0);
        const first = maximumHistory - waterfall.length;
        for (const [index, column] of waterfall.entries()) {
            for (const [bin, value] of column.entries()) {
                const pixel = ((spectrumCount - 1 - bin) * maximumHistory + first + index) * 4;
                pixels[pixel] = rgb[0];
                pixels[pixel + 1] = rgb[1];
                pixels[pixel + 2] = rgb[2];
                pixels[pixel + 3] = value;
            }
        }
        waterfallContext.putImageData(waterfallPixels, 0, 0);
        context.imageSmoothingEnabled = false;
        context.drawImage(waterfallCanvas, 0, 0, width, height);
    }

    function spectrogramColumn(spectrum) {
        return spectrum.map(value => Math.round(amplitude(value) ** 2 * 255));
    }

    function paint() {
        raf = 0;
        if (!frame || document.hidden || !active || dock.hidden && !dialog.open)
            return;
        const canvas = dialog.open ? fullCanvas : dockCanvas;
        const surface = updateSurface(canvas);
        if (!surface)
            return;
        const { context, width, height } = surface;
        paintedSurfaces.set(canvas, context);
        context.clearRect(0, 0, width, height);
        if (mode.value === "spectrum")
            drawSpectrum(surface, frame.spectrum);
        else if (mode.value === "spectrogram")
            drawSpectrogram(surface);
        else
            drawWave(surface, frame.waveform);
    }

    function observeVisibleCanvases() {
        const shouldObserve = wanted && (!dock.hidden || dialog.open);
        if (shouldObserve === observing || typeof ResizeObserver !== "function")
            return;
        if (!shouldObserve) {
            observer.disconnect();
        } else {
            observer ??= new ResizeObserver(schedule);
            observer.observe(dockCanvas);
            observer.observe(fullCanvas);
        }
        observing = shouldObserve;
    }

    function schedule() {
        observeVisibleCanvases();
        if (!raf && active && frame && !document.hidden && (!dock.hidden || dialog.open))
            raf = requestAnimationFrame(paint);
    }

    function updateAccount(account) {
        wanted = account.visualizationEnabled === true;
        unavailable = account.available === false;
        if (!wanted) {
            clear();
            active = false;
        }
        statusText();
        observeVisibleCanvases();
    }

    function updatePlayback(playback) {
        if (!wanted)
            return;
        const next = playback.isOwner === true && playback.visualizationActive === true;
        if (next === active && playback.generation === generation)
            return;
        if ((!next && active) || playback.generation !== generation)
            clear();
        active = next;
        generation = playback.generation;
        statusText();
    }

    function receive(data) {
        if (!active || data?.version !== 1 || data.generation !== generation || dock.hidden && !dialog.open || document.hidden)
            return;
        if (data.sampleRate === 0) {
            clear();
            return;
        }
        if (!Number.isFinite(data.timestampMs) || !Number.isInteger(data.sampleRate) || data.sampleRate < 8000 || data.sampleRate > 384000)
            return;
        const wave = finiteSamples(data.waveform, waveformCount, -1);
        const spectrum = finiteSamples(data.spectrum, spectrumCount, 0);
        if (!wave || !spectrum)
            return;

        // A seek arrives with the same playback generation. Discard older spectrogram context.
        if (lastFrameTimestamp !== null && (data.timestampMs < lastFrameTimestamp - 250 || data.timestampMs > lastFrameTimestamp + 1500))
            waterfall = [];
        lastFrameTimestamp = data.timestampMs;
        frame = { waveform: wave, spectrum };
        if (mode.value === "spectrogram") {
            waterfall.push(spectrogramColumn(spectrum));
            if (waterfall.length > maximumHistory)
                waterfall.shift();
        }
        schedule();
    }

    mode.addEventListener("change", () => {
        waterfall = frame && mode.value === "spectrogram" ? [spectrogramColumn(frame.spectrum)] : [];
        schedule();
    });
    if (typeof ResizeObserver !== "function")
        window.addEventListener("resize", schedule);
    document.addEventListener("visibilitychange", () => {
        if (document.hidden)
            clear();
        else
            schedule();
    });
    fullscreen.hidden = typeof stage.requestFullscreen !== "function";
    fullscreen.addEventListener("click", () => {
        if (document.fullscreenElement === stage)
            document.exitFullscreen().catch(() => {});
        else
            stage.requestFullscreen().catch(() => {});
    });
    document.addEventListener("fullscreenchange", () => {
        fullscreen.textContent = document.fullscreenElement === stage ? "Exit full screen" : "Full screen";
        schedule();
    });

    return {
        updateAccount, updatePlayback, receive, schedule, clear,
        close() {
            if (document.fullscreenElement === stage)
                document.exitFullscreen().catch(() => {});
            schedule();
        },
    };
}
