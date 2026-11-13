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

function clamp(value, minimum, maximum)
{
    return Math.max(minimum, Math.min(maximum, value));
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
    if (radial.edgePolicy === "fit") {
        const extentX = Math.max(1, ...positions.map(position => Math.abs(position.x - center.x)));
        const extentY = Math.max(1, ...positions.map(position => Math.abs(position.y - center.y)));
        const scale = Math.min(1, Math.max(0.1, (width / 2 - margin) / extentX), Math.max(0.1, (height / 2 - margin) / extentY));
        return positions.map(position => ({ x: center.x + (position.x - center.x) * scale, y: center.y + (position.y - center.y) * scale }));
    }
    return positions.map(position => ({ x: clamp(position.x, margin, width - margin), y: clamp(position.y, margin, height - margin) }));
}

export function createRadialPreview(svg, callbacks)
{
    let config = null;
    let entries = [];
    let selectedId = null;
    let submenu = false;
    let animationFrame = 0;
    let visible = false;
    let pointerId = null;
    let dragId = null;
    let dragTarget = null;
    let centerWhenVisible = true;
    let lastRender = 0;
    const velocities = new Map();
    const observer = new IntersectionObserver(records => {
        visible = records.some(record => record.isIntersecting && record.intersectionRatio > 0);
        if (visible)
            schedule();
        else
            stop();
    });
    observer.observe(svg);

    function motionAllowed()
    {
        return visible && !document.hidden && config?.motionEnabled && !(config.respectReducedMotion && reducedMotion.matches);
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

    function dimensions()
    {
        const box = svg.getBoundingClientRect();
        return { width: Math.max(1, box.width), height: Math.max(1, box.height) };
    }

    function resizeArtboard(radial, items, isSubmenu)
    {
        const viewport = svg.parentElement;
        const width = Math.max(1, viewport.clientWidth || 520);
        const height = Math.max(1, viewport.clientHeight || 390);
        const size = canvasSize(radial, items.length, isSubmenu, width, height);
        svg.style.width = size.width + "px";
        svg.style.height = size.height + "px";
    }

    function centerArtboard()
    {
        const viewport = svg.parentElement;
        if (!viewport?.clientWidth || !viewport?.clientHeight)
            return;
        viewport.scrollLeft = Math.max(0, (viewport.scrollWidth - viewport.clientWidth) / 2);
        viewport.scrollTop = Math.max(0, (viewport.scrollHeight - viewport.clientHeight) / 2);
        centerWhenVisible = false;
    }

    const artboardResizeObserver = typeof ResizeObserver === "function"
        ? new ResizeObserver(() => { if (centerWhenVisible) centerArtboard(); })
        : null;
    artboardResizeObserver?.observe(svg.parentElement);

    function render(radial, items, chosenId, _context, isSubmenu)
    {
        config = radial;
        entries = items;
        selectedId = chosenId;
        submenu = isSubmenu;
        resizeArtboard(config, entries, submenu);
        const { width, height } = dimensions();
        const positions = layoutPositions(config, entries, width, height, submenu);
        const scale = Math.min(1, width / 520, height / 390);
        const center = { x: width / 2, y: height / 2 };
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
        svg.setAttribute("aria-label", "Non-executing radial menu preview");
        svg.style.setProperty("--preview-opacity", String(radial.menuOpacity));
        svg.style.setProperty("--preview-dim", String(radial.dimOpacity));
        const veil = node("rect", { x: 0, y: 0, width, height, class: "radial-preview-veil" });
        svg.append(veil);
        svg.append(node("circle", { cx: center.x, cy: center.y, r: Math.max(8, radial.deadZone * scale), class: "radial-preview-dead-zone" }));
        const centerAction = submenu || radial.centerAction === "cancel";
        const centerNode = node("circle", { cx: center.x, cy: center.y, r: Math.max(17, radial.nodeSize * scale * 0.38), class: "radial-preview-center", role: centerAction ? "button" : "img", tabindex: centerAction ? 0 : -1, "aria-label": submenu ? (radial.centerAction === "cancel" ? "Cancel preview" : "Back to parent") : (radial.centerAction === "cancel" ? "Dismiss preview" : "Preview origin") });
        const activateCenter = () => {
            if (submenu && radial.centerAction !== "cancel") callbacks.back();
            else if (radial.centerAction === "cancel") callbacks.cancel?.();
        };
        centerNode.addEventListener("click", activateCenter);
        centerNode.addEventListener("keydown", event => {
            if (event.key === "Enter" || event.key === " ") { event.preventDefault(); activateCenter(); }
        });
        svg.append(centerNode);
        svg.append(node("text", { x: center.x, y: center.y + 4, class: "radial-preview-center-label", "text-anchor": "middle" }, submenu ? (radial.centerAction === "cancel" ? "Cancel" : "Back") : (radial.centerAction === "cancel" ? "Cancel" : "Origin")));
        entries.forEach((entry, index) => {
            const position = positions[index] ?? center;
            const initial = previousPositions.get(entry.id) ?? center;
            const group = node("g", { class: `radial-preview-item${entry.previewOnly ? " is-native-sample" : ""}`, transform: `translate(${initial.x} ${initial.y})`, "data-target-x": position.x, "data-target-y": position.y, "aria-hidden": entry.previewOnly || !radial.animatedHitTargets, tabindex: !entry.previewOnly && radial.animatedHitTargets ? 0 : -1, role: !entry.previewOnly && radial.animatedHitTargets ? "button" : "presentation", "data-entry-id": entry.previewOnly ? undefined : entry.id, "aria-pressed": !entry.previewOnly && entry.id === selectedId, "aria-label": entry.kind === "command" && !entry.available ? `${entry.label || entry.command}, unavailable` : (entry.label || entry.command || entry.url || "Untitled shortcut") });
            group.style.setProperty("--hover-scale", String(radial.hoverScale));
            group.append(node("circle", { r: clamp(radial.nodeSize * scale / 2, 14, 54), class: "radial-preview-node" }));
            const marker = entry.kind === "submenu" ? "›" : entry.kind === "url" ? "↗" : entry.available === false ? "?" : "•";
            group.append(node("text", { x: 0, y: 5, class: "radial-preview-glyph", "text-anchor": "middle" }, marker));
            if (radial.showLabels) {
                const label = entry.label || entry.command || entry.url || (entry.kind === "submenu" ? "Folder" : "Untitled");
                const max = Math.max(8, Math.min(entries.length > 10 ? 12 : 80, Math.floor(radial.labelWidth / 7)));
                const display = label.length > max ? `${label.slice(0, max - 1)}…` : label;
                group.append(node("text", { x: radial.nodeSize * scale * 0.56, y: 4, class: "radial-preview-label" }, display));
            }
            if (!entry.previewOnly && (entry.id === selectedId || entry.id === dragTarget))
                group.classList.add("is-selected");
            if (entry.available === false)
                group.classList.add("is-unavailable");
            svg.append(group);
            if (entry.previewOnly)
                return;
            const interaction = radial.animatedHitTargets ? group : node("circle", { cx: position.x, cy: position.y, r: clamp(radial.nodeSize * scale * 0.72, 18, 66), class: "radial-preview-hit-target", tabindex: 0, role: "button", "data-entry-id": entry.id, "aria-pressed": entry.id === selectedId, "aria-label": entry.kind === "command" && !entry.available ? `${entry.label || entry.command}, unavailable` : (entry.label || entry.command || entry.url || "Untitled shortcut") });
            interaction.addEventListener("pointerenter", () => group.classList.add("is-hovered"));
            interaction.addEventListener("pointerleave", () => group.classList.remove("is-hovered"));
            interaction.addEventListener("click", event => {
                event.stopPropagation();
                if (event.detail > 1 && entry.kind === "submenu" && selectedId === entry.id)
                    callbacks.enter(entry.id);
                else
                    callbacks.select(entry.id);
            });
            interaction.addEventListener("keydown", event => {
                if (event.key === "Enter" || event.key === " ") { event.preventDefault(); callbacks.select(entry.id); }
                if (event.key === "ArrowRight" && entry.kind === "submenu") { event.preventDefault(); callbacks.enter(entry.id); }
                if (event.key === "ArrowLeft" && submenu) { event.preventDefault(); callbacks.back(); }
            });
            interaction.addEventListener("pointerdown", event => {
                if (event.button !== 0) return;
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
            const reducedPositions = layoutPositions(config, entries, reducedWidth, reducedHeight, submenu);
            svg.querySelectorAll(".radial-preview-item").forEach((group, index) => {
                const target = reducedPositions[index];
                if (target) group.setAttribute("transform", `translate(${target.x} ${target.y})`);
            });
        } else {
            schedule();
        }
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
        const targets = layoutPositions(config, entries, width, height, submenu);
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
    window.addEventListener("resize", () => { if (config) render(config, entries, selectedId, "page", submenu); });
    function centerView()
    {
        centerWhenVisible = true;
        requestAnimationFrame(centerArtboard);
    }

    return { render, stop, centerView };
}
