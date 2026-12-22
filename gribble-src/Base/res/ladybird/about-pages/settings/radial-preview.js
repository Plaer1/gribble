// Match the five rings on the native Buddy hub (UI/Qt/OpenClankAccents.h).
const ringColors = ["#f6be48", "#62c7e8", "#a8de53", "#ff776e", "#ed6ab0"];
const SVG = "http://www.w3.org/2000/svg";
const reducedMotion = window.matchMedia("(prefers-reduced-motion: reduce)");

function node(name, attributes = {}, text = null)
{
    const element = document.createElementNS(SVG, name);
    for (const [key, value] of Object.entries(attributes)) {
        if (value !== undefined && value !== null)
            element.setAttribute(key, String(value));
    }
    if (text !== null)
        element.textContent = text;
    return element;
}

function hexPoints(radius)
{
    return Array.from({ length: 6 }, (_, i) => `${radius * Math.cos(i * Math.PI / 3)},${radius * Math.sin(i * Math.PI / 3)}`).join(" ");
}

// The inert appearance sample shows one expanded branch at a time.
function drawTabsSample(svg, center, radius, radial)
{
    const actions = [
        [uiText("New tab"), "new-tab"], [uiText("Reopen closed tab"), "tab-reopen-recently-closed"],
        [uiText("Duplicate tab"), "tab-duplicate"], [uiText("Toggle pin"), "tab-toggle-pin"],
        [uiText("Toggle mute"), "tab-toggle-mute"], [uiText("Rename tab"), "tab-rename"], [uiText("Create stack"), "tab-create-stack"],
    ];
    const depth = radial.style === "hex-radial" ? 124 : 92;
    const outer = radius + depth;
    const step = 360 / actions.length;
    const group = node("g", { transform: `translate(${center.x} ${center.y})`, class: "tabs-sample" });
    actions.forEach(([label, icon], i) => {
        const hex = radial.style === "hex-radial";
        const direction = radial.clockwise ? 1 : -1;
        const angle = (radial.startAngle + (hex ? 30 : 0) + direction * i * step) * Math.PI / 180;
        const x = (radius + depth / 2) * Math.cos(angle);
        const y = (radius + depth / 2) * Math.sin(angle);
        if (hex) {
            group.append(node("polygon", { points: hexPoints(104 / Math.sqrt(3)),
                transform: `translate(${x} ${y}) rotate(${radial.startAngle + 30})`, class: "radial-preview-wheel" }));
        } else {
            const edge = angle - step * Math.PI / 360;
            group.append(node("line", { x1: radius * Math.cos(edge), y1: radius * Math.sin(edge),
                x2: outer * Math.cos(edge), y2: outer * Math.sin(edge), stroke: "var(--mouse-line)" }));
        }
        if (radial.viewMode !== "labels")
            group.append(node("image", { x: x - 11, y: y - (radial.viewMode === "icons" ? 11 : 26), width: 22, height: 22,
                href: `resource://ladybird/icons/commands/${icon}.svg`, class: "radial-preview-icon" }));
        if (radial.viewMode !== "icons") {
            const split = label.length > 13 ? label.indexOf(" ") : -1;
            const lines = split > 0 ? [label.slice(0, split), label.slice(split + 1)] : [label];
            lines.forEach((line, n) => group.append(node("text", { x, y: y + (radial.viewMode === "labels" ? 4 : 15) + n * 14,
                fill: "var(--mouse-text)", "font-size": 12, "text-anchor": "middle" }, line)));
        }
    });
    svg.append(group);
    return outer;
}

function clamp(value, minimum, maximum)
{
    return Math.max(minimum, Math.min(maximum, value));
}

function previewStyle(radial)
{
    const style = radial.style ?? "web";
    return {
        flat: style === "full-true-radial",
        rings: style === "hex-radial" || style === "true-radial" || style === "full-true-radial",
    };
}

function flattenPreviewEntries(entries)
{
    const flat = [];
    const walk = list => {
        for (const entry of list ?? []) {
            if (entry.kind === "submenu") {
                walk(entry.children);
                continue;
            }
            flat.push(entry);
        }
    };
    walk(entries);
    return flat;
}

function densityLayout(radial, entryCount, submenu)
{
    const count = Math.max(entryCount, 1);
    const perRing = Math.max(1, radial.itemsPerRing);
    const ringCount = Math.ceil(count / perRing);
    const itemGap = radial.nodeSize + 12;
    const direction = radial.clockwise ? 1 : -1;
    const sweep = Math.min(300, radial.fanSweep) * Math.PI / 180;
    const circleRadius = perRing > 1 ? itemGap / (2 * Math.sin(Math.PI / perRing)) : radial.radius;
    const fanRadius = perRing > 1 ? itemGap / (2 * Math.sin(sweep / (2 * (perRing - 1)))) : radial.radius;
    let rootRadius = Math.max(radial.radius, circleRadius);
    if (radial.layout === "petals" || radial.layout === "curved")
        rootRadius = Math.max(rootRadius, fanRadius);
    const effectiveGap = Math.max(radial.ringGap, itemGap);
    const curveExtra = radial.layout === "spiral"
        ? Math.max(0, ringCount - 1) * Math.abs(radial.submenuCurve) * radial.submenuDistance * 0.15
        : radial.layout === "petals" ? effectiveGap * Math.abs(radial.submenuCurve)
            : radial.layout === "curved" ? radial.submenuDistance * 0.3 * Math.abs(radial.submenuCurve) : 0;
    const lastRingRadius = rootRadius + Math.max(0, ringCount - 1) * effectiveGap + curveExtra;
    const menuOffset = submenu ? Math.max(radial.submenuDistance, itemGap, radial.submenuLayout === "fan" ? fanRadius : 0) : 0;
    return { count, perRing, ringCount, itemGap, direction, sweep, circleRadius, rootRadius, effectiveGap, lastRingRadius, menuOffset };
}

function canvasSize(radial, entryCount, submenu, viewportWidth, viewportHeight)
{
    const density = densityLayout(radial, entryCount, submenu);
    const maxRadius = Math.max(density.lastRingRadius, density.menuOffset + density.lastRingRadius);
    const margin = radial.nodeSize + radial.labelWidth + 28;
    return {
        width: Math.max(viewportWidth, Math.ceil(maxRadius * 2 + margin)),
        height: Math.max(viewportHeight, Math.ceil(maxRadius * 2 + radial.nodeSize + 28)),
    };
}

function layoutPositions(config, entries, width, height, submenu)
{
    const radial = config;
    const center = { x: width / 2, y: height / 2 };
    if (previewStyle(radial).rings) {
        const hex = radial.style === "hex-radial";
        const size = Math.max(24, radial.nodeSize);
        const pitch = Math.max(size + 12, radial.ringGap);
        const first = Math.max(submenu ? radial.ringGap : radial.radius, Math.max(radial.deadZone, 16) + size / 2 + 8);
        const direction = radial.clockwise ? 1 : -1;
        const points = [];
        for (let ring = 1; points.length < entries.length; ++ring) {
            const radius = hex ? Math.max(1.22 * (size + 4), radial.deadZone + (size + 4) / 2 + 4) + (ring - 1) * (size + 4) * Math.sqrt(3) / 2 : first + (ring - 1) * pitch;
            const capacity = hex ? 6 * ring : Math.min(ring * radial.itemsPerRing, Math.floor(Math.PI / Math.asin(Math.min(1, (size + 12) / (2 * radius)))));
            const left = entries.length - points.length;
            const count = !hex && left > capacity && left < 2 * capacity ? Math.ceil(left / 2) : Math.min(left, Math.max(1, capacity));
            for (let i = 0; i < count; ++i) {
                const arm = count < 6 ? Math.floor(i * 6 / count) : i % 6;
                const slot = Math.floor(i / 6);
                const lateral = ring % 2 === 0 ? Math.floor(slot / 2) + .5 : Math.ceil(slot / 2);
                const offset = hex ? lateral * (slot % 2 ? -1 : 1) * (size + 4) * direction : 0;
                const angle = (radial.startAngle + (hex ? 30 + direction * arm * 60 : direction * 360 * i / count)) * Math.PI / 180;
                points.push({ x: center.x + radius * Math.cos(angle) - offset * Math.sin(angle),
                    y: center.y + radius * Math.sin(angle) + offset * Math.cos(angle), radius: Math.hypot(radius, offset) });
            }
        }
        return points;
    }
    const density = densityLayout(radial, entries.length, submenu);
    const positions = [];
    for (let index = 0; index < entries.length; ++index) {
        const ring = Math.floor(index / density.perRing);
        const offset = index % density.perRing;
        const itemsInRing = Math.min(density.perRing, entries.length - ring * density.perRing);
        const direction = density.direction;
        let minimumRingRadius = density.circleRadius;
        let angle = (radial.startAngle * Math.PI / 180) + direction * (offset / Math.max(itemsInRing, 1)) * Math.PI * 2;
        let distance = density.rootRadius + ring * density.effectiveGap;
        if (radial.layout === "petals" || radial.layout === "curved") {
            const requiredStep = itemsInRing > 1 ? 2 * Math.asin(Math.min(1, density.itemGap / (2 * Math.max(distance, 1)))) : 0;
            const requiredSpread = Math.min(300 * Math.PI / 180, requiredStep * Math.max(0, itemsInRing - 1));
            const spread = radial.layout === "petals" ? density.sweep : Math.max(density.sweep, requiredSpread);
            const fraction = itemsInRing === 1 ? 0.5 : offset / (itemsInRing - 1);
            angle = (radial.startAngle * Math.PI / 180) - spread / 2 + direction * fraction * spread;
            if (itemsInRing > 1) {
                distance += Math.sin(fraction * Math.PI) * radial.submenuCurve * (radial.layout === "petals" ? density.effectiveGap : radial.submenuDistance * 0.3);
                minimumRingRadius = density.itemGap / (2 * Math.sin(spread / (2 * (itemsInRing - 1))));
                distance = Math.max(distance, minimumRingRadius);
            }
        } else if (radial.layout === "spiral") {
            angle += direction * ring * Math.PI / Math.max(density.perRing, 1);
            distance += ring * radial.submenuCurve * radial.submenuDistance * 0.15;
        }
        if (submenu && radial.submenuLayout === "rings")
            distance = density.effectiveGap + ring * density.effectiveGap;
        else if (submenu && radial.submenuLayout === "fan")
            distance = density.menuOffset + ring * density.effectiveGap;
        else if (submenu && radial.submenuLayout === "replace")
            distance = density.rootRadius + ring * density.effectiveGap;
        distance = Math.max(distance, minimumRingRadius);
        positions.push({ x: center.x + Math.cos(angle) * distance, y: center.y + Math.sin(angle) * distance });
    }
    const margin = Math.max(12, radial.nodeSize * 0.7);
    if (radial.edgePolicy === "flow")
        return positions;
    if (radial.edgePolicy === "fit") {
        const extentX = Math.max(1, ...positions.map(position => Math.abs(position.x - center.x)));
        const extentY = Math.max(1, ...positions.map(position => Math.abs(position.y - center.y)));
        const scale = Math.min(1, Math.max(0.1, (width / 2 - margin) / extentX), Math.max(0.1, (height / 2 - margin) / extentY));
        return positions.map(position => ({ x: center.x + (position.x - center.x) * scale, y: center.y + (position.y - center.y) * scale }));
    }
    return positions.map(position => ({ x: clamp(position.x, margin, width - margin), y: clamp(position.y, margin, height - margin) }));
}

function flowRawAnchor(width, height, anchor)
{
    if (anchor === "left") return { x: 0, y: height / 2 };
    if (anchor === "right") return { x: width, y: height / 2 };
    if (anchor === "top") return { x: width / 2, y: 0 };
    if (anchor === "bottom") return { x: width / 2, y: height };
    return {
        x: anchor.includes("left") ? 0 : anchor.includes("right") ? width : width / 2,
        y: anchor.includes("top") ? 0 : anchor.includes("bottom") ? height : height / 2,
    };
}

function flowCenter(rawAnchor, width, height, radial)
{
    const insetX = Math.min(Math.max(0, Math.max(radial.deadZone, 16) + 4), width / 2);
    const insetY = Math.min(Math.max(0, Math.max(radial.deadZone, 16) + 4), height / 2);
    return {
        x: clamp(rawAnchor.x, insetX, width - insetX),
        y: clamp(rawAnchor.y, insetY, height - insetY),
    };
}

function flowLabelWidth(radial, width)
{
    if (!radial.showLabels)
        return 0;
    return Math.min(Math.max(radial.nodeSize, radial.labelWidth), Math.max(0, width - 8));
}

function rectangleIntersects(a, b)
{
    return a.left < b.right && a.right > b.left && a.top < b.bottom && a.bottom > b.top;
}

function expandedRectangle(rectangle, amount)
{
    return { left: rectangle.left - amount, top: rectangle.top - amount, right: rectangle.right + amount, bottom: rectangle.bottom + amount };
}

function flowSlots(radial, count, width, height, anchor, targetLimit = count, submenuOutwardAngle = null)
{
    const nodeSize = Math.max(24, radial.nodeSize);
    const nodeRadius = nodeSize / 2;
    const rawAnchor = flowRawAnchor(width, height, anchor);
    const center = flowCenter(rawAnchor, width, height, radial);
    const centerRadius = Math.max(radial.deadZone, 16);
    const centerRect = { left: center.x - centerRadius, top: center.y - centerRadius, right: center.x + centerRadius, bottom: center.y + centerRadius };
    if (width <= 0 || height <= 0 || centerRect.left < 0 || centerRect.top < 0 || centerRect.right > width || centerRect.bottom > height)
        return { center, rawAnchor, centerRadius, positions: [], pageCapacity: 0, totalSlots: 0, captionWidth: 0, horizontalSpacing: 0, verticalSpacing: 0 };

    const captionWidth = flowLabelWidth(radial, width);
    const spacing = Math.max(nodeSize + 12, radial.ringGap);
    const horizontalSpacing = radial.showLabels ? Math.max(spacing, captionWidth + 12) : spacing;
    const verticalSpacing = radial.showLabels ? Math.max(spacing, nodeSize + 3 + 24 + 8) : spacing;
    const minimumCenterDistance = centerRadius + nodeRadius + 4;
    const requestedLimit = Math.max(0, targetLimit);
    const diagonal = Math.hypot(width, height);
    const smallestStride = Math.max(1, Math.min(horizontalSpacing, verticalSpacing));
    const maximumRing = clamp(Math.ceil(diagonal / smallestStride) + 3, 8, 128);
    const packed = [];
    const centerAction = centerRect;
    const preferredAngle = submenuOutwardAngle !== null && radial.submenuLayout !== "replace"
        ? submenuOutwardAngle
        : radial.startAngle;
    const normalizeAngle = angle => ((angle % 360) + 360) % 360;
    const angularProgress = angle => radial.clockwise
        ? normalizeAngle(angle - preferredAngle)
        : normalizeAngle(preferredAngle - angle);

    for (let ring = 1; ring <= maximumRing && packed.length < requestedLimit; ++ring) {
        const candidates = [];
        for (let q = -ring; q <= ring; ++q) {
            for (let r = -ring; r <= ring; ++r) {
                if (Math.max(Math.abs(q), Math.abs(r), Math.abs(q + r)) !== ring)
                    continue;
                let x = horizontalSpacing * (q + r / 2);
                let y = verticalSpacing * r;
                if (!radial.showLabels) {
                    const rotation = (radial.clockwise ? 1 : -1) * radial.startAngle * Math.PI / 180;
                    const rotatedX = x * Math.cos(rotation) - y * Math.sin(rotation);
                    const rotatedY = x * Math.sin(rotation) + y * Math.cos(rotation);
                    x = rotatedX;
                    y = rotatedY;
                }
                const candidateCenter = { x: center.x + x, y: center.y + y };
                const distance = Math.hypot(x, y);
                if (distance < minimumCenterDistance)
                    continue;
                const nodeRect = { left: candidateCenter.x - nodeRadius, top: candidateCenter.y - nodeRadius, right: candidateCenter.x + nodeRadius, bottom: candidateCenter.y + nodeRadius };
                const captionRect = captionWidth > 0
                    ? { left: candidateCenter.x - captionWidth / 2, top: nodeRect.bottom + 3, right: candidateCenter.x + captionWidth / 2, bottom: nodeRect.bottom + 27 }
                    : null;
                if (nodeRect.left < 0 || nodeRect.top < 0 || nodeRect.right > width || nodeRect.bottom > height)
                    continue;
                if (captionRect && (captionRect.left < 0 || captionRect.top < 0 || captionRect.right > width || captionRect.bottom > height))
                    continue;
                if (captionRect && rectangleIntersects(expandedRectangle(captionRect, 4), centerAction))
                    continue;
                candidates.push({ center: candidateCenter, nodeRect, captionRect, distance, angle: Math.atan2(y, x) * 180 / Math.PI });
            }
        }
        candidates.sort((a, b) => {
            const aOrder = angularProgress(a.angle);
            const bOrder = angularProgress(b.angle);
            return aOrder !== bOrder ? aOrder - bOrder : a.distance - b.distance;
        });
        for (const candidate of candidates) {
            const overlaps = packed.some(existing => {
                if (Math.hypot(candidate.center.x - existing.center.x, candidate.center.y - existing.center.y) + 0.01 < nodeSize + 12)
                    return true;
                if (!captionWidth)
                    return false;
                const captionFootprint = expandedRectangle(candidate.captionRect, 4);
                const existingCaptionFootprint = expandedRectangle(existing.captionRect, 4);
                return rectangleIntersects(captionFootprint, existingCaptionFootprint)
                    || rectangleIntersects(captionFootprint, existing.nodeRect)
                    || rectangleIntersects(existingCaptionFootprint, candidate.nodeRect);
            });
            if (overlaps)
                continue;
            packed.push(candidate);
            if (packed.length >= requestedLimit)
                break;
        }
    }

    // A narrow viewport can have enough room for vertically stacked targets even when
    // the hex lattice's horizontal stride cannot place its first ring. Try the same
    // full-size footprints on the center axis; never scale captions or nodes to force a fit.
    if (packed.length === 0 && requestedLimit > 0) {
        const fallbackCandidates = [];
        const maximumRow = Math.ceil(diagonal / Math.max(1, verticalSpacing)) + 2;
        for (let row = 0; row <= maximumRow; ++row) {
            const distance = minimumCenterDistance + row * verticalSpacing;
            for (const direction of [-1, 1]) {
                const y = center.y + direction * distance;
                fallbackCandidates.push({
                    center: { x: center.x, y },
                    distance,
                    angle: direction < 0 ? -90 : 90,
                });
            }
        }
        fallbackCandidates.sort((a, b) => {
            const aOrder = angularProgress(a.angle);
            const bOrder = angularProgress(b.angle);
            return aOrder !== bOrder ? aOrder - bOrder : a.distance - b.distance;
        });
        for (const candidate of fallbackCandidates) {
            const { x, y } = candidate.center;
            const nodeRect = { left: x - nodeRadius, top: y - nodeRadius, right: x + nodeRadius, bottom: y + nodeRadius };
            const captionRect = captionWidth > 0
                ? { left: x - captionWidth / 2, top: nodeRect.bottom + 3, right: x + captionWidth / 2, bottom: nodeRect.bottom + 27 }
                : null;
            if (nodeRect.left < 0 || nodeRect.top < 0 || nodeRect.right > width || nodeRect.bottom > height)
                continue;
            if (captionRect && (captionRect.left < 0 || captionRect.top < 0 || captionRect.right > width || captionRect.bottom > height))
                continue;
            if (Math.hypot(x - center.x, y - center.y) < minimumCenterDistance)
                continue;
            if (captionRect && rectangleIntersects(expandedRectangle(captionRect, 4), centerRect))
                continue;
            const overlaps = packed.some(existing => {
                if (Math.hypot(x - existing.center.x, y - existing.center.y) + 0.01 < nodeSize + 12)
                    return true;
                if (!captionWidth)
                    return false;
                const captionFootprint = expandedRectangle(captionRect, 4);
                const existingCaptionFootprint = expandedRectangle(existing.captionRect, 4);
                return rectangleIntersects(captionFootprint, existingCaptionFootprint)
                    || rectangleIntersects(captionFootprint, existing.nodeRect)
                    || rectangleIntersects(existingCaptionFootprint, nodeRect);
            });
            if (overlaps)
                continue;
            packed.push({ ...candidate, nodeRect, captionRect });
            if (packed.length >= requestedLimit)
                break;
        }
    }

    return {
        center,
        rawAnchor,
        centerRadius,
        positions: packed.slice(0, count).map(candidate => ({ x: candidate.center.x, y: candidate.center.y })),
        pageCapacity: packed.length,
        totalSlots: packed.length,
        captionWidth,
        horizontalSpacing,
        verticalSpacing,
    };
}

function templateFits(radial, positions, width, height, count)
{
    const nodeSize = Math.max(24, radial.nodeSize);
    const nodeRadius = nodeSize / 2;
    const centerRadius = Math.max(radial.deadZone, 16);
    const center = { x: width / 2, y: height / 2 };
    const centerRect = { left: center.x - centerRadius, top: center.y - centerRadius, right: center.x + centerRadius, bottom: center.y + centerRadius };
    if (centerRect.left < 0 || centerRect.top < 0 || centerRect.right > width || centerRect.bottom > height)
        return false;
    const captionWidth = flowLabelWidth(radial, width);
    const footprints = [];
    for (const { x, y } of positions) {
        const nodeRect = { left: x - nodeRadius, top: y - nodeRadius, right: x + nodeRadius, bottom: y + nodeRadius };
        const captionRect = captionWidth > 0
            ? { left: x - captionWidth / 2, top: nodeRect.bottom + 3, right: x + captionWidth / 2, bottom: nodeRect.bottom + 27 }
            : null;
        if (nodeRect.left < 0 || nodeRect.top < 0 || nodeRect.right > width || nodeRect.bottom > height
            || captionRect && (captionRect.left < 0 || captionRect.top < 0 || captionRect.right > width || captionRect.bottom > height))
            return false;
        if (Math.hypot(x - center.x, y - center.y) < centerRadius + nodeRadius + 4)
            return false;
        if (captionRect && rectangleIntersects(expandedRectangle(captionRect, 4), centerRect))
            return false;
        const footprint = { center: { x, y }, nodeRect, captionRect };
        const overlaps = footprints.some(existing => {
            if (Math.hypot(x - existing.center.x, y - existing.center.y) + 0.01 < nodeSize + 12)
                return true;
            if (!captionRect)
                return false;
            const captionFootprint = expandedRectangle(captionRect, 4);
            const existingCaptionFootprint = expandedRectangle(existing.captionRect, 4);
            return rectangleIntersects(captionFootprint, existingCaptionFootprint)
                || rectangleIntersects(captionFootprint, existing.nodeRect)
                || rectangleIntersects(existingCaptionFootprint, nodeRect);
        });
        if (overlaps)
            return false;
        footprints.push(footprint);
    }
    return true;
}

export function createRadialPreview(svg, callbacks)
{
    let config = null;
    let entries = [];
    let allEntries = [];
    let selectedId = null;
    let pageIndex = 0;
    let entrySetKey = "";
    let lastRenderArguments = null;
    let lastViewportWidth = 0;
    let lastViewportHeight = 0;
    const pager = document.createElement("nav");
    pager.className = "radial-preview-pager";
    pager.id = "radial-preview-pager";
    pager.setAttribute("aria-label", uiText("Radial preview pages"));
    const previousPageButton = document.createElement("button");
    previousPageButton.type = "button";
    previousPageButton.id = "radial-preview-page-back";
    previousPageButton.className = "secondary-button";
    previousPageButton.setAttribute("aria-label", uiText("Previous preview page"));
    previousPageButton.textContent = "‹";
    const pageStatus = document.createElement("span");
    pageStatus.id = "radial-preview-page-status";
    pageStatus.setAttribute("aria-live", "polite");
    const nextPageButton = document.createElement("button");
    nextPageButton.type = "button";
    nextPageButton.id = "radial-preview-page-next";
    nextPageButton.className = "secondary-button";
    nextPageButton.setAttribute("aria-label", uiText("Next preview page"));
    nextPageButton.textContent = "›";
    pager.append(previousPageButton, pageStatus, nextPageButton);
    svg.parentElement?.parentElement?.append(pager);
    previousPageButton.addEventListener("click", () => changePage(-1));
    nextPageButton.addEventListener("click", () => changePage(1));
    let submenu = false;
    let animationFrame = 0;
    let visible = false;
    let pointerId = null;
    let dragId = null;
    let dragTarget = null;
    let centerWhenVisible = true;
    let focusPoint = null;
    let lastCenterPoint = null;
    let targetPositions = [];
    let lastAnchor = "center";
    let lastCompact = false;
    let lastRender = 0;
    const velocities = new Map();
    function rerenderForViewportChange()
    {
        const width = svg.parentElement?.clientWidth ?? 0;
        const height = svg.parentElement?.clientHeight ?? 0;
        if (width <= 0 || height <= 0 || (Math.abs(width - lastViewportWidth) <= 1 && Math.abs(height - lastViewportHeight) <= 1))
            return;
        lastViewportWidth = width;
        lastViewportHeight = height;
        if (config && lastRenderArguments)
            render(...lastRenderArguments);
    }
    const observer = new IntersectionObserver(records => {
        visible = records.some(record => record.isIntersecting && record.intersectionRatio > 0);
        if (visible) {
            rerenderForViewportChange();
            schedule();
        } else {
            stop();
        }
    });
    observer.observe(svg);

    function motionAllowed()
    {
        const browserLowMotion = document.documentElement?.getAttribute("data-ladybird-low-motion") === "true";
        return visible && !document.hidden && config?.motionEnabled && !browserLowMotion && !(config.respectReducedMotion && reducedMotion.matches);
    }

    function stop()
    {
        if (animationFrame)
            cancelAnimationFrame(animationFrame);
        animationFrame = 0;
    }

    function schedule()
    {
        if (animationFrame || !motionAllowed())
            return;
        animationFrame = requestAnimationFrame(animate);
    }

    const lowMotionObserver = new MutationObserver(() => {
        if (motionAllowed()) {
            schedule();
            return;
        }
        stop();
        // Re-render through the existing reduced-motion path so artwork snaps
        // to its logical targets instead of freezing mid-spring.
        if (config && lastRenderArguments)
            render(...lastRenderArguments);
    });
    lowMotionObserver.observe(document.documentElement, { attributes: true, attributeFilter: ["data-ladybird-low-motion"] });

    function dimensions()
    {
        const box = svg.getBoundingClientRect();
        return { width: Math.max(1, box.width), height: Math.max(1, box.height) };
    }

    function resizeArtboard(radial, items, isSubmenu, compact)
    {
        const viewport = svg.parentElement;
        const width = Math.max(1, viewport.clientWidth || 520);
        const height = Math.max(1, viewport.clientHeight || 390);
        let size = compact ? { width, height } : canvasSize(radial, items.length, isSubmenu, width, height);
        if (!compact && radial.edgePolicy === "flow") {
            const nodeSize = Math.max(24, radial.nodeSize);
            const captionWidth = radial.showLabels ? Math.max(nodeSize, radial.labelWidth) : 0;
            const spacing = Math.max(nodeSize + 12, radial.ringGap);
            const horizontalSpacing = radial.showLabels ? Math.max(spacing, captionWidth + 12) : spacing;
            const verticalSpacing = radial.showLabels ? Math.max(spacing, nodeSize + 3 + 24 + 8) : spacing;
            const requiredArea = Math.sqrt(Math.max(1, items.length) * horizontalSpacing * verticalSpacing * Math.sqrt(3) / 2);
            const side = Math.ceil(Math.max(width, height) + 3 * requiredArea + 2 * Math.max(horizontalSpacing, verticalSpacing));
            size = { width: Math.max(width, side), height: Math.max(height, side) };
        }
        svg.style.width = compact ? "100%" : size.width + "px";
        svg.style.height = compact ? "100%" : size.height + "px";
    }

    function centerArtboard()
    {
        const viewport = svg.parentElement;
        if (!viewport?.clientWidth || !viewport?.clientHeight)
            return;
        const focus = focusPoint ?? { x: svg.clientWidth / 2, y: svg.clientHeight / 2 };
        viewport.scrollLeft = clamp(focus.x - viewport.clientWidth / 2, 0, Math.max(0, viewport.scrollWidth - viewport.clientWidth));
        viewport.scrollTop = clamp(focus.y - viewport.clientHeight / 2, 0, Math.max(0, viewport.scrollHeight - viewport.clientHeight));
        centerWhenVisible = false;
    }

    const artboardResizeObserver = typeof ResizeObserver === "function"
        ? new ResizeObserver(() => {
            rerenderForViewportChange();
            if (centerWhenVisible)
                centerArtboard();
        })
        : null;
    artboardResizeObserver?.observe(svg.parentElement);

    function render(radial, items, chosenId, _context, isSubmenu, previewAnchor = "center", compact = false)
    {
        lastRenderArguments = [radial, items, chosenId, _context, isSubmenu, previewAnchor, compact];
        const style = previewStyle(radial);
        if (style.flat)
            items = flattenPreviewEntries(items);
        if (style.rings)
            radial = { ...radial, layout: "wheel", submenuLayout: "rings", edgePolicy: "fit" };
        else
            radial = { ...radial, submenuLayout: "fan", edgePolicy: "flow" };
        config = radial;
        lastCompact = compact;
        allEntries = items;
        const nextEntrySetKey = items.map(entry => entry.id).join("\u0000");
        if (nextEntrySetKey !== entrySetKey) {
            entrySetKey = nextEntrySetKey;
            pageIndex = 0;
        }
        selectedId = chosenId;
        submenu = isSubmenu;
        if (previewAnchor !== lastAnchor) {
            centerWhenVisible = true;
            lastAnchor = previewAnchor;
        }
        resizeArtboard(config, allEntries, submenu, compact);
        let { width, height } = dimensions();
        const viewport = svg.parentElement;
        let submenuOutwardAngle = null;
        if (isSubmenu && radial.submenuLayout !== "replace" && lastCenterPoint) {
            const selectedParent = [...svg.querySelectorAll(".radial-preview-item[data-entry-id]")].find(item => item.getAttribute("data-entry-id") === chosenId);
            if (selectedParent) {
                const parentX = Number(selectedParent.getAttribute("data-target-x"));
                const parentY = Number(selectedParent.getAttribute("data-target-y"));
                if (Number.isFinite(parentX) && Number.isFinite(parentY) && Math.hypot(parentX - lastCenterPoint.x, parentY - lastCenterPoint.y) > 0.001)
                    submenuOutwardAngle = Math.atan2(parentY - lastCenterPoint.y, parentX - lastCenterPoint.x) * 180 / Math.PI;
            }
        }
        const viewportWidth = Math.max(1, viewport.clientWidth);
        const viewportHeight = Math.max(1, viewport.clientHeight);
        const pageBudget = clamp(Math.max(1, config.itemsPerRing) * 3, 1, 72);
        // A settings preview has no live parent-origin/parent-node geometry, so only the root template can be proven unshifted.
        const canKeepTemplate = config.edgePolicy === "flow" && !submenu && previewAnchor === "center" && allEntries.length <= pageBudget;
        const viewportTemplate = canKeepTemplate
            ? layoutPositions(config, allEntries, viewportWidth, viewportHeight, submenu)
            : null;
        const keepTemplate = canKeepTemplate && templateFits(config, viewportTemplate, viewportWidth, viewportHeight, allEntries.length);
        let positions;
        let pageCapacity = allEntries.length;
        let pageCount = 1;
        let pageEntries = allEntries;
        let canvasGeometry = null;
        let viewportGeometry = null;
        if (config.edgePolicy === "flow") {
            if (compact) {
                // Enlarge the SVG coordinate space, never the visible editor.
                // Keep all Web folders on one canvas even in narrow Settings.
                for (let pass = 0; pass < 12; ++pass) {
                    canvasGeometry = flowSlots(config, allEntries.length, width, height, previewAnchor, allEntries.length, submenuOutwardAngle);
                    if (canvasGeometry.positions.length >= allEntries.length || !width || !height)
                        break;
                    width *= 1.2;
                    height *= 1.2;
                }
                viewportGeometry = canvasGeometry;
                positions = canvasGeometry.positions;
                pageCapacity = allEntries.length;
                pageIndex = 0;
            } else {
                canvasGeometry = flowSlots(config, allEntries.length, width, height, previewAnchor, allEntries.length, submenuOutwardAngle);
                viewportGeometry = keepTemplate
                    ? { center: { x: viewportWidth / 2, y: viewportHeight / 2 }, rawAnchor: { x: viewportWidth / 2, y: viewportHeight / 2 }, centerRadius: Math.max(config.deadZone, 16), positions: viewportTemplate, pageCapacity: allEntries.length, totalSlots: allEntries.length, captionWidth: flowLabelWidth(config, viewportWidth) }
                    : flowSlots(config, allEntries.length, viewportWidth, viewportHeight, previewAnchor, pageBudget, submenuOutwardAngle);
                if (keepTemplate) {
                    const dx = canvasGeometry.center.x - viewportWidth / 2;
                    const dy = canvasGeometry.center.y - viewportHeight / 2;
                    positions = viewportTemplate.map(position => ({ x: position.x + dx, y: position.y + dy }));
                    canvasGeometry.positions = positions;
                } else {
                    positions = canvasGeometry.positions;
                }
                pageCapacity = allEntries.length;
                pageEntries = allEntries;
            }
        } else {
            positions = layoutPositions(config, allEntries, width, height, submenu);
            pageEntries = allEntries;
            pageCapacity = allEntries.length;
        }
        entries = pageEntries;
        pageCount = config.edgePolicy === "flow" && compact && pageCapacity > 0 ? Math.max(1, Math.ceil(allEntries.length / pageCapacity)) : 1;
        pageIndex = Math.min(pageIndex, pageCount - 1);
        const origin = config.edgePolicy === "flow" ? canvasGeometry.center : { x: width / 2, y: height / 2 };
        targetPositions = positions;
        svg.dataset.flowPageCapacity = String(pageCapacity);
        svg.dataset.flowTotalEntries = String(allEntries.length);
        svg.dataset.flowPageIndex = String(pageIndex);
        svg.dataset.flowPageCount = String(pageCount);
        svg.dataset.flowAvailableSlots = String(viewportGeometry?.totalSlots ?? entries.length);
        svg.dataset.flowCanvasEntries = String(positions.length);
        pager.hidden = !(config.edgePolicy === "flow" && compact && pageCount > 1);
        pageStatus.textContent = uiText`Page ${pageIndex + 1} of ${pageCount} · ${allEntries.length} entries`;
        previousPageButton.disabled = pageIndex <= 0;
        nextPageButton.disabled = pageIndex >= pageCount - 1;
        callbacks.pageChanged?.(pageIndex, pageCount);
        const scale = Math.min(1, width / 520, height / 390);
        const center = origin;
        focusPoint = origin;
        lastCenterPoint = center;
        if (config.edgePolicy === "flow") {
            svg.dataset.flowOriginX = String(center.x);
            svg.dataset.flowOriginY = String(center.y);
            svg.dataset.flowAnchorX = String(canvasGeometry.rawAnchor.x);
            svg.dataset.flowAnchorY = String(canvasGeometry.rawAnchor.y);
            svg.dataset.flowCenterRadius = String(canvasGeometry.centerRadius);
        } else {
            delete svg.dataset.flowOriginX;
            delete svg.dataset.flowOriginY;
            delete svg.dataset.flowCenterRadius;
            delete svg.dataset.flowAnchorX;
            delete svg.dataset.flowAnchorY;
        }
        const previousPositions = new Map();
        for (const previous of svg.querySelectorAll(".radial-preview-item[data-entry-id]")) {
            const transform = previous.transform.baseVal.consolidate()?.matrix;
            if (transform)
                previousPositions.set(previous.getAttribute("data-entry-id"), { x: transform.e, y: transform.f });
        }
        svg.replaceChildren();
        const fixedHitTargets = [];
        svg.setAttribute("viewBox", `0 0 ${width} ${height}`);
        svg.setAttribute("role", "group");
        svg.setAttribute("aria-label", uiText("Non-executing radial menu preview"));
        svg.style.setProperty("--preview-opacity", String(radial.menuOpacity));
        svg.style.setProperty("--preview-dim", "0");
        const veil = node("rect", { x: 0, y: 0, width, height, class: "radial-preview-veil" });
        svg.append(veil);
        if (radial.edgePolicy === "flow" && (Math.abs(canvasGeometry.rawAnchor.x - center.x) > 0.5 || Math.abs(canvasGeometry.rawAnchor.y - center.y) > 0.5))
            svg.append(node("line", { x1: canvasGeometry.rawAnchor.x, y1: canvasGeometry.rawAnchor.y, x2: center.x, y2: center.y, class: "radial-preview-anchor-tether" }));
        const hoverLabels = style.rings && radial.hoverRingLabels !== false && radial.viewMode === "icons-labels";
        svg.classList.toggle("hover-ring-labels", hoverLabels);
        function paintRim(radius) {
            const circumference = 2 * Math.PI * radius;
            ringColors.forEach((stroke, i) => {
                svg.append(node("circle", { cx: center.x, cy: center.y, r: radius, fill: "none", stroke,
                    "stroke-width": 2, "stroke-linecap": "round", "stroke-dasharray": `${circumference / ringColors.length - 3} ${circumference}`,
                    transform: `rotate(${-360 * i / ringColors.length} ${center.x} ${center.y}) scale(1 -1) translate(0 ${-2 * center.y})`, "pointer-events": "none" }));
            });
        }
        if (style.rings && positions.length) {
            const rings = new Set(positions.map(p => p.radius));
            const hex = radial.style === "hex-radial";
            const radius = Math.max(...rings);
            const outer = radius + (hex ? radial.nodeSize * 2 / 3 : clamp(radial.nodeSize * scale / 2, 14, 54)) + 5;
            const expanded = !style.flat && !submenu && entries.some(entry => entry.id === "preview-home-tabs");
            if (!hex)
                svg.append(node("circle", { cx: center.x, cy: center.y, r: outer, class: "radial-preview-wheel" }));
            const rim = expanded ? drawTabsSample(svg, center, outer, radial) : outer;
            const factor = Math.max(1, (rim + 6) * 2 / Math.min(width, height));
            svg.setAttribute("viewBox", `${center.x * (1 - factor)} ${center.y * (1 - factor)} ${width * factor} ${height * factor}`);
            if (!hex)
                paintRim(rim - 2);
            if (!hex && radial.showConnections) {
                for (const r of rings)
                    svg.append(node("circle", { cx: center.x, cy: center.y, r, class: "radial-preview-ring" }));
            }
        }
        const deadZoneRadius = radial.edgePolicy === "flow"
            ? canvasGeometry.centerRadius
            : Math.max(8, radial.deadZone * scale);
        svg.append(node("circle", { cx: center.x, cy: center.y, r: deadZoneRadius, class: "radial-preview-dead-zone" }));
        if (radial.showConnections && !style.rings) {
            for (const position of positions) {
                if (position)
                    svg.append(node("line", { x1: center.x, y1: center.y, x2: position.x, y2: position.y, class: "radial-preview-connection" }));
            }
        }
        const viewMode = radial.viewMode ?? (radial.showLabels === false ? "icons" : "icons-labels");
        const showLabels = viewMode !== "icons";
        const showIcons = viewMode !== "labels";
        const centerAction = submenu || radial.centerAction === "cancel";
        const centerNode = node("circle", { cx: center.x, cy: center.y, r: Math.max(17, radial.nodeSize * scale * 0.38), class: "radial-preview-center", role: centerAction ? "button" : "img", tabindex: centerAction ? 0 : -1, "aria-label": submenu ? (radial.centerAction === "cancel" ? uiText("Cancel preview") : uiText("Back to parent")) : (radial.centerAction === "cancel" ? uiText("Dismiss preview") : uiText("Preview origin")) });
        const activateCenter = () => {
            if (submenu && radial.centerAction !== "cancel") callbacks.back();
            else if (radial.centerAction === "cancel") callbacks.cancel?.();
        };
        centerNode.addEventListener("click", activateCenter);
        centerNode.addEventListener("keydown", event => {
            if (event.key === "Enter" || event.key === " ") { event.preventDefault(); activateCenter(); }
        });
        svg.append(centerNode);
        const hubRadius = Number(centerNode.getAttribute("r")) - 2;
        if (radial.style === "hex-radial")
            svg.append(node("polygon", { points: hexPoints(radial.nodeSize / Math.sqrt(3)), transform: `translate(${center.x} ${center.y}) rotate(${radial.startAngle + 30})`, class: "radial-preview-wheel", "pointer-events": "none" }));
        else
            paintRim(hubRadius);
        if (centerAction) {
            svg.append(node("text", { x: center.x, y: center.y + 4, class: "radial-preview-center-label", "text-anchor": "middle" }, radial.centerAction === "cancel" ? "×" : "↶"));
        } else {
            const buddy = node("g", { transform: `translate(${center.x} ${center.y}) scale(${hubRadius / 20})`, fill: "none", stroke: "var(--mouse-accent)", "stroke-width": 2, "stroke-linejoin": "round", "pointer-events": "none" });
            buddy.append(node("path", { d: "M0 -15 L15 10 H-15 Z M-9 0 Q0 -9 9 0 Q0 10 -9 0 Z" }));
            buddy.append(node("circle", { r: 2, fill: "var(--mouse-accent)" }));
            svg.append(buddy);
        }
        entries.forEach((entry, index) => {
            const position = positions[index];
            if (!position && radial.edgePolicy === "flow")
                return;
            const safePosition = position ?? center;
            const initial = previousPositions.get(entry.id) ?? center;
            const captionWidth = radial.edgePolicy === "flow" ? canvasGeometry.captionWidth : 0;
            const captionBounds = captionWidth ? {
                "data-caption-left": safePosition.x - captionWidth / 2,
                "data-caption-right": safePosition.x + captionWidth / 2,
                "data-caption-top": safePosition.y + Math.max(24, radial.nodeSize) / 2 + 3,
                "data-caption-bottom": safePosition.y + Math.max(24, radial.nodeSize) / 2 + 27,
            } : {};
            const isNavigablePreview = entry.previewHome && !entry.previewDisabled;
            const isPassivePreview = entry.previewOnly && !entry.previewHome;
            const groupClasses = ["radial-preview-item"];
            if (entry.previewOnly && !entry.previewHome) groupClasses.push("is-native-sample");
            if (entry.previewHome) groupClasses.push("is-preview-home");
            if (entry.previewDisabled) groupClasses.push("is-disabled-home");
            const entryName = entry.label || entry.command || entry.url || uiText("Untitled shortcut");
            const previewDescription = entry.previewDescription
                || (entry.previewNativeAlias ? uiText("Saved shortcut remains editable; a matching native action is shown only once.") : undefined);
            const group = node("g", {
                class: groupClasses.join(" "), transform: `translate(${initial.x} ${initial.y})`,
                "data-target-x": safePosition.x, "data-target-y": safePosition.y, ...captionBounds,
                "data-preview-home-id": entry.previewHome ? entry.id : undefined,
                "aria-hidden": !entry.previewOnly && !radial.animatedHitTargets,
                tabindex: radial.animatedHitTargets && !entry.previewDisabled && (!entry.previewOnly || isNavigablePreview) ? 0 : -1,
                role: isPassivePreview ? "img" : (radial.animatedHitTargets && !entry.previewDisabled && (!entry.previewOnly || isNavigablePreview) ? "button" : "presentation"),
                "data-entry-id": entry.previewOnly ? undefined : entry.id,
                "aria-pressed": !entry.previewOnly && entry.id === selectedId,
                "aria-disabled": entry.previewDisabled ? "true" : undefined,
                "aria-label": entry.kind === "command" && entry.available === false ? uiText`${entryName}, unavailable` : entryName,
                "aria-description": previewDescription,
                title: previewDescription,
            });
            if (style.rings && !style.flat && entry.id === "preview-home-tabs")
                group.classList.add("is-open-branch");
            group.style.setProperty("--hover-scale", String(radial.hoverScale));
            const radius = clamp(radial.nodeSize * scale / 2, 14, 54);
            group.style.setProperty("--ring", ringColors[index % ringColors.length]);
            const hex = radial.style === "hex-radial";
            group.append(hex ? node("polygon", { points: hexPoints(radial.nodeSize / Math.sqrt(3)), transform: `rotate(${radial.startAngle + 30})`, class: "radial-preview-node" })
                : node("circle", { r: radius - 1, class: "radial-preview-node" }));
            if (showIcons) {
                group.append(hex ? node("polygon", { points: hexPoints(radial.nodeSize / Math.sqrt(3)), transform: `rotate(${radial.startAngle + 30})`, class: "radial-preview-arc" })
                    : node("circle", { r: radius - 3, class: "radial-preview-arc", transform: "rotate(-145)",
                    "stroke-dasharray": `${(radius - 3) * Math.PI * 110 / 180} ${radius * Math.PI * 2}` }));
                if (entry.kind === "submenu" || isNavigablePreview) {
                    const badge = node("g", { transform: `translate(${radius * .54} ${radius * .54}) scale(${radius / 27})`, "pointer-events": "none" });
                    badge.append(node("circle", { r: 6, fill: "var(--ring)", stroke: "var(--mouse-surface)" }));
                    badge.append(node("path", { d: "M-1 -2.5 L1.5 0 L-1 2.5", fill: "none", stroke: "#1c1e23", "stroke-width": 2 }));
                    group.append(badge);
                }
            }
            const marker = entry.kind === "submenu" ? "›" : entry.kind === "url" ? "↗" : entry.available === false ? "?" : "•";
            let iconPath = null;
            if (entry.kind === "submenu")
                iconPath = entry.icon || "folder.svg";
            else if (entry.kind === "url")
                iconPath = "external-link.svg";
            else if (entry.previewOnly)
                iconPath = entry.icon || "browser-action.svg";
            else if (!entry.command)
                iconPath = "browser-action.svg";
            else if (entry.available !== false && /^COMMAND_[A-Z0-9_]+$/.test(entry.command))
                iconPath = `${entry.command.slice("COMMAND_".length).toLowerCase().replaceAll("_", "-")}.svg`;
            if (showIcons && iconPath) {
                const iconSize = Math.min(28, Math.max(16, radial.nodeSize * scale * 0.48));
                group.append(node("image", { href: `resource://ladybird/icons/commands/${iconPath}`, x: -iconSize / 2, y: -iconSize / 2, width: iconSize, height: iconSize, class: "radial-preview-icon", "aria-hidden": "true" }));
            } else if (showIcons) {
                group.append(node("text", { x: 0, y: 5, class: "radial-preview-glyph", "text-anchor": "middle" }, marker));
            }
            if (showLabels) {
                const fullLabel = entry.label || entry.command || entry.url || (entry.kind === "submenu" ? uiText("Folder") : uiText("Untitled"));
                const label = entry.previewOnly && fullLabel.startsWith("Native sample · ") ? uiText(fullLabel.slice("Native sample · ".length)) : fullLabel;
                const max = Math.max(8, Math.min(radial.edgePolicy === "flow" ? 80 : (entries.length > 10 ? 12 : 80), Math.floor(radial.labelWidth / 7)));
                const display = label.length > max ? `${label.slice(0, max - 1)}…` : label;
                const flowLabel = style.rings || radial.edgePolicy === "flow";
                group.append(node("text", { x: flowLabel ? 0 : radial.nodeSize * scale * 0.56, y: flowLabel ? Math.max(24, radial.nodeSize) * scale / 2 + 19 : 4, class: "radial-preview-label", "text-anchor": flowLabel ? "middle" : "start" }, display));
            }
            if (!entry.previewOnly && (entry.id === selectedId || entry.id === dragTarget))
                group.classList.add("is-selected");
            if (entry.available === false)
                group.classList.add("is-unavailable");
            svg.append(group);
            if (entry.previewOnly && !isNavigablePreview)
                return;
            if (entry.previewDisabled)
                return;
            const interaction = radial.animatedHitTargets ? group : node("circle", {
                cx: safePosition.x, cy: safePosition.y, r: clamp(radial.nodeSize * scale * 0.72, 18, 66),
                class: "radial-preview-hit-target", tabindex: 0, role: "button",
                "data-entry-id": entry.previewOnly ? undefined : entry.id,
                "data-preview-home-id": entry.previewHome ? entry.id : undefined,
                "aria-pressed": !entry.previewOnly && entry.id === selectedId,
                "aria-label": entryName,
                "aria-description": previewDescription,
            });
            interaction.addEventListener("focus", () => group.classList.add("is-focused"));
            interaction.addEventListener("blur", () => group.classList.remove("is-focused"));
            interaction.addEventListener("pointerenter", () => group.classList.add("is-hovered"));
            interaction.addEventListener("pointerleave", () => group.classList.remove("is-hovered"));
            interaction.addEventListener("click", event => {
                event.stopPropagation();
                if (entry.previewHome) {
                    callbacks.enter(entry.id);
                    return;
                }
                if (event.detail > 1 && entry.kind === "submenu" && selectedId === entry.id)
                    callbacks.enter(entry.id);
                else
                    callbacks.select(entry.id);
            });
            interaction.addEventListener("keydown", event => {
                if (entry.previewHome) {
                    if (event.key === "Enter" || event.key === " " || event.key === "ArrowRight") { event.preventDefault(); callbacks.enter(entry.id); }
                    if (event.key === "ArrowLeft" && submenu) { event.preventDefault(); callbacks.back(); }
                    return;
                }
                if (event.key === "Enter" || event.key === " ") { event.preventDefault(); callbacks.select(entry.id); }
                if (event.key === "ArrowRight" && entry.kind === "submenu") { event.preventDefault(); callbacks.enter(entry.id); }
                if (event.key === "ArrowLeft" && submenu) { event.preventDefault(); callbacks.back(); }
            });
            interaction.addEventListener("pointerdown", event => {
                if (entry.previewHome || event.button !== 0) return;
                dragId = entry.id;
                dragTarget = entry.id;
                pointerId = event.pointerId;
                interaction.setPointerCapture(pointerId);
            });
            interaction.addEventListener("pointermove", event => {
                if (pointerId !== event.pointerId || !dragId) return;
                const target = document.elementFromPoint(event.clientX, event.clientY)?.closest("[data-entry-id]");
                if (target) {
                    dragTarget = target.getAttribute("data-entry-id");
                    svg.querySelectorAll(".radial-preview-item").forEach(item => item.classList.toggle("is-drop-target", item.getAttribute("data-entry-id") === dragTarget));
                }
            });
            interaction.addEventListener("pointerup", event => {
                if (pointerId !== event.pointerId || !dragId) return;
                const target = document.elementFromPoint(event.clientX, event.clientY)?.closest("[data-entry-id]");
                const targetId = target?.getAttribute("data-entry-id");
                if (targetId && targetId !== dragId) callbacks.reorder(dragId, targetId);
                pointerId = null;
                dragId = null;
                dragTarget = null;
            });
            interaction.addEventListener("pointercancel", event => {
                if (pointerId !== event.pointerId) return;
                pointerId = null;
                dragId = null;
                dragTarget = null;
                svg.querySelectorAll(".radial-preview-item").forEach(item => item.classList.remove("is-drop-target"));
            });
            if (!radial.animatedHitTargets)
                fixedHitTargets.push(interaction);
        });
        svg.append(...fixedHitTargets);
        lastRender = performance.now();
        if (!motionAllowed()) {
            stop();
            const { width: reducedWidth, height: reducedHeight } = dimensions();
            const reducedPositions = targetPositions;
            svg.querySelectorAll(".radial-preview-item").forEach((group, index) => {
                const target = reducedPositions[index];
                if (target) group.setAttribute("transform", `translate(${target.x} ${target.y})`);
            });
        } else {
            schedule();
        }
    }

    function changePage(delta)
    {
        if (!config || !lastCompact || config.edgePolicy !== "flow")
            return;
        const count = Number(svg.dataset.flowPageCount) || 1;
        const next = clamp(pageIndex + delta, 0, count - 1);
        if (next === pageIndex)
            return;
        pageIndex = next;
        render(...lastRenderArguments);
    }

    function animate(now)
    {
        animationFrame = 0;
        if (!motionAllowed() || !config)
            return;
        const dt = Math.min(0.032, Math.max(0.001, (now - lastRender) / 1000));
        lastRender = now;
        let unsettled = false;
        const items = [...svg.querySelectorAll(".radial-preview-item")];
        const { width, height } = dimensions();
        const targets = targetPositions;
        items.forEach((group, index) => {
            const target = { x: Number(group.getAttribute("data-target-x")) || targets[index]?.x || width / 2, y: Number(group.getAttribute("data-target-y")) || targets[index]?.y || height / 2 };
            const transform = group.transform.baseVal.consolidate()?.matrix;
            const current = transform ? { x: transform.e, y: transform.f } : target;
            const velocity = velocities.get(entries[index]?.id) ?? { x: 0, y: 0 };
            const selected = entries[index]?.id === selectedId;
            const attraction = config.attraction * (selected ? 1.5 : 0.32);
            const spring = config.stiffness / config.mass;
            const effectiveSpring = spring * (0.25 + attraction);
            const damping = config.damping / config.mass;
            let repelX = 0;
            let repelY = 0;
            for (let otherIndex = 0; otherIndex < targets.length; ++otherIndex) {
                if (otherIndex === index) continue;
                const other = targets[otherIndex];
                const dx = target.x - other.x;
                const dy = target.y - other.y;
                const distance = Math.hypot(dx, dy) || 1;
                const minimum = config.nodeSize * Math.min(1, width / 520, height / 390) * 0.88;
                if (distance < minimum) {
                    const force = (minimum - distance) / minimum * config.repulsion * 55;
                    repelX += dx / distance * force;
                    repelY += dy / distance * force;
                }
            }
            const steps = Math.max(1, Math.ceil(dt / (1 / 240)));
            const step = dt / steps;
            const next = { ...current };
            const settleTarget = {
                x: target.x + repelX / effectiveSpring,
                y: target.y + repelY / effectiveSpring,
            };
            const dampingDecay = Math.exp(-damping * step);
            for (let substep = 0; substep < steps; ++substep) {
                velocity.x = (velocity.x + ((target.x - next.x) * effectiveSpring + repelX) * step) * dampingDecay;
                velocity.y = (velocity.y + ((target.y - next.y) * effectiveSpring + repelY) * step) * dampingDecay;
                velocity.x = clamp(velocity.x, -5000, 5000);
                velocity.y = clamp(velocity.y, -5000, 5000);
                next.x += velocity.x * step;
                next.y += velocity.y * step;
                if (!Number.isFinite(next.x) || !Number.isFinite(next.y) || !Number.isFinite(velocity.x) || !Number.isFinite(velocity.y)) {
                    next.x = settleTarget.x;
                    next.y = settleTarget.y;
                    velocity.x = 0;
                    velocity.y = 0;
                    break;
                }
            }
            const distanceToRest = Math.hypot(settleTarget.x - next.x, settleTarget.y - next.y);
            const speed = Math.hypot(velocity.x, velocity.y);
            if (distanceToRest < 0.6 && speed < 0.25) {
                next.x = settleTarget.x;
                next.y = settleTarget.y;
                velocity.x = 0;
                velocity.y = 0;
            } else {
                unsettled = true;
            }
            velocities.set(entries[index]?.id, velocity);
            group.setAttribute("transform", `translate(${next.x} ${next.y})`);
            group.style.setProperty("--hover-scale", String(config.hoverScale));
        });
        if (unsettled)
            schedule();
    }

    document.addEventListener("visibilitychange", () => document.hidden ? stop() : schedule());
    reducedMotion.addEventListener?.("change", () => motionAllowed() ? schedule() : stop());
    window.addEventListener("resize", () => { if (config && lastRenderArguments) render(...lastRenderArguments); });
    function centerView()
    {
        centerWhenVisible = true;
        requestAnimationFrame(centerArtboard);
    }

    return { render, stop, centerView };
}
