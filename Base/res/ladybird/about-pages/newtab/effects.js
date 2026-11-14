/* Portions adapted from Open Clank background effect algorithms.
 * Copyright (C) Open Clank contributors.
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * This new-tab-only module retains the corresponding renderer families while
 * removing application boot, preference storage, account, and remote emoji
 * update code. See the adjacent license and provenance note.
 */

export const OPEN_CLANK_EFFECT_PATTERNS = Object.freeze([
  'none', 'dots', 'clanker-routefield', 'clanker-kene-weave', 'clanker-lcars',
  'clanker-gem-drift', 'clanker-emoji-drift', 'clanker-matrix-rain', 'clanker-emoji-rain',
  'clanker-sweep', 'clanker-blueprint', 'synapse', 'rain', 'constellations', 'perlin-flow',
  'petals', 'sparkles', 'embers',
]);

const MAX_DPR = 1.75;
const MAX_PIXELS = 1_800_000;
const MAX_PARTICLES = 180;
const FRAME_INTERVAL = 1000 / 30;
const GLYPHS = ['✦', '✧', '◇', '◆', '○', '◌', '✺', '☼', '✿', '❋'];
const MATRIX_GLYPHS = 'アイウエオカキクケコサシスセソタチツテトナニヌネノハヒフヘホマミムメモヤユヨラリルレロワヲンABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789';

function finite(value, fallback, minimum, maximum) {
  const number = Number(value);
  return Number.isFinite(number) ? Math.min(maximum, Math.max(minimum, number)) : fallback;
}

function normalizePreferences(value = {}) {
  const pattern = OPEN_CLANK_EFFECT_PATTERNS.includes(value.pattern) ? value.pattern : 'none';
  const color = typeof value.color === 'string' && /^#[\da-f]{6}$/i.test(value.color) ? value.color : '';
  return {
    enabled: value.enabled === true,
    pattern,
    color,
    intensity: finite(value.intensity, 0.65, 0, 1),
    size: finite(value.size, 1, 0.25, 3),
  };
}

function themeInk(host, documentObject) {
  const explicit = normalizePreferences({ color: host.dataset.effectColor }).color;
  if (explicit) return explicit;
  const computed = documentObject.defaultView?.getComputedStyle(host).color;
  if (computed && computed !== 'rgba(0, 0, 0, 0)' && computed !== 'transparent') return computed;
  return '#62c7e8';
}

function seededParticles(count, width, height, random, scale = 1) {
  return Array.from({ length: count }, () => ({
    x: random() * width,
    y: random() * height,
    vx: (random() - 0.5) * 0.5 * scale,
    vy: (random() - 0.5) * 0.5 * scale,
    phase: random() * Math.PI * 2,
    radius: (1 + random() * 2.2) * scale,
    life: random(),
    hue: random(),
    glyph: GLYPHS[Math.floor(random() * GLYPHS.length)],
    ch: MATRIX_GLYPHS[Math.floor(random() * MATRIX_GLYPHS.length)],
    shape: Math.floor(random() * 4),
  }));
}

function drawFrame(context, state, now, reducedMotion) {
  const { width, height, preferences: pref, particles, random, color } = state;
  const alpha = pref.intensity * 0.72;
  const scale = pref.size;
  context.clearRect(0, 0, width, height);
  context.save();
  context.globalAlpha = alpha;
  context.strokeStyle = color;
  context.fillStyle = color;
  context.lineWidth = Math.max(0.7, scale);
  const t = reducedMotion ? 0 : now * 0.0002;
  const count = particles.length;
  const drawNetwork = (distance, wave = 0) => {
    for (let i = 0; i < count; i++) {
      const a = particles[i];
      for (let j = i + 1; j < count; j++) {
        const b = particles[j];
        const dx = a.x - b.x;
        const dy = a.y - b.y;
        if (dx * dx + dy * dy > distance * distance) continue;
        context.globalAlpha = alpha * (1 - Math.hypot(dx, dy) / distance) * (0.35 + wave);
        context.beginPath();
        context.moveTo(a.x, a.y);
        context.lineTo(b.x, b.y);
        context.stroke();
      }
    }
    context.globalAlpha = alpha;
  };
  const drift = (speed = 1) => {
    if (reducedMotion) return;
    for (const p of particles) {
      p.x += p.vx * speed * scale;
      p.y += p.vy * speed * scale;
      if (p.x < -12) p.x = width + 12;
      if (p.x > width + 12) p.x = -12;
      if (p.y < -12) p.y = height + 12;
      if (p.y > height + 12) p.y = -12;
    }
  };

  switch (pref.pattern) {
  case 'dots': {
    // The upstream selector is a static radial-gradient tile, not a canvas
    // animation. Match its 20px repeat and low-contrast dot treatment.
    const spacing = 20 * scale;
    context.globalAlpha = alpha * 0.05;
    for (let y = spacing / 2; y < height; y += spacing)
      for (let x = spacing / 2; x < width; x += spacing) {
        context.beginPath(); context.arc(x, y, Math.max(0.7, scale), 0, Math.PI * 2); context.fill();
      }
    break;
  }
  case 'clanker-routefield': {
    // Open Clank routefield adaptation: jittered orthogonal grid, gently bowed
    // quadratic routes, and a small persistent bead pool that travels on edges.
    const columns = Math.max(3, Math.min(8, Math.ceil(width / (210 * scale)) + 1));
    const rows = Math.max(3, Math.min(7, Math.ceil(height / (165 * scale)) + 1));
    const gapX = width / (columns - 1); const gapY = height / (rows - 1);
    const nodes = [];
    for (let row = 0; row < rows; row++) for (let column = 0; column < columns; column++) {
      const seed = row * 97 + column * 29;
      nodes.push({ x: column === 0 ? 0 : column === columns - 1 ? width : (column + 0.5 * Math.sin(seed)) * gapX,
        y: row === 0 ? 0 : row === rows - 1 ? height : (row + 0.5 * Math.cos(seed * 0.73)) * gapY });
    }
    const routes = [];
    const connect = (a, b, bend) => {
      const dx = b.x - a.x; const dy = b.y - a.y; const length = Math.hypot(dx, dy) || 1;
      routes.push({ a, b, cx: (a.x + b.x) / 2 - dy / length * bend, cy: (a.y + b.y) / 2 + dx / length * bend });
    };
    for (let row = 0; row < rows; row++) for (let column = 0; column < columns; column++) {
      const node = nodes[row * columns + column];
      if (column + 1 < columns) connect(node, nodes[row * columns + column + 1], (Math.sin(row * 13 + column * 7) * gapY) * 0.18);
      if (row + 1 < rows && (row + column) % 2 === 0) connect(node, nodes[(row + 1) * columns + column], (Math.cos(row * 9 + column * 5) * gapX) * 0.14);
    }
    context.lineWidth = Math.max(0.8, scale);
    for (const route of routes) {
      context.globalAlpha = alpha * 0.35; context.beginPath(); context.moveTo(route.a.x, route.a.y);
      context.quadraticCurveTo(route.cx, route.cy, route.b.x, route.b.y); context.stroke();
    }
    if (!state.routeBeads || state.routeBeads.length !== Math.min(48, Math.max(10, routes.length >> 1))) {
      const beadCount = Math.min(48, Math.max(10, routes.length >> 1));
      state.routeBeads = Array.from({ length: beadCount }, (_, index) => ({ route: index % routes.length, progress: random(), speed: 0.035 + random() * 0.05, direction: random() > 0.5 ? 1 : -1 }));
    }
    for (const bead of state.routeBeads) {
      const route = routes[bead.route];
      if (!reducedMotion) {
        bead.progress += bead.direction * bead.speed * (state.lastDelta || FRAME_INTERVAL) / 1000;
        if (bead.progress > 1 || bead.progress < 0) { bead.direction *= -1; bead.progress = Math.max(0, Math.min(1, bead.progress)); }
      }
      const u = bead.progress; const v = 1 - u;
      const x = v * v * route.a.x + 2 * v * u * route.cx + u * u * route.b.x;
      const y = v * v * route.a.y + 2 * v * u * route.cy + u * u * route.b.y;
      context.globalAlpha = alpha * 0.9; context.beginPath(); context.arc(x, y, 2.1 * scale, 0, Math.PI * 2); context.fill();
    }
    for (const node of nodes) { context.globalAlpha = alpha * 0.72; context.beginPath(); context.arc(node.x, node.y, 2.2 * scale, 0, Math.PI * 2); context.fill(); }
    break;
  }
  case 'synapse':
  case 'constellations': {
    drift(pref.pattern === 'synapse' ? 0.45 : 0.25);
    const distance = pref.pattern === 'constellations' ? 100 : 145;
    drawNetwork(distance, 0.25);
    for (const p of particles) {
      context.globalAlpha = alpha * (pref.pattern === 'constellations' ? 0.45 + 0.55 * Math.abs(Math.sin(t + p.phase)) : 0.78);
      context.beginPath(); context.arc(p.x, p.y, p.radius * (pref.pattern === 'synapse' ? 1.3 : 1), 0, Math.PI * 2); context.fill();
    }
    break;
  }
  case 'clanker-kene-weave': {
    // Kene weave uses the source motif's paired mirrored stair-step paths,
    // rotated junctions, and half-tile offset to make a continuous woven grid.
    const upper = [[0,.5],[.09,.5],[.09,.28],[.22,.28],[.22,.1],[.4,.1],[.4,.36],[.5,.36],[.5,.5],[.5,.64],[.6,.64],[.6,.9],[.78,.9],[.78,.72],[.91,.72],[.91,.5],[1,.5]];
    const lower = upper.map(([x,y]) => [x, 1-y]);
    const columns = Math.min(12, Math.max(2, Math.ceil(width / (220 * scale))));
    const rows = Math.min(8, Math.max(2, Math.ceil(height / (220 * scale))));
    const tileW = width / columns; const tileH = height / rows;
    const drawPath = (points, column, row, colorPhase, rotate = false) => {
      context.globalAlpha = alpha * (rotate ? 0.34 : 0.52);
      context.beginPath();
      points.forEach(([u,v], index) => {
        let x = (column + u) * tileW; let y = (row + v) * tileH;
        if (rotate) { const cx = (column + .5) * tileW; const cy = (row + .5) * tileH; const oldX=x-cx, oldY=y-cy; x=cx-oldY*tileW/tileH; y=cy+oldX*tileH/tileW; }
        if (!index) context.moveTo(x,y); else context.lineTo(x,y);
      });
      context.stroke();
      context.globalAlpha = alpha * 0.7;
      const junctionX = ((column + (rotate ? .5 : 0)) * tileW) % Math.max(1,width);
      const junctionY = ((row + .5) * tileH) % Math.max(1,height);
      context.beginPath(); context.arc(junctionX, junctionY, 2.1 * scale, 0, Math.PI*2); context.fill();
    };
    for (let row = -1; row <= rows; row++) for (let column = -1; column <= columns; column++) {
      drawPath(upper,column,row,0); drawPath(lower,column,row,2);
      drawPath(upper,column+.5,row+.5,3,true); drawPath(lower,column+.5,row+.5,1,true);
    }
    if (!reducedMotion) {
      const phase = (now * 0.00008) % 1;
      context.globalAlpha = alpha * 0.55;
      context.beginPath(); context.arc((phase * width), height * 0.5 + Math.sin(phase * Math.PI * 2) * tileH * .12, 3.2 * scale, 0, Math.PI*2); context.fill();
    }
    break;
  }
  case 'clanker-lcars': {
    const rail = Math.max(7, Math.min(22, Math.min(width, height) * 0.025)) * Math.max(0.7, scale);
    const armX = width * 0.28; const armY = height * 0.25;
    context.globalAlpha = alpha * 0.42;
    for (const corner of [{x:0,y:0,sx:1,sy:1},{x:width,y:height,sx:-1,sy:-1},{x:width,y:0,sx:-1,sy:1},{x:0,y:height,sx:1,sy:-1}]) {
      const short = Math.min(width,height) * 0.16;
      const lengthX = corner.sx === corner.sy ? armX : short;
      const lengthY = corner.sx === corner.sy ? armY : short;
      context.beginPath(); context.roundRect(corner.x + (corner.sx < 0 ? -lengthX : 0), corner.y + (corner.sy < 0 ? -rail : 0), lengthX, rail, rail/2); context.fill();
      context.beginPath(); context.roundRect(corner.x + (corner.sx < 0 ? -rail : 0), corner.y + (corner.sy < 0 ? -lengthY : 0), rail, lengthY, rail/2); context.fill();
    }
    const band = Math.max(5, 9 * scale);
    for (let i = 0; i < 7; i++) {
      const y = (height / 8) * (i + 0.5);
      const start = (i * 137) % Math.max(1, width * 0.75);
      const length = Math.min(width - start, width * (0.12 + ((i * 7) % 5) * 0.055));
      context.globalAlpha = alpha * (i % 2 ? 0.42 : 0.7);
      context.beginPath(); context.roundRect(start, y, length, band, band / 2); context.fill();
    }
    const scannerY = reducedMotion ? height * 0.5 : ((now * 0.035) % (height + 20)) - 10;
    context.globalAlpha = alpha * 0.45; context.fillRect(0, scannerY, width, 2 * scale);
    break;
  }
  case 'clanker-gem-drift': {
    drift(0.65);
    for (const p of particles) {
      const r = p.radius * (2 + Math.sin(t + p.phase) * 0.6) * scale;
      context.globalAlpha = alpha * 0.55;
      context.beginPath();
      if (p.shape === 0) { context.moveTo(p.x,p.y-r); context.lineTo(p.x+r*.8,p.y); context.lineTo(p.x,p.y+r); context.lineTo(p.x-r*.8,p.y); }
      else if (p.shape === 1) { context.moveTo(p.x-r*.78,p.y-r*.35); context.lineTo(p.x-r*.18,p.y-r); context.lineTo(p.x+r*.82,p.y-r*.42); context.lineTo(p.x+r*.58,p.y+r*.72); context.lineTo(p.x-r*.55,p.y+r*.9); }
      else if (p.shape === 2) { context.moveTo(p.x,p.y-r); context.lineTo(p.x+r*.9,p.y+r*.7); context.lineTo(p.x-r*.9,p.y+r*.7); }
      else { context.moveTo(p.x-r*.72,p.y-r*.58); context.lineTo(p.x+r*.42,p.y-r*.88); context.lineTo(p.x+r,p.y); context.lineTo(p.x+r*.35,p.y+r*.86); context.lineTo(p.x-r*.82,p.y+r*.52); }
      context.closePath(); context.stroke();
      context.beginPath(); context.moveTo(p.x,p.y-r*.7); context.lineTo(p.x,p.y); context.lineTo(p.x+r*.5,p.y+r*.34); context.stroke();
    }
    break;
  }
  case 'clanker-emoji-drift':
  case 'clanker-emoji-rain':
  case 'clanker-matrix-rain': {
    for (const p of particles) {
      if (!reducedMotion) {
        p.y += (pref.pattern === 'clanker-emoji-drift' ? p.vy : 0.55 + Math.abs(p.vy)) * scale;
        p.x += pref.pattern === 'clanker-emoji-drift' ? p.vx * scale : Math.sin(t + p.phase) * 0.12;
        if (p.y > height + 24) { p.y = -24; p.x = random() * width; }
      }
      context.globalAlpha = alpha * (0.35 + 0.55 * (0.5 + 0.5 * Math.sin(t + p.phase)));
      context.font = `${Math.max(9, (pref.pattern.includes('emoji') ? 17 : 14) * scale)}px system-ui, sans-serif`;
      context.fillText(pref.pattern === 'clanker-matrix-rain' ? p.ch : p.glyph, p.x, p.y);
    }
    break;
  }
  case 'clanker-sweep': {
    const y = reducedMotion ? height * 0.5 : ((now * 0.08) % (height * 1.5)) - height * 0.25;
    const gradient = context.createLinearGradient(0, y - 26 * scale, 0, y + 26 * scale);
    gradient.addColorStop(0, 'transparent'); gradient.addColorStop(0.5, color); gradient.addColorStop(1, 'transparent');
    context.globalAlpha = alpha * 0.38; context.fillStyle = gradient; context.fillRect(0, y - 26 * scale, width, 52 * scale);
    context.strokeStyle = color; context.globalAlpha = alpha * 0.72; context.beginPath(); context.moveTo(0, y); context.lineTo(width, y); context.stroke();
    break;
  }
  case 'clanker-blueprint':
  case 'clanker-sweep': {
    // The source blueprint is a layered color-band sweep with two node marks.
    // Its login-page CSS shares this status-sweep treatment; this canvas
    // version uses one theme ink to remain palette-independent.
    const sweepX = reducedMotion ? width * 0.5 : ((now * 0.012) % (width * 3.6)) - width * 1.35;
    const gradient = context.createLinearGradient(sweepX, 0, sweepX + width * 2.4, 0);
    gradient.addColorStop(0, 'transparent'); gradient.addColorStop(0.34, 'transparent');
    gradient.addColorStop(0.39, color); gradient.addColorStop(0.46, color);
    gradient.addColorStop(0.53, color); gradient.addColorStop(0.58, color);
    gradient.addColorStop(0.64, 'transparent'); gradient.addColorStop(1, 'transparent');
    context.globalAlpha = alpha * 0.3; context.fillStyle = gradient; context.fillRect(0, 0, width, height);
    for (const point of [{ x: width * 0.13, y: height * 0.24 }, { x: width * 0.82, y: height * 0.72 }]) {
      context.globalAlpha = alpha * 0.45; context.beginPath(); context.arc(point.x, point.y, 2 * scale, 0, Math.PI * 2); context.fill();
    }
    break;
  }
  case 'rain': {
    for (const p of particles) {
      if (!reducedMotion) { p.y += (4 + p.radius) * scale; p.x += 0.7 * scale; if (p.y > height + 30) { p.y = -30; p.x = random() * width; } }
      context.globalAlpha = alpha * 0.6; context.beginPath(); context.moveTo(p.x, p.y); context.lineTo(p.x - 5 * scale, p.y + 17 * scale); context.stroke();
    }
    break;
  }
  case 'perlin-flow': {
    for (let line = 0; line < 18; line++) {
      const baseY = height * (line + 1) / 19;
      context.globalAlpha = alpha * 0.45; context.beginPath();
      for (let x = 0; x <= width; x += 12) {
        const y = baseY + Math.sin(x * 0.006 + line * 0.7 + t) * 28 * scale + Math.sin(x * 0.015 - t * 0.8 + line) * 8 * scale;
        if (!x) context.moveTo(x, y); else context.lineTo(x, y);
      }
      context.stroke();
    }
    break;
  }
  case 'petals': {
    for (const p of particles) {
      if (!reducedMotion) { p.y += (0.35 + p.radius * 0.12) * scale; p.x += Math.sin(t + p.phase) * 0.7 * scale; if (p.y > height + 20) { p.y = -20; p.x = random() * width; } }
      context.save(); context.translate(p.x, p.y); context.rotate(Math.sin(t + p.phase) * 0.7);
      context.globalAlpha = alpha * 0.6; context.beginPath(); context.ellipse(0, 0, 3.2 * scale, 8 * scale, 0, 0, Math.PI * 2); context.fill(); context.restore();
    }
    break;
  }
  case 'sparkles':
  case 'embers': {
    for (const p of particles) {
      if (!reducedMotion) {
        p.y -= (pref.pattern === 'embers' ? 0.8 + p.radius * 0.3 : 0.05) * scale;
        p.x += Math.sin(t * 2 + p.phase) * (pref.pattern === 'embers' ? 0.4 : 0.1);
        if (p.y < -10) { p.y = height + 8; p.x = random() * width; }
      }
      const pulse = 0.25 + 0.75 * Math.abs(Math.sin(t * 3 + p.phase));
      context.globalAlpha = alpha * pulse * (pref.pattern === 'embers' ? 0.72 : 0.9);
      if (pref.pattern === 'sparkles') {
        const r = p.radius * scale * pulse;
        context.beginPath(); context.moveTo(p.x - r * 2, p.y); context.lineTo(p.x + r * 2, p.y);
        context.moveTo(p.x, p.y - r * 2); context.lineTo(p.x, p.y + r * 2); context.stroke();
      } else {
        context.beginPath(); context.arc(p.x, p.y, p.radius * scale * pulse, 0, Math.PI * 2); context.fill();
      }
    }
    break;
  }
  }
  context.restore();
}

export function createDashboardEffect({ host, preferences, windowObject = globalThis.window, documentObject = globalThis.document, matchMedia = query => windowObject.matchMedia(query) } = {}) {
  if (!host || !windowObject || !documentObject) throw new TypeError('An effect host and browser document are required.');
  let canvas = null;
  let context = null;
  const ensureCanvas = () => {
    if (canvas && context) return true;
    canvas = documentObject.createElement('canvas');
    canvas.className = 'dashboard-effect-canvas';
    canvas.setAttribute('aria-hidden', 'true');
    Object.assign(canvas.style, { position: 'absolute', inset: '0', width: '100%', height: '100%', pointerEvents: 'none' });
    host.append(canvas);
    context = canvas.getContext('2d', { alpha: true, desynchronized: true });
    if (context) return true;
    canvas.remove(); canvas = null; context = null;
    return false;
  };
  const removeCanvas = () => { canvas?.remove(); canvas = null; context = null; state = null; };
  const random = Math.random;
  let current = normalizePreferences(preferences);
  let visible = true;
  let disposed = false;
  let raf = 0;
  let lastFrame = 0;
  let width = 1;
  let height = 1;
  let state;
  let mediaQuery;
  let resizeObserver;

  function resize() {
    if (!current.enabled || current.pattern === 'none' || !visible || documentObject.hidden)
      return;
    if (!ensureCanvas()) return;
    const bounds = host.getBoundingClientRect();
    width = Math.max(1, Math.floor(bounds.width));
    height = Math.max(1, Math.floor(bounds.height));
    const requestedDpr = Math.min(MAX_DPR, Math.max(1, windowObject.devicePixelRatio || 1));
    const areaLimitedDpr = Math.sqrt(MAX_PIXELS / (width * height));
    const dpr = Math.min(requestedDpr, areaLimitedDpr);
    canvas.width = Math.max(1, Math.floor(width * dpr));
    canvas.height = Math.max(1, Math.floor(height * dpr));
    context.setTransform(dpr, 0, 0, dpr, 0, 0);
    const count = Math.min(MAX_PARTICLES, Math.max(24, Math.floor((width * height) / (8500 / current.size))));
    state = { width, height, preferences: current, particles: seededParticles(count, width, height, random, current.size), random, color: themeInk(host, documentObject) };
    if (current.enabled && current.pattern !== 'none') drawFrame(context, state, 0, true);
    else context.clearRect(0, 0, width, height);
  }

  function shouldRun() {
    return !disposed && visible && current.enabled && current.pattern !== 'none' && !documentObject.hidden && !mediaQuery?.matches;
  }

  function stop() {
    if (raf) windowObject.cancelAnimationFrame(raf);
    raf = 0;
  }

  function frame(timestamp) {
    raf = 0;
    if (!shouldRun()) return;
    if (timestamp - lastFrame >= FRAME_INTERVAL) {
      const elapsed = lastFrame ? Math.min(80, timestamp - lastFrame) : FRAME_INTERVAL;
      lastFrame = timestamp;
      drawFrame(context, state, timestamp, false);
      // The capped delta prevents long background pauses from causing jumps.
      state.lastDelta = elapsed;
    }
    raf = windowObject.requestAnimationFrame(frame);
  }

  function reconcile() {
    stop();
    lastFrame = 0;
    if (!current.enabled || current.pattern === 'none') {
      removeCanvas();
      return;
    }
    if (!visible || documentObject.hidden) return;
    resize();
    if (context && shouldRun()) raf = windowObject.requestAnimationFrame(frame);
  }

  const visibilityChanged = () => reconcile();
  const reducedMotionChanged = () => reconcile();
  mediaQuery = matchMedia?.('(prefers-reduced-motion: reduce)');
  mediaQuery?.addEventListener?.('change', reducedMotionChanged);
  documentObject.addEventListener('visibilitychange', visibilityChanged);
  windowObject.addEventListener('resize', resize);
  const ResizeObserverClass = windowObject.ResizeObserver;
  if (typeof ResizeObserverClass === 'function') {
    resizeObserver = new ResizeObserverClass(resize);
    resizeObserver.observe(host);
  }
  if (current.enabled && current.pattern !== 'none') {
    resize();
    if (shouldRun()) raf = windowObject.requestAnimationFrame(frame);
  }

  return {
    updatePreferences(next) { current = normalizePreferences(next); reconcile(); },
    setVisible(value) { visible = value === true; reconcile(); },
    dispose() {
      if (disposed) return;
      disposed = true; stop(); resizeObserver?.disconnect();
      mediaQuery?.removeEventListener?.('change', reducedMotionChanged);
      documentObject.removeEventListener('visibilitychange', visibilityChanged);
      windowObject.removeEventListener('resize', resize);
      removeCanvas();
    },
  };
}
