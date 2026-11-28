/* Portions adapted from Open Clank background effect algorithms.
 * Copyright (C) Open Clank contributors.
 * SPDX-License-Identifier: AGPL-3.0-only
 *
 * This new-tab-only module retains the corresponding renderer families while
 * removing application boot, preference storage, account, and remote emoji
 * update code. See the adjacent license and provenance note.
 */

import { getBackgroundControls, normalizeBackgroundControls } from '../background-controls.js';
import { STANDARD_EMOJI_FILES, SYSTEM_EMOJI_GLYPHS } from './emoji-catalog.js';

export const OPEN_CLANK_EFFECT_PATTERNS = Object.freeze([
  'none', 'dots', 'clanker-routefield', 'clanker-kene-weave',
  'clanker-gem-drift', 'clanker-emoji-drift', 'clanker-matrix-rain', 'clanker-emoji-rain',
  'clanker-blueprint', 'synapse', 'rain', 'constellations', 'perlin-flow',
  'petals', 'sparkles', 'embers',
]);

/* Faithful local copy of Open Clank's Junction splash-rain core.
 * Upstream Open Clank path: static/js/graphics/junction-rain.js
 * Source SHA-256: 789a7f98d32d3f08eebbff7495e0f7c8273594d55d9ab5ea42a38486ec48a9d7
 * Open Clank project license: AGPL-3.0-only (see LICENSE.open-clank).
 */
const JUNCTION_RAIN_DEFAULTS = Object.freeze({
  quantity: 4, // Junction registry is 6.3; its source clamp makes 4 effective.
  speed: 1.6,
  flicker: .27,
  spread: 1,
  rainDown: true,
  reverseChance: 0,
  rareUpward: true,
  waves: false,
  sideBounce: true,
  charVariety: 1,
  minOpacity: .2,
  maxOpacity: 1,
  sizeVariance: .45,
  colorVariance: 0,
  bounce: 1.3,
  gravity: .2,
  collisionForce: 2.2,
  emojiMix: false,
  emojiRarity: 10000000,
});

const JUNCTION_KATAKANA = 'アイウエオカキクケコサシスセソタチツテトナニヌネノハヒフヘホマミムメモヤユヨラリルレロワヲン';
const JUNCTION_MATRIX = 'ABCDEFGHIJKLMNOPQRSTUVWXYZabcdefghijklmnopqrstuvwxyz0123456789@#$%^&*()_+-=[]{}|;:,.<>?/~`';
const JUNCTION_RARE_UPWARD_PROBABILITY = 1 / 10000;

const LOCAL_EMOJI_INVALIDATORS = new Set();
const MAX_OWNED_WIDGET_OBSTACLES = 48;
const MAX_OWNED_WIDGET_COVERAGE = .55;
const MAX_KENE_TRAIL_SEGMENTS = 4096;
const MAX_EMOJI_SPRITE_PIXELS = 1_720_000;
const MAX_EMOJI_SPRITE_ENTRIES = 192;
const MAX_EMOJI_IMAGE_LOADS = 8;
const EMOJI_DRIFT_IMAGE_LOADS = 3;
const EMOJI_DRIFT_PREVIEW_SLOTS = 64;
const MAX_EMOJI_SPRITE_SIDE = 96;
const MAX_EMOJI_GLOW_SPRITES = 16;
const KENE_TRAIL_LIFETIME_MS = 2600;

function createEmojiLoadRepaintGate({ requestFrame, cancelFrame, canPaint, isContinuous, paint }) {
  let pendingFrame = 0;
  return {
    invalidate() {
      if (!canPaint() || isContinuous() || pendingFrame) return;
      pendingFrame = requestFrame(() => {
        pendingFrame = 0;
        if (canPaint() && !isContinuous()) paint();
      });
    },
    cancel() {
      if (!pendingFrame) return;
      cancelFrame(pendingFrame);
      pendingFrame = 0;
    },
  };
}

function localEmojiAssetList(sceneSeed) {
  const kitchen = Array.from({ length: 512 }, (_, index) => {
    const seed = (Math.imul(index + 1, 0x9e3779b9) + sceneSeed) >>> 0;
    const file = `pack/${seed}.webp`;
    return { kind: 'kitchen', file, key: file };
  });
  return [...STANDARD_EMOJI_FILES.map(file => ({ kind: 'standard', file, key: file })), ...kitchen];
}

function createEmojiSpriteCache(documentObject, loadLimit = MAX_EMOJI_IMAGE_LOADS) {
  const spriteCache = new Map();
  const nativeSprites = new Map();
  const ImageClass = documentObject?.defaultView?.Image;
  let loading = 0;
  let lastActivity = -Infinity;
  let spritePixels = 0;
  let closed = false;
  const glowSprites = new Map();

  const touch = (key, entry) => { spriteCache.delete(key); spriteCache.set(key, entry); };
  const evict = (requiredPixels = 0) => {
    while (spriteCache.size >= MAX_EMOJI_SPRITE_ENTRIES || spritePixels + requiredPixels > MAX_EMOJI_SPRITE_PIXELS) {
      let evicted = false;
      for (const [key, entry] of spriteCache) {
        if (entry.status === 'loading') continue;
        spriteCache.delete(key);
        spritePixels -= entry.pixels || 0;
        evicted = true;
        break;
      }
      if (!evicted) break;
    }
  };

  const get = asset => {
    if (!asset || typeof ImageClass !== 'function') return null;
    const existing = spriteCache.get(asset.key);
    if (existing) {
      touch(asset.key, existing);
      return existing.status === 'ready' ? existing : null;
    }
    if (loading >= loadLimit) return null;
    evict();
    if (spriteCache.size >= MAX_EMOJI_SPRITE_ENTRIES) return null;
    const entry = { status: 'loading', pixels: 0, canvas: null, width: 0, height: 0 };
    spriteCache.set(asset.key, entry);
    const image = new ImageClass();
    image.decoding = 'async';
    loading += 1;
    lastActivity = documentObject.defaultView?.performance?.now?.() ?? Date.now();
    image.onload = () => {
      loading -= 1;
      lastActivity = documentObject.defaultView?.performance?.now?.() ?? Date.now();
      if (closed) return;
      if (spriteCache.get(asset.key) !== entry || !image.naturalWidth || !image.naturalHeight) {
        LOCAL_EMOJI_INVALIDATORS.forEach(invalidate => invalidate());
        return;
      }
      const scale = Math.min(MAX_EMOJI_SPRITE_SIDE / image.naturalWidth, MAX_EMOJI_SPRITE_SIDE / image.naturalHeight);
      const canvas = documentObject.createElement('canvas');
      canvas.width = Math.max(1, Math.ceil(image.naturalWidth * scale));
      canvas.height = Math.max(1, Math.ceil(image.naturalHeight * scale));
      const paint = canvas.getContext('2d');
      if (!paint) {
        entry.status = 'failed';
      } else {
        paint.drawImage(image, 0, 0, canvas.width, canvas.height);
        const pixels = canvas.width * canvas.height;
        evict(pixels);
        entry.canvas = canvas;
        entry.width = canvas.width;
        entry.height = canvas.height;
        entry.pixels = pixels;
        entry.status = 'ready';
        spritePixels += pixels;
      }
      LOCAL_EMOJI_INVALIDATORS.forEach(invalidate => invalidate());
    };
    image.onerror = () => {
      loading -= 1;
      lastActivity = documentObject.defaultView?.performance?.now?.() ?? Date.now();
      if (closed) return;
      entry.status = 'failed';
      LOCAL_EMOJI_INVALIDATORS.forEach(invalidate => invalidate());
    };
    image.src = new URL(`./emoji-assets/${asset.file}`, import.meta.url).href;
    return null;
  };

  const glow = color => {
    if (glowSprites.has(color)) {
      const sprite = glowSprites.get(color);
      glowSprites.delete(color);
      glowSprites.set(color, sprite);
      return sprite;
    }
    const canvas = documentObject.createElement('canvas');
    canvas.width = 64;
    canvas.height = 64;
    const paint = canvas.getContext('2d');
    if (!paint) return null;
    const gradient = paint.createRadialGradient(32, 32, 2, 32, 32, 32);
    gradient.addColorStop(0, `${color}70`);
    gradient.addColorStop(.42, `${color}35`);
    gradient.addColorStop(1, `${color}00`);
    paint.fillStyle = gradient;
    paint.fillRect(0, 0, 64, 64);
    const sprite = { canvas, width: 64, height: 64 };
    if (glowSprites.size >= MAX_EMOJI_GLOW_SPRITES) glowSprites.delete(glowSprites.keys().next().value);
    glowSprites.set(color, sprite);
    return sprite;
  };

  const native = (glyph, color) => {
    const key = `${color}:${glyph}`;
    if (nativeSprites.has(key)) return nativeSprites.get(key);
    if (nativeSprites.size >= MAX_PARTICLES) return null;
    const canvas = documentObject.createElement('canvas');
    canvas.width = canvas.height = 48;
    const paint = canvas.getContext('2d');
    if (!paint) return null;
    paint.font = '36px emoji, system-ui, sans-serif';
    paint.textAlign = 'center';
    paint.textBaseline = 'middle';
    paint.fillStyle = color;
    paint.fillText(glyph, 24, 24);
    const sprite = { canvas, width: 48, height: 48 };
    nativeSprites.set(key, sprite);
    return sprite;
  };

  return {
    get,
    glow,
    native,
    clear() {
      closed = true;
      spriteCache.clear();
      glowSprites.clear();
      nativeSprites.clear();
      spritePixels = 0;
    },
    get pixelCount() { return spritePixels; },
    get entryCount() { return spriteCache.size; },
    get isWarming() {
      const now = documentObject.defaultView?.performance?.now?.() ?? Date.now();
      return loading > 0 || now - lastActivity < 250;
    },
  };
}

function createEmojiDeck(items, seed) {
  let cycle = 0;
  let order = [];
  let cursor = 0;
  const refill = () => {
    order = items.slice();
    let state = (Math.floor(seed * 65537 + cycle * 2654435761) >>> 0) || 1;
    const random = () => { state = (state * 1664525 + 1013904223) >>> 0; return state / 0x100000000; };
    for (let index = order.length - 1; index > 0; index--) {
      const selected = Math.floor(random() * (index + 1));
      [order[index], order[selected]] = [order[selected], order[index]];
    }
    cursor = 0;
    cycle++;
  };
  return {
    next() {
      if (!items.length) return null;
      if (cursor >= order.length) refill();
      if (!order.length) refill();
      return order[cursor++];
    },
  };
}

function createEmojiDecks(assets, controls, seed) {
  const standard = assets.filter(asset => asset.kind === 'standard');
  const kitchen = assets.filter(asset => asset.kind === 'kitchen');
  if (controls.useOneEmojiPool) return { unified: createEmojiDeck([...standard, ...kitchen], seed), standard: null, kitchen: null };
  return { unified: null, standard: createEmojiDeck(standard, seed + 101), kitchen: createEmojiDeck(kitchen, seed + 211) };
}

function chooseEmojiArtwork(decks, controls, random) {
  if (!decks) return null;
  if (decks.unified) return decks.unified.next();
  const deck = random() < controls.emojiKitchenLikelihood ? decks.kitchen : decks.standard;
  return deck?.next() || null;
}

function createOwnedWidgetObstacleCache(documentObject, host) {
  let rectangles = [];
  const observedElements = new Set();
  let hostRect = null;
  const resizeObserver = typeof documentObject?.defaultView?.ResizeObserver === 'function'
    ? new documentObject.defaultView.ResizeObserver(() => refresh()) : null;
  const refresh = () => {
    hostRect = host?.getBoundingClientRect?.() || null;
    rectangles = [];
    const nextObserved = new Set();
    if (!hostRect || hostRect.width <= 0 || hostRect.height <= 0 || !documentObject?.querySelectorAll) {
      for (const element of observedElements) resizeObserver?.unobserve(element);
      observedElements.clear();
      return;
    }
    const hostArea = hostRect.width * hostRect.height;
    const widgets = documentObject.querySelectorAll('.widget-grid > .widget');
    for (const element of widgets) {
      if (rectangles.length >= MAX_OWNED_WIDGET_OBSTACLES) break;
      const style = documentObject.defaultView?.getComputedStyle?.(element);
      if (!style || style.display === 'none' || style.visibility === 'hidden') continue;
      const rect = element.getBoundingClientRect();
      const left = Math.max(hostRect.left, rect.left), top = Math.max(hostRect.top, rect.top);
      const right = Math.min(hostRect.right, rect.right), bottom = Math.min(hostRect.bottom, rect.bottom);
      const width = right - left, height = bottom - top;
      if (width < 8 || height < 8 || width * height > hostArea * MAX_OWNED_WIDGET_COVERAGE) continue;
      rectangles.push({ left: left - hostRect.left, top: top - hostRect.top,
        right: right - hostRect.left, bottom: bottom - hostRect.top });
      nextObserved.add(element);
    }
    for (const element of observedElements) {
      if (!nextObserved.has(element)) {
        resizeObserver?.unobserve(element);
        observedElements.delete(element);
      }
    }
    for (const element of nextObserved) {
      if (!observedElements.has(element)) {
        resizeObserver?.observe(element);
        observedElements.add(element);
      }
    }
  };
  refresh();
  const MutationObserverClass = documentObject?.defaultView?.MutationObserver;
  let observedRoot = null;
  const mutationObserver = typeof MutationObserverClass === 'function' && documentObject.body
    ? new MutationObserverClass(() => {
      const nextRoot = documentObject.querySelector?.('.widget-grid') || documentObject.body;
      if (nextRoot !== observedRoot) {
        mutationObserver.disconnect(); observedRoot = nextRoot;
        mutationObserver.observe(observedRoot, { childList: true, subtree: true,
          attributes: true, attributeFilter: ['class', 'style', 'hidden'] });
      }
      refresh();
    }) : null;
  observedRoot = documentObject.querySelector?.('.widget-grid') || documentObject.body;
  mutationObserver?.observe(observedRoot, { childList: true, subtree: true,
    attributes: true, attributeFilter: ['class', 'style', 'hidden'] });
  return {
    refresh,
    hitAt(x, y, radius = 0) {
      for (const rect of rectangles) {
        if (x + radius >= rect.left && x - radius <= rect.right
            && y + radius >= rect.top && y - radius <= rect.bottom) return rect;
      }
      return null;
    },
    dispose() { mutationObserver?.disconnect(); resizeObserver?.disconnect(); rectangles = []; },
  };
}

function clamp(value, low, high) {
  return Math.max(low, Math.min(high, Number(value)));
}

function number(value, fallback) {
  const parsed = Number(value);
  return Number.isFinite(parsed) ? parsed : fallback;
}

function graphemes(value) {
  if (typeof Intl !== 'undefined' && Intl.Segmenter) {
    const segmenter = new Intl.Segmenter(undefined, { granularity: 'grapheme' });
    return Array.from(segmenter.segment(String(value || '')), item => item.segment);
  }
  return Array.from(String(value || ''));
}

function sourceControls(raw = {}) {
  const minOpacity = clamp(number(raw.minOpacity, JUNCTION_RAIN_DEFAULTS.minOpacity), .02, 1);
  return {
    quantity: clamp(number(raw.quantity, JUNCTION_RAIN_DEFAULTS.quantity), .3, 4),
    speed: clamp(number(raw.speed, JUNCTION_RAIN_DEFAULTS.speed), .1, 4),
    flicker: clamp(number(raw.flicker, JUNCTION_RAIN_DEFAULTS.flicker), 0, 1),
    spread: clamp(number(raw.spread, JUNCTION_RAIN_DEFAULTS.spread), 0, 4),
    rainDown: raw.rainDown == null ? JUNCTION_RAIN_DEFAULTS.rainDown : !!raw.rainDown,
    reverseChance: clamp(number(raw.reverseChance, JUNCTION_RAIN_DEFAULTS.reverseChance), 0, 100),
    rareUpward: raw.rareUpward == null ? JUNCTION_RAIN_DEFAULTS.rareUpward : !!raw.rareUpward,
    waves: !!raw.waves,
    sideBounce: raw.sideBounce == null ? JUNCTION_RAIN_DEFAULTS.sideBounce : !!raw.sideBounce,
    charVariety: clamp(number(raw.charVariety, JUNCTION_RAIN_DEFAULTS.charVariety), .05, 1),
    minOpacity,
    maxOpacity: clamp(number(raw.maxOpacity, JUNCTION_RAIN_DEFAULTS.maxOpacity), minOpacity, 1),
    sizeVariance: clamp(number(raw.sizeVariance, JUNCTION_RAIN_DEFAULTS.sizeVariance), 0, 1.4),
    colorVariance: clamp(number(raw.colorVariance, JUNCTION_RAIN_DEFAULTS.colorVariance), 0, 1),
    bounce: clamp(number(raw.bounce, JUNCTION_RAIN_DEFAULTS.bounce), 0, 3),
    gravity: clamp(number(raw.gravity, JUNCTION_RAIN_DEFAULTS.gravity), .1, 4),
    collisionForce: clamp(number(raw.collisionForce, JUNCTION_RAIN_DEFAULTS.collisionForce), 0, 4),
    emojiMix: !!raw.emojiMix,
    emojiRarity: Math.max(1, Math.round(number(raw.emojiRarity, JUNCTION_RAIN_DEFAULTS.emojiRarity))),
    useOneEmojiPool: raw.useOneEmojiPool == null ? true : !!raw.useOneEmojiPool,
    emojiKitchenLikelihood: clamp(number(raw.emojiKitchenLikelihood, 50) / 100, 0, 1),
  };
}

function sourceCharset(mode, charset, emojiCharset) {
  if (mode === 'emoji') return emojiCharset;
  if (charset === 'matrix') return graphemes(JUNCTION_MATRIX);
  return graphemes(JUNCTION_KATAKANA);
}

function sourceVariety(charset, charVariety) {
  const count = Math.max(1, Math.ceil(charset.length * charVariety));
  return charset.slice(0, count);
}

function directionForSpawn(controls, random) {
  let goesDown = controls.rainDown;
  if (random() < controls.reverseChance / 100) goesDown = !goesDown;
  // Open Clank host adaptation: Junction had no equivalent rare control.
  const rare = controls.rareUpward && random() < JUNCTION_RARE_UPWARD_PROBABILITY;
  if (rare) goesDown = !goesDown;
  return { goesDown, direction: goesDown ? 1 : -1, rare };
}

// Direct port of splashEntryY; only the name `canvas` becomes scene bounds.
function splashEntryY(scene, controls, goesDown, random) {
  const bandBase = controls.waves ? scene.height * .25 : scene.height;
  const band = bandBase * controls.spread * random();
  return goesDown
    ? (-scene.fontSize * (.5 + random() * .5) - band)
    : (scene.height + scene.fontSize * (.5 + random() * .5) + band);
}

// Direct port of randomSplashChar without Junction's VS Code message/setting side effect.
function randomSplashChar(scene, controls, random) {
  if (controls.emojiMix && scene.mode !== 'emoji' && random() < 1 / controls.emojiRarity) {
    return scene.emojiCharset[Math.floor(random() * scene.emojiCharset.length)] || scene.charset[0] || '◆';
  }
  return scene.variety[Math.floor(random() * scene.variety.length)] || scene.charset[0] || '◆';
}

// Direct port of assignSplashStyle. Palette choice and RGB shift are consumed
// by the Open Clank adapter; the renderer always receives a hex colour plus alpha.
function assignSplashStyle(drop, scene, controls, random) {
  drop.scale = clamp(1 + ((random() * 2 - 1) * controls.sizeVariance), .45, 2.4);
  drop.behind = random() < .34;
  drop.alpha = controls.minOpacity + random() * (controls.maxOpacity - controls.minOpacity);
  if (drop.behind) drop.alpha *= .66;
  // Open Clank canon keeps its whole palette present. The source-equivalent
  // varyColor sample is separate so optional variation shifts that base only.
  drop.paletteVariant = random();
  drop.colorShift = random();
  // A Matrix drop can become a rare native emoji, so identity follows the
  // selected glyph on every restyle rather than just the scene mode.
  drop.emoji = scene.emojiIdentities.has(drop.ch);
  drop.artwork = drop.emoji ? chooseEmojiArtwork(scene.emojiDecks, controls, random) : null;
}

function resetSplashDrop(drop, scene, controls, random) {
  drop.x = drop.laneX + (random() - .5) * scene.fontSize * .12;
  const heading = directionForSpawn(controls, random);
  drop.direction = heading.direction;
  drop.rare = heading.rare;
  drop.y = splashEntryY(scene, controls, heading.goesDown, random);
  drop.vy = heading.direction * (.8 + random() * 1.4) * controls.gravity;
  drop.vx = (random() - .5) * .04;
  drop.ch = randomSplashChar(scene, controls, random);
  assignSplashStyle(drop, scene, controls, random);
}

function initialSplashDrop(index, scene, controls, random) {
  const laneX = (index + .5) * (scene.width / scene.columns);
  const heading = directionForSpawn(controls, random);
  const drop = {
    x: laneX,
    laneX,
    y: splashEntryY(scene, controls, heading.goesDown, random),
    vy: heading.direction * (.8 + random() * 1.6) * controls.gravity,
    vx: (random() - .5) * .04,
    direction: heading.direction,
    rare: heading.rare,
    ch: randomSplashChar(scene, controls, random),
    alpha: 1,
    behind: false,
    scale: 1,
    paletteVariant: 0,
    colorShift: .5,
    emoji: false,
    artwork: null,
  };
  assignSplashStyle(drop, scene, controls, random);
  return drop;
}

/**
 * Direct-port scene construction. Source `cols` becomes bounded `columns`;
 * both matrix and emoji follow the same viewport-font density formula.
 */
function createJunctionRainScene({ width, height, size = 1, mode = 'matrix', controls: rawControls = {}, emojiCharset = [], emojiAssets = [], random = Math.random } = {}) {
  const controls = sourceControls(rawControls);
  const safeWidth = Math.max(1, number(width, 1));
  const safeHeight = Math.max(1, number(height, 1));
  const fontSize = Math.max(3, Math.round(safeHeight * .014 * Math.max(.2, number(size, 1))));
  const emoji = Array.isArray(emojiCharset) ? emojiCharset : graphemes(emojiCharset);
  const charset = sourceCharset(mode, rawControls.charsetPreset || 'katakana', emoji);
  const scene = {
    mode,
    controls,
    width: safeWidth,
    height: safeHeight,
    fontSize,
    // Keep the source lane geometry bounded to the effect's 180-item budget.
    columns: Math.min(180, Math.max(2, Math.floor((safeWidth / fontSize) * controls.quantity))),
    charset: charset.length ? charset : ['◆'],
    emojiCharset: emoji.length ? emoji : ['✨'],
    emojiIdentities: new Set(emoji.length ? emoji : ['✨']),
    emojiAssets,
    emojiDecks: createEmojiDecks(emojiAssets, controls, safeWidth * 31 + safeHeight * 17 + fontSize),
    variety: [],
    drops: [],
    accumulator: 0,
    reducedFrameSeeded: false,
  };
  scene.variety = sourceVariety(scene.charset, controls.charVariety);
  scene.drops = Array.from({ length: scene.columns }, (_, index) => initialSplashDrop(index, scene, controls, random));
  return scene;
}

function sourceFrame(scene, controls, hitAt, random) {
  for (const drop of scene.drops) {
    // Source order: full charset flicker, gravity, friction, optional lane pull,
    // position, painted-letter shove, then respawn/bounce.
    if (random() < controls.flicker) {
      drop.ch = randomSplashChar(scene, controls, random);
      // Full-charset flicker may select a rare emoji in Matrix mode.
      drop.emoji = scene.emojiIdentities.has(drop.ch);
      drop.artwork = drop.emoji ? chooseEmojiArtwork(scene.emojiDecks, controls, random) : null;
    }
    // Source is `vy -= .015 * gravity` because its default travels upward.
    // The Open Clank host keeps downward as the normal direction.
    drop.vy += drop.direction * .015 * controls.gravity;
    drop.vx *= .88;
    if (!controls.sideBounce) drop.vx += (drop.laneX - drop.x) * .0025;
    let nextX = drop.x + drop.vx * scene.fontSize;
    let nextY = drop.y + drop.vy * scene.fontSize * .36 * controls.speed;
    if (!drop.behind && typeof hitAt === 'function') {
      const surface = hitAt(
        nextX + scene.fontSize * .3,
        nextY - scene.fontSize * .35,
        scene.fontSize * .5,
      );
      if (surface) {
        const centerX = (surface.left + surface.right) / 2;
        const side = nextX < centerX ? -1 : 1;
        const shove = scene.fontSize * (
          .04 + controls.collisionForce * .02 + controls.bounce * (.03 + random() * .05)
        );
        nextX += side * shove;
        drop.vx += side * shove * .015;
      }
    }
    drop.x = nextX;
    drop.y = nextY;
    const offscreen = drop.x < -scene.fontSize || drop.x > scene.width + scene.fontSize
      || drop.y < -scene.fontSize * 4 || drop.y > scene.height + scene.fontSize;
    if (controls.sideBounce) {
      if (drop.x < 0) { drop.x = 0; drop.vx = Math.abs(drop.vx) * .7; }
      if (drop.x > scene.width) { drop.x = scene.width; drop.vx = -Math.abs(drop.vx) * .7; }
      if (drop.y < -scene.fontSize * 4 || drop.y > scene.height + scene.fontSize) {
        resetSplashDrop(drop, scene, controls, random);
      }
    } else if (offscreen) {
      resetSplashDrop(drop, scene, controls, random);
    }
  }
}

/** Advance source frame constants at a bounded 60 Hz cadence. */
function stepJunctionRain(scene, { controls: rawControls = {}, deltaSeconds = 0, reduced = false, hitAt = null, random = Math.random } = {}) {
  if (!scene) return;
  const controls = rawControls === scene.controls ? scene.controls : sourceControls(rawControls);
  if (reduced) {
    if (!scene.reducedFrameSeeded) {
      scene.drops.forEach((drop, index) => {
        const column = (index + .5) / scene.columns;
        drop.x = scene.width * column;
        drop.y = scene.height * (.12 + random() * .76);
      });
      scene.reducedFrameSeeded = true;
    }
    return;
  }
  scene.accumulator = Math.min(3 / 60, scene.accumulator + Math.max(0, Math.min(.05, number(deltaSeconds, 0))));
  let frames = 0;
  while (scene.accumulator >= 1 / 60 && frames < 3) {
    sourceFrame(scene, controls, hitAt, random);
    scene.accumulator -= 1 / 60;
    frames += 1;
  }
}


/* Faithful local copy of Open Clank's LCARS scanner core.
 * Upstream path: static/js/graphics/lcars-scanner.js
 * Source SHA-256: c9e1b6fdede80f5118c76fd01ad5c9688e86154cadf91047fc59a25db6ff5160
 * Open Clank project license: AGPL-3.0-only (see LICENSE.open-clank).
 */
const createLcarsScanner = (() => {
const LCARS_SCANNER_CONTROLS = Object.freeze([
  { key: 'mode', label: 'Scanner mode', type: 'range', min: 0, max: 3, step: 1, default: 0, labels: { 0: 'Science', 1: 'Navigation', 2: 'Engineering', 3: 'Tactical' } },
  { key: 'sweepStyle', label: 'Sweep style', type: 'range', min: 0, max: 3, step: 1, default: 0, labels: { 0: 'Linear', 1: 'Return', 2: 'Dual', 3: 'Sector' } },
  { key: 'scanSpeed', label: 'Scan speed', type: 'range', min: 0, max: 300, step: 5, default: 100, unit: '%' },
  { key: 'beamWidth', label: 'Beam width', type: 'range', min: 5, max: 80, step: 1, default: 20, unit: '%' },
  { key: 'scanRange', label: 'Scan range', type: 'range', min: 20, max: 100, step: 1, default: 80, unit: '%' },
  { key: 'sensitivity', label: 'Sensitivity', type: 'range', min: 0, max: 100, step: 1, default: 65, unit: '%' },
  { key: 'contactDensity', label: 'Contact density', type: 'range', min: 0, max: 48, step: 1, default: 14 },
  { key: 'persistence', label: 'Contact persistence', type: 'range', min: 1, max: 15, step: 1, default: 5, unit: ' s' },
  { key: 'contactSize', label: 'Contact size', type: 'range', min: 50, max: 200, step: 1, default: 100, unit: '%' },
  { key: 'sweepBrightness', label: 'Sweep brightness', type: 'range', min: 0, max: 100, step: 1, default: 45, unit: '%' },
  { key: 'gridDetail', label: 'Grid detail', type: 'range', min: 0, max: 100, step: 1, default: 35, unit: '%' },
  { key: 'scannerHeight', label: 'Scanner strip height', type: 'range', min: 10, max: 40, step: 1, default: 22, unit: '%' },
  { key: 'showReadouts', label: 'Show readouts', type: 'toggle', default: true },
  { key: 'showTrails', label: 'Show trails', type: 'toggle', default: true },
  { key: 'anomalyChance', label: 'Anomaly chance', type: 'range', min: 0, max: 30, step: 1, default: 5, unit: '%' },
]);

const MAX_CONTACTS = 48;
const TAU = Math.PI * 2;
const MODE_NAMES = ['ION', 'WAYPOINT', 'POWER', 'CONTACT'];
const MODE_ANOMALIES = ['SUBSPACE', 'BUOY', 'PLASMA', 'SHIELD'];

function clamp(value, low, high) {
  return Math.min(high, Math.max(low, value));
}

function number(value, fallback, low, high) {
  const parsed = Number(value);
  return clamp(Number.isFinite(parsed) ? parsed : fallback, low, high);
}

function controlValues(input = {}) {
  return {
    mode: Math.round(number(input.mode, 0, 0, 3)),
    sweepStyle: Math.round(number(input.sweepStyle, 0, 0, 3)),
    scanSpeed: number(input.scanSpeed, 100, 0, 300),
    beamWidth: number(input.beamWidth, 20, 5, 80),
    scanRange: number(input.scanRange, 80, 20, 100),
    sensitivity: number(input.sensitivity, 65, 0, 100),
    contactDensity: Math.round(number(input.contactDensity, 14, 0, MAX_CONTACTS)),
    persistence: number(input.persistence, 5, 1, 15),
    contactSize: number(input.contactSize, 100, 50, 200),
    sweepBrightness: number(input.sweepBrightness, 45, 0, 100),
    gridDetail: number(input.gridDetail, 35, 0, 100),
    scannerHeight: number(input.scannerHeight, 22, 10, 40),
    showReadouts: input.showReadouts === undefined ? true : input.showReadouts === true || input.showReadouts === 'true' || input.showReadouts === 1,
    showTrails: input.showTrails === undefined ? true : input.showTrails === true || input.showTrails === 'true' || input.showTrails === 1,
    anomalyChance: number(input.anomalyChance, 5, 0, 30),
  };
}

// A compact deterministic hash keeps the decorative pool stable without using
// Math.random() or a per-frame allocation.
function seed(index, salt) {
  let value = (index + 1) * 0x9e3779b1 + salt * 0x85ebca6b;
  value ^= value >>> 16;
  value = Math.imul(value, 0x7feb352d);
  value ^= value >>> 15;
  value = Math.imul(value, 0x846ca68b);
  value ^= value >>> 16;
  return (value >>> 0) / 0x100000000;
}

function createContact(index) {
  return {
    id: index + 1,
    x: .04 + seed(index, 1) * .92,
    y: .12 + seed(index, 2) * .76,
    strength: .12 + seed(index, 3) * .88,
    depth: .05 + seed(index, 4) * .95,
    anomaly: seed(index, 5),
    tint: Math.floor(seed(index, 6) * 6),
    discoveredAt: -Infinity,
    lastBeamX: -1,
  };
}

function normalizeBounds(bounds, size) {
  const width = Math.max(1, Number(bounds?.width ?? size?.width ?? size?.x ?? 1));
  const height = Math.max(1, Number(bounds?.height ?? size?.height ?? size?.y ?? 1));
  const left = Number(bounds?.left ?? bounds?.x ?? 0);
  const top = Number(bounds?.top ?? bounds?.y ?? 0);
  const right = Number(bounds?.right ?? left + width);
  const bottom = Number(bounds?.bottom ?? top + height);
  return {
    left: Math.min(left, right),
    right: Math.max(left + 1, right),
    top: Math.min(top, bottom),
    bottom: Math.max(top + 1, bottom),
  };
}

function stripFor(bounds, controls, scale) {
  const width = Math.max(1, bounds.right - bounds.left);
  const available = Math.max(1, bounds.bottom - bounds.top);
  const outer = clamp(Math.min(18 * scale, available * .08), 0, Math.max(0, (available - 1) / 2));
  const maxHeight = Math.max(1, available - outer * 2);
  const minHeight = Math.min(maxHeight, Math.max(1, 14 * scale));
  const height = clamp(available * controls.scannerHeight / 100, minHeight, maxHeight);
  const horizontal = clamp(Math.max(3 * scale, width * .035), 0, Math.max(0, (width - 2) / 2));
  const left = bounds.left + horizontal;
  const right = Math.max(left + 1, bounds.right - horizontal);
  const top = clamp(bounds.top + outer, bounds.top, Math.max(bounds.top, bounds.bottom - height));
  return { left, right, top, bottom: Math.min(bounds.bottom, top + height), height };
}

function palette(colors) {
  const usable = Array.isArray(colors) ? colors.filter((color) => typeof color === 'string' && color) : [];
  return usable.length ? usable : ['currentColor'];
}

function sweepBeams(phase, style) {
  if (style === 1) {
    const direction = Math.sin(phase * TAU) >= 0 ? 1 : -1;
    return [{ x: .5 - .5 * Math.cos(phase * TAU), direction, kind: 'reflect' }];
  }
  if (style === 2) return [{ x: phase, direction: 1, kind: 'wrap' }, { x: 1 - phase, direction: -1, kind: 'wrap' }];
  if (style === 3) {
    const sector = Math.min(11, Math.floor(phase * 12));
    return [{ x: (sector + .5) / 12, direction: 0, kind: 'sector', sector }];
  }
  return [{ x: phase, direction: 1, kind: 'wrap' }];
}

function wrappedDistance(a, b) {
  const raw = Math.abs(a - b);
  return Math.min(raw, 1 - raw);
}

function forwardArcContains(start, end, x, beam) {
  const travelled = (end - start + 1) % 1;
  const offset = (x - start + 1) % 1;
  return offset <= travelled + beam || wrappedDistance(start, x) <= beam || wrappedDistance(end, x) <= beam;
}

// Crossing deliberately follows the beam's actual movement. A reflected return
// is a bounded interval, and a reverse Dual beam traverses the opposite arc;
// neither may be misread as a forward wrap across the entire scanner.
function passesContact(previous, next, x, beam, initial = false) {
  if (next.kind === 'sector') {
    if (initial) return Math.abs(next.x - x) <= Math.max(beam, 1 / 24);
    return previous?.sector !== next.sector && Math.abs(next.x - x) <= Math.max(beam, 1 / 24);
  }
  if (next.kind === 'reflect') {
    // Return is a reflected interval, never a circular scanner coordinate.
    // Its left edge must not make a right-edge contact look current.
    if (initial || Math.abs(next.x - x) <= beam) return Math.abs(next.x - x) <= beam;
    return x >= Math.min(previous.x, next.x) - beam && x <= Math.max(previous.x, next.x) + beam;
  }
  if (initial) return wrappedDistance(next.x, x) <= beam;
  if (wrappedDistance(next.x, x) <= beam) return true;
  if (next.direction >= 0) return forwardArcContains(previous.x, next.x, x, beam);
  return forwardArcContains(next.x, previous.x, x, beam);
}

function drawDiamond(ctx, x, y, radius) {
  ctx.beginPath();
  ctx.moveTo(x, y - radius); ctx.lineTo(x + radius, y); ctx.lineTo(x, y + radius); ctx.lineTo(x - radius, y);
  ctx.closePath();
}

function drawShield(ctx, x, y, radius) {
  ctx.beginPath();
  ctx.moveTo(x, y - radius); ctx.lineTo(x + radius * .85, y - radius * .35);
  ctx.lineTo(x + radius * .62, y + radius * .8); ctx.lineTo(x, y + radius * 1.15);
  ctx.lineTo(x - radius * .62, y + radius * .8); ctx.lineTo(x - radius * .85, y - radius * .35);
  ctx.closePath();
}

function drawContact(ctx, contact, mode, x, y, radius, color, accent, alpha, anomaly, trails) {
  ctx.strokeStyle = color;
  ctx.fillStyle = color;
  ctx.globalAlpha = alpha;
  ctx.lineWidth = Math.max(.75, radius * .19);
  if (trails) {
    ctx.beginPath();
    ctx.moveTo(x - radius * 3.2, y); ctx.lineTo(x - radius * .9, y);
    ctx.globalAlpha = alpha * .36;
    ctx.stroke();
    ctx.globalAlpha = alpha;
  }
  if (mode === 0) {
    drawDiamond(ctx, x, y, radius);
    ctx.stroke();
    ctx.beginPath(); ctx.moveTo(x - radius * 1.7, y); ctx.lineTo(x + radius * 1.7, y); ctx.stroke();
  } else if (mode === 1) {
    ctx.beginPath();
    ctx.moveTo(x - radius, y + radius); ctx.lineTo(x, y - radius); ctx.lineTo(x + radius, y + radius);
    ctx.stroke();
    ctx.fillRect(x - radius * .28, y - radius * .28, radius * .56, radius * .56);
  } else if (mode === 2) {
    ctx.strokeRect(x - radius, y - radius, radius * 2, radius * 2);
    ctx.beginPath(); ctx.moveTo(x - radius * 1.55, y); ctx.lineTo(x + radius * 1.55, y); ctx.moveTo(x, y - radius * 1.55); ctx.lineTo(x, y + radius * 1.55); ctx.stroke();
  } else {
    drawShield(ctx, x, y, radius);
    ctx.stroke();
    ctx.beginPath(); ctx.moveTo(x - radius * 1.55, y + radius * 1.35); ctx.lineTo(x + radius * 1.55, y + radius * 1.35); ctx.stroke();
  }
  if (anomaly) {
    ctx.strokeStyle = accent;
    ctx.globalAlpha = alpha * .88;
    ctx.beginPath();
    ctx.moveTo(x - radius * .5, y - radius * .5); ctx.lineTo(x + radius * .5, y + radius * .5);
    ctx.moveTo(x + radius * .5, y - radius * .5); ctx.lineTo(x - radius * .5, y + radius * .5);
    ctx.stroke();
  }
}

function drawFrame(ctx, strip, colors, intensity, scale, gridDetail) {
  const width = strip.right - strip.left;
  const accent = colors[0];
  const secondary = colors[1 % colors.length];
  ctx.lineWidth = Math.max(1, scale);
  ctx.strokeStyle = accent;
  ctx.globalAlpha = intensity * .35;
  ctx.strokeRect(strip.left, strip.top, width, strip.height);
  const bracket = Math.min(width * .08, 24 * scale);
  const cap = Math.min(strip.height * .38, 14 * scale);
  ctx.globalAlpha = intensity * .72;
  for (const side of [strip.left, strip.right]) {
    const dir = side === strip.left ? 1 : -1;
    ctx.beginPath();
    ctx.moveTo(side, strip.top + cap); ctx.lineTo(side + dir * bracket, strip.top + cap); ctx.lineTo(side + dir * bracket, strip.top);
    ctx.moveTo(side, strip.bottom - cap); ctx.lineTo(side + dir * bracket, strip.bottom - cap); ctx.lineTo(side + dir * bracket, strip.bottom);
    ctx.stroke();
  }
  const columns = Math.round(gridDetail / 100 * 12);
  if (columns > 0) {
    ctx.strokeStyle = secondary;
    ctx.lineWidth = Math.max(.5, scale * .65);
    ctx.globalAlpha = intensity * (.04 + gridDetail / 100 * .12);
    for (let column = 1; column < columns; column += 1) {
      const x = strip.left + width * column / columns;
      ctx.beginPath(); ctx.moveTo(x, strip.top + 2 * scale); ctx.lineTo(x, strip.bottom - 2 * scale); ctx.stroke();
    }
    const rows = Math.max(1, Math.round(columns / 4));
    for (let row = 1; row <= rows; row += 1) {
      const y = strip.top + strip.height * row / (rows + 1);
      ctx.beginPath(); ctx.moveTo(strip.left + 2 * scale, y); ctx.lineTo(strip.right - 2 * scale, y); ctx.stroke();
    }
  }
}

function drawBeam(ctx, strip, positions, style, colors, intensity, controls, scale) {
  const width = strip.right - strip.left;
  const beam = width * controls.beamWidth / 100;
  const bright = controls.sweepBrightness / 100 * intensity;
  const main = colors[2 % colors.length];
  const accent = colors[3 % colors.length];
  for (let index = 0; index < positions.length; index += 1) {
    const x = strip.left + positions[index] * width;
    ctx.fillStyle = main;
    ctx.globalAlpha = bright * .08;
    ctx.fillRect(x - beam * .5, strip.top + scale, beam, Math.max(1, strip.height - scale * 2));
    ctx.strokeStyle = main;
    ctx.lineWidth = Math.max(1, scale * 1.25);
    ctx.globalAlpha = bright * .82;
    ctx.beginPath(); ctx.moveTo(x, strip.top); ctx.lineTo(x, strip.bottom); ctx.stroke();
    if (style === 3) {
      ctx.strokeStyle = accent;
      ctx.globalAlpha = bright * .45;
      ctx.lineWidth = Math.max(.75, scale);
      ctx.beginPath();
      ctx.moveTo(x, strip.top); ctx.lineTo(x + beam * .38, strip.top + strip.height * .5); ctx.lineTo(x, strip.bottom);
      ctx.stroke();
    }
  }
}

function drawReadouts(ctx, rows, strip, controls, colors, intensity, scale) {
  if (!controls.showReadouts || !rows.length || strip.height < 18 * scale) return;
  const fontSize = clamp(8 * scale, 7, 13);
  const innerTop = strip.top + fontSize;
  const innerBottom = strip.bottom - fontSize;
  if (innerBottom < innerTop) return;
  ctx.font = `${Math.round(fontSize)}px ui-monospace, SFMono-Regular, Menlo, monospace`;
  ctx.textBaseline = 'middle';
  ctx.fillStyle = colors[4 % colors.length];
  ctx.globalAlpha = intensity * .72;
  const max = Math.min(8, rows.length);
  for (let index = 0; index < max; index += 1) {
    const row = rows[index];
    const y = clamp(row.y + fontSize * 1.4, innerTop, innerBottom);
    const classification = row.anomaly ? MODE_ANOMALIES[controls.mode] : MODE_NAMES[controls.mode];
    const label = `${classification}-${String(row.id).padStart(2, '0')}`;
    ctx.fillText(label, clamp(row.x + 7 * scale, strip.left + 3 * scale, strip.right - 84 * scale), y);
  }
}

/**
 * Build an LCARS scanner renderer. State is intentionally inspectable for the
 * theme diagnostics panel and always bounded to the fixed 48-contact pool.
 */
function createLcarsScanner() {
  const state = {
    contacts: Array.from({ length: MAX_CONTACTS }, (_, index) => createContact(index)),
    scanPhase: .18,
    lastTime: null,
    simulationTime: 0,
  };

  function draw(ctx, { time = 0, reduced = false, bounds = null, size = 1, intensity = 1, colors = [], controls = {} } = {}) {
    if (!ctx) return state;
    const values = controlValues(controls);
    const scale = clamp(Number(size) || 1, .4, 3);
    const alpha = clamp(Number(intensity) || 0, 0, 1);
    const area = normalizeBounds(bounds, size);
    if (area.right - area.left < 6 || area.bottom - area.top < 6 || alpha <= 0) return state;
    const strip = stripFor(area, values, scale);
    if (strip.height <= 1 || strip.right <= strip.left) return state;
    const colorsForFrame = palette(colors);
    const wallTime = Number.isFinite(Number(time)) ? Number(time) : 0;
    const previousPhase = state.scanPhase;
    const initialFrame = state.lastTime == null;
    if (!reduced) {
      const elapsed = initialFrame ? 0 : clamp((wallTime - state.lastTime) / 1000, 0, .12);
      state.lastTime = wallTime;
      // The logical age clock stops with speed zero. Contacts therefore retain
      // their discovery/fade state while scanning is paused, then continue in
      // real seconds only while the scanner is running.
      if (values.scanSpeed > 0 && elapsed > 0) {
        state.simulationTime += elapsed * 1000;
        state.scanPhase = (state.scanPhase + elapsed * .12 * values.scanSpeed / 100) % 1;
      }
    } else {
      // Reduced motion is a fixed still, independent of historical discoveries
      // and wall clock time. Animated state remains paused for a later resume.
      state.lastTime = null;
    }
    const phase = reduced ? .18 : state.scanPhase;
    const positions = sweepBeams(phase, values.sweepStyle);
    const priorPositions = sweepBeams(reduced ? .18 : previousPhase, values.sweepStyle);
    const now = state.simulationTime;
    const beamFraction = values.beamWidth / 100 * .5;
    const rangeGate = values.scanRange / 100;
    const sensitivityGate = 1 - values.sensitivity / 100;
    const anomalyGate = values.anomalyChance / 100;
    const visible = [];
    const width = strip.right - strip.left;
    const radius = clamp(2.8 * scale * values.contactSize / 100, 1.5, Math.max(2, strip.height * .22));
    const persistMs = values.persistence * 1000;

    ctx.save();
    ctx.beginPath(); ctx.rect(strip.left, strip.top, width, strip.height); ctx.clip();
    drawFrame(ctx, strip, colorsForFrame, alpha, scale, values.gridDetail);
    drawBeam(ctx, strip, positions.map((beam) => beam.x), values.sweepStyle, colorsForFrame, alpha, values, scale);
    for (let index = 0; index < values.contactDensity; index += 1) {
      const contact = state.contacts[index];
      if (contact.depth > rangeGate || contact.strength < sensitivityGate) continue;
      let crossed = false;
      for (let beamIndex = 0; beamIndex < positions.length; beamIndex += 1) {
        if (reduced) crossed ||= wrappedDistance(positions[beamIndex].x, contact.x) <= beamFraction;
        else if (values.scanSpeed > 0) crossed ||= passesContact(priorPositions[beamIndex], positions[beamIndex], contact.x, beamFraction, initialFrame);
      }
      if (!reduced && crossed) {
        contact.discoveredAt = now;
        contact.lastBeamX = contact.x;
      }
      // A reduced-motion paint is a fresh fixed composition, not a paused
      // replay. Historical animated discoveries never enter this branch.
      if (reduced && !crossed) continue;
      const age = now - contact.discoveredAt;
      const staticVisible = reduced && crossed;
      if (!staticVisible && (!Number.isFinite(contact.discoveredAt) || age < 0 || age > persistMs)) continue;
      const fade = staticVisible ? 1 : clamp(1 - age / persistMs, 0, 1);
      const x = strip.left + contact.x * width;
      const y = strip.top + contact.y * strip.height;
      const anomaly = contact.anomaly <= anomalyGate;
      const color = colorsForFrame[(contact.tint + values.mode) % colorsForFrame.length];
      const accent = colorsForFrame[(contact.tint + 2 + values.mode) % colorsForFrame.length];
      drawContact(ctx, contact, values.mode, x, y, radius, color, accent, alpha * fade * (.35 + contact.strength * .65), anomaly, values.showTrails);
      visible.push({ id: contact.id, x, y, strength: contact.strength, anomaly });
    }
    drawReadouts(ctx, visible, strip, values, colorsForFrame, alpha, scale);
    ctx.restore();
    return state;
  }

  return { draw, state };
}

return createLcarsScanner;

})();

const MAX_DPR = 1.75;
const MAX_PIXELS = 1_800_000;
const BACKPRESSURE_PIXELS = 600_000;
const BACKPRESSURE_MIN_INTERVAL = 200;
const MAX_BACKPRESSURE_INTERVAL = 300;
// Drift patterns hold a smooth cadence under backpressure (see scheduleFrame):
// the cost is paid by drawing fewer shards instead of stretching the interval,
// which teleported them from point to point.
const DRIFT_BACKPRESSURE_MAX_INTERVAL = 66;
const MAX_FRAME_DELTA = 500;
const LATE_PAINT_THRESHOLD_MS = 40;
const MAX_PARTICLES = 180;
const MAX_GEM_GLOW_SPRITE_PIXELS = 524_288;
const MAX_EMBER_SPRITE_PIXELS = 450_000;
const FRAME_INTERVAL = 1000 / 24;
const GLYPHS = ['✦', '✧', '◇', '◆', '○', '◌', '✺', '☼', '✿', '❋'];
const MATRIX_GLYPHS = 'アイウエオカキクケコサシスセソタチツテトナニヌネノハヒフヘホマミムメモヤユヨラリルレロワヲンABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789';
const SOURCE_PALETTE = ['#62C7E8', '#F6BE48', '#A8DE53', '#ED6AB0', '#FF776E', '#B7A7E8'];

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
    controls: normalizeBackgroundControls(value.controls),
  };
}

function driftRendererControls(raw = {}) {
  return {
    driftSpeed: finite(raw.driftSpeed, 100, 0, 500) / 100,
    driftSpeedVariation: finite(raw.driftSpeedVariation, 20, 0, 100) / 100,
    gemSizeFloor: raw.gemSizeFloor != null && Number.isFinite(Number(raw.gemSizeFloor)) ? finite(raw.gemSizeFloor, 0, 0, 1000) : null,
    gemSizeCeiling: raw.gemSizeCeiling != null && Number.isFinite(Number(raw.gemSizeCeiling)) ? finite(raw.gemSizeCeiling, 0, 0, 1000) : null,
    legacySizeVariation: raw.legacySizeVariation != null
      ? finite(raw.legacySizeVariation, 100, 0, 999)
      : raw.gemSizeFloor == null && raw.gemSizeCeiling == null
        ? finite(raw.gemSizeVariation, 100, 0, 999) : null,
    intensityVariation: finite(raw.intensityVariation, 100, 0, 999) / 100,
    middleIntensity: finite(raw.middleIntensity, 100, 0, 200) / 100,
    totalQuantity: finite(raw.totalQuantity, 100, 0, 250) / 100,
    glowLikelihood: finite(raw.glowLikelihood, 11, 0, 100) / 100,
    rotationLikelihood: finite(raw.rotationLikelihood, 35, 0, 100) / 100,
    rotationSpeed: finite(raw.rotationSpeed, 100, 0, 500) / 100,
    rotationSpeedVariation: finite(raw.rotationSpeedVariation, 30, 0, 100) / 100,
    useOneEmojiPool: raw.useOneEmojiPool !== false,
    emojiKitchenLikelihood: finite(raw.emojiKitchenLikelihood, 50, 0, 100) / 100,
  };
}

function junctionRendererControls(pattern, raw = {}) {
  return {
    quantity: raw.splashQuantity,
    speed: raw.splashRainSpeed,
    flicker: raw.splashRainFlicker,
    spread: raw.splashRainSpread,
    rainDown: raw.splashRainDown,
    reverseChance: raw.splashRainReverseChance,
    rareUpward: raw.splashRareUpward,
    waves: raw.splashRainWaves,
    sideBounce: raw.splashRainBounceSides,
    charVariety: raw.splashCharVariety,
    minOpacity: raw.splashMinOpacity,
    maxOpacity: raw.splashMaxOpacity,
    sizeVariance: raw.splashSizeVariance,
    colorVariance: raw.splashColorVarianceEnabled ? raw.splashColorVariance : 0,
    bounce: raw.splashBounce,
    gravity: raw.splashGravity,
    collisionForce: raw.splashCollisionForce,
    emojiMix: pattern === 'clanker-matrix-rain' && raw.splashEmojiMix === true,
    emojiRarity: raw.splashEmojiRarity,
    useOneEmojiPool: raw.useOneEmojiPool,
    emojiKitchenLikelihood: raw.emojiKitchenLikelihood,
    charsetPreset: pattern === 'clanker-emoji-rain' ? 'emoji' : 'katakana',
  };
}

function themeIsLight(host, documentObject) {
  const root = documentObject.documentElement;
  const theme = `${host?.dataset?.theme || ''} ${root?.dataset?.theme || ''} ${root?.getAttribute?.('data-theme') || ''}`.toLowerCase();
  if (theme.includes('light')) return true;
  if (theme.includes('dark')) return false;
  return documentObject.defaultView?.matchMedia?.('(prefers-color-scheme: light)').matches === true;
}

function effectPalette(host, documentObject, override) {
  if (override) return [override, ...SOURCE_PALETTE.slice(1)];
  const colors = [...SOURCE_PALETTE];
  colors[0] = themeIsLight(host, documentObject) ? '#2469D8' : '#62C7E8';
  return colors;
}

function sourceNoise(seed) {
  const value = Math.sin(seed * 12.9898 + 78.233) * 43758.5453;
  return value - Math.floor(value);
}

function sourceSmoothNoise2d(x, y) {
  const n = Math.sin(x * 12.9898 + y * 78.233) * 43758.5453;
  return n - Math.floor(n);
}

function sourceSmoothNoise(x, y) {
  const ix = Math.floor(x), iy = Math.floor(y), fx = x - ix, fy = y - iy;
  const a = sourceSmoothNoise2d(ix, iy), b = sourceSmoothNoise2d(ix + 1, iy), c = sourceSmoothNoise2d(ix, iy + 1), d = sourceSmoothNoise2d(ix + 1, iy + 1);
  const ux = fx * fx * (3 - 2 * fx), uy = fy * fy * (3 - 2 * fy);
  return a + (b - a) * ux + (c - a) * uy + (a - b - c + d) * ux * uy;
}

function sourcePolyline(points) {
  const cumulative = [0];
  for (let index = 1; index < points.length; index++) {
    cumulative.push(cumulative[index - 1] + Math.hypot(points[index].x - points[index - 1].x, points[index].y - points[index - 1].y));
  }
  return { points, cumulative, total: cumulative[cumulative.length - 1] || 0 };
}

function sourcePointOnPolyline(route, progress) {
  const { points, cumulative, total } = route;
  if (!points?.length) return { x: 0, y: 0 };
  if (points.length === 1 || total <= 0) return points[0];
  const target = (((progress % 1) + 1) % 1) * total;
  let low = 1, high = cumulative.length - 1;
  while (low < high) {
    const middle = (low + high) >>> 1;
    if (cumulative[middle] < target) low = middle + 1;
    else high = middle;
  }
  const endIndex = low, startIndex = endIndex - 1;
  const segmentLength = cumulative[endIndex] - cumulative[startIndex];
  const amount = segmentLength > 0 ? (target - cumulative[startIndex]) / segmentLength : 0;
  const start = points[startIndex], end = points[endIndex];
  return { x: start.x + (end.x - start.x) * amount, y: start.y + (end.y - start.y) * amount };
}

function sourceSafeBounds(width, height, size) {
  const shortest = Math.max(1, Math.min(width, height));
  const inset = Math.max(12, Math.min(shortest * .14, 34 * Math.max(.5, size)));
  return { inset, left: inset, top: inset, right: Math.max(inset, width - inset), bottom: Math.max(inset, height - inset),
    width: Math.max(1, width - inset * 2), height: Math.max(1, height - inset * 2) };
}

function sourceQuadraticPoint(route, t) {
  const inverse = 1 - t;
  return { x: inverse * inverse * route.a.x + 2 * inverse * t * route.cx + t * t * route.b.x,
    y: inverse * inverse * route.a.y + 2 * inverse * t * route.cy + t * t * route.b.y };
}

function makeRoutefieldScene(width, height, size) {
  const MAX_ROUTE_BEADS = 48, BEAD_LIFETIME_MS = 42000, BRANCH_COOLDOWN_MS = 5200;
  const safeBounds = sourceSafeBounds(width, height, size);
  const columns = Math.min(10, Math.max(6, Math.ceil(safeBounds.width / (210 * size)) + 1));
  const rows = Math.min(8, Math.max(5, Math.ceil(safeBounds.height / (165 * size)) + 1));
  const gapX = safeBounds.width / (columns - 1), gapY = safeBounds.height / (rows - 1);
  const nodes = [];
  for (let row = 0; row < rows; row++) for (let column = 0; column < columns; column++) {
    const seed = row * 97 + column * 29;
    const baseX = safeBounds.left + column * gapX, baseY = safeBounds.top + row * gapY;
    nodes.push({ x: column === 0 ? safeBounds.left : column === columns - 1 ? safeBounds.right : baseX + (sourceNoise(seed) - .5) * gapX * .38,
      y: row === 0 ? safeBounds.top : row === rows - 1 ? safeBounds.bottom : baseY + (sourceNoise(seed + 13) - .5) * gapY * .34,
      color: (row * 2 + column) % 6, hub: (row + column * 2) % 6 === 0,
      lastBranchAt: -BRANCH_COOLDOWN_MS, incident: [] });
  }
  const routes = [];
  const nodeAt = (row, column) => nodes[row * columns + column];
  const connect = (a, b, seed) => {
    const dx = b.x - a.x, dy = b.y - a.y, length = Math.hypot(dx, dy) || 1;
    const bend = (sourceNoise(seed) - .5) * Math.min(gapX, gapY) * .7;
    const route = { a, b, index: routes.length, phase: sourceNoise(seed + 41), color: (a.color + b.color + seed) % 6,
      cx: Math.max(safeBounds.left, Math.min(safeBounds.right, (a.x + b.x) / 2 - (dy / length) * bend)),
      cy: Math.max(safeBounds.top, Math.min(safeBounds.bottom, (a.y + b.y) / 2 + (dx / length) * bend)) };
    const points = Array.from({ length: 19 }, (_, index) => sourceQuadraticPoint(route, index / 18));
    const cumulative = [0];
    for (let index = 1; index < points.length; index++) cumulative.push(cumulative[index - 1] + Math.hypot(points[index].x - points[index - 1].x, points[index].y - points[index - 1].y));
    route.samples = { points, cumulative, total: cumulative[cumulative.length - 1] || 1 };
    routes.push(route); a.incident.push(route.index); b.incident.push(route.index);
  };
  for (let row = 0; row < rows; row++) for (let column = 0; column < columns; column++) {
    const seed = row * 101 + column * 17;
    if (column < columns - 1) connect(nodeAt(row, column), nodeAt(row, column + 1), seed);
    if (row < rows - 1 && (row + column) % 2 === 0) connect(nodeAt(row, column), nodeAt(row + 1, column), seed + 7);
    if (row < rows - 1 && column < columns - 1 && (row * 3 + column) % 5 === 0) connect(nodeAt(row, column), nodeAt(row + 1, column + 1), seed + 19);
  }
  const beads = [];
  const seedBeads = Math.min(22, Math.max(10, Math.round(routes.length * .28)));
  for (let index = 0; index < seedBeads && routes.length; index++) {
    const routeIndex = Math.floor(sourceNoise(index * 53 + 3) * routes.length), route = routes[Math.min(routeIndex, routes.length - 1)];
    beads.push({ routeIndex: route.index, distance: sourceNoise(index * 29 + 7) * route.samples.total,
      direction: sourceNoise(index * 19 + 11) > .5 ? 1 : -1, color: route.color,
      speed: 34 + sourceNoise(index * 41 + 13) * 26, glow: .55 + sourceNoise(index * 61 + 17) * .45,
      bornAt: -sourceNoise(index * 71 + 19) * BEAD_LIFETIME_MS, lastSplitAt: -BRANCH_COOLDOWN_MS });
  }
  return { kind: 'clanker-routefield', width, height, nodes, hubs: nodes.filter(node => node.hub), routes, beads,
    policy: { MAX_ROUTE_BEADS, BEAD_LIFETIME_MS, BRANCH_COOLDOWN_MS, DIRECTION_CHANGE_WEIGHT: .16, COLOR_CHANGE_CHANCE: .12, SPLIT_CHANCE: .08 },
    stats: { splits: 0, retirements: 0, transitions: 0 }, lastTime: 0 };
}

function sourceBeadPosition(route, distance) {
  const samples = route.samples, clamped = Math.max(0, Math.min(samples.total, distance));
  let low = 0, high = samples.cumulative.length - 1;
  while (low < high) { const middle = Math.floor((low + high + 1) / 2); if (samples.cumulative[middle] <= clamped) low = middle; else high = middle - 1; }
  const segment = Math.min(low, samples.points.length - 2), start = samples.cumulative[segment];
  const length = samples.cumulative[segment + 1] - start, amount = length ? (clamped - start) / length : 0;
  const a = samples.points[segment], b = samples.points[segment + 1];
  return { x: a.x + (b.x - a.x) * amount, y: a.y + (b.y - a.y) * amount };
}

function drawRoutefield(context, scene, now, pref, colors, reducedMotion) {
  const size = pref.size, intensity = pref.intensity;
  const renderTime = reducedMotion ? 0 : now;
  const elapsed = !reducedMotion && scene.lastTime && renderTime > scene.lastTime ? Math.min(64, renderTime - scene.lastTime) : 0;
  if (!reducedMotion) scene.lastTime = renderTime;
  for (const node of scene.hubs) {
    context.save(); context.translate(node.x, node.y); context.rotate(-.28);
    context.strokeStyle = '#0E0F12'; context.globalAlpha = intensity * .72; context.fillRect(-18 * size, -6 * size, 36 * size, 12 * size);
    for (let segment = 0; segment < 3; segment++) { context.fillStyle = colors[(node.color + segment) % colors.length]; context.globalAlpha = intensity * (.5 + segment * .1); context.fillRect((-15 + segment * 11) * size, -3 * size, 8 * size, 6 * size); }
    context.restore();
  }
  for (const route of scene.routes) {
    context.beginPath(); context.moveTo(route.a.x, route.a.y); context.quadraticCurveTo(route.cx, route.cy, route.b.x, route.b.y);
    context.setLineDash([]); context.strokeStyle = '#0E0F12'; context.lineWidth = 3 * size; context.globalAlpha = intensity * .34; context.stroke();
    context.strokeStyle = colors[route.color]; context.lineWidth = size; context.globalAlpha = intensity * .12; context.stroke();
    context.setLineDash([2 * size, 16 * size]); context.lineDashOffset = 0; context.strokeStyle = colors[route.color]; context.lineWidth = 1.2 * size; context.globalAlpha = intensity * .30; context.stroke();
  }
  context.setLineDash([]);
  for (const node of scene.nodes) {
    const radius = (node.hub ? 5 : 3.5) * size;
    context.beginPath(); context.arc(node.x, node.y, radius + 2 * size, 0, Math.PI * 2); context.fillStyle = '#0E0F12'; context.globalAlpha = intensity * .82; context.fill();
    context.beginPath(); context.arc(node.x, node.y, radius, 0, Math.PI * 2); context.fillStyle = colors[node.color]; context.globalAlpha = intensity * (node.hub ? .88 : .62); context.fill();
  }
  const policy = scene.policy;
  for (const bead of scene.beads) {
    if (!elapsed || !scene.routes.length) continue;
    const route = scene.routes[bead.routeIndex];
    if (!route) continue;
    const time = renderTime;
    if (time - bead.bornAt > policy.BEAD_LIFETIME_MS) {
      const index = Math.floor(sourceNoise(time * .001 + bead.routeIndex * 7) * scene.routes.length), respawn = scene.routes[Math.min(index, scene.routes.length - 1)];
      bead.routeIndex = respawn.index; bead.distance = sourceNoise(time * .0013 + respawn.index) * respawn.samples.total;
      bead.direction = sourceNoise(time * .0017 + respawn.index) > .5 ? 1 : -1; bead.color = respawn.color; bead.bornAt = time;
      bead.glow = .55 + sourceNoise(time * .0019) * .45; scene.stats.retirements++; continue;
    }
    bead.distance += bead.speed * size * .001 * elapsed * bead.direction;
    const roll = sourceNoise(time * .0007 + bead.routeIndex * 13 + bead.distance * .001);
    if (roll < policy.DIRECTION_CHANGE_WEIGHT * .02) bead.direction *= -1;
    else if (roll < (policy.DIRECTION_CHANGE_WEIGHT + policy.COLOR_CHANGE_CHANCE) * .02) bead.color = (bead.color + 1) % colors.length;
    if (bead.distance <= 0 || bead.distance >= route.samples.total) {
      const arrivingAt = bead.direction > 0 ? route.b : route.a, leavingFrom = bead.direction > 0 ? route.a : route.b;
      const candidates = arrivingAt.incident.map(index => scene.routes[index]).filter(candidate => candidate && candidate !== route);
      if (!candidates.length) { bead.direction *= -1; bead.distance = Math.max(0, Math.min(route.samples.total, bead.distance)); continue; }
      const forward = candidates.filter(candidate => candidate.a !== leavingFrom && candidate.b !== leavingFrom), pool = forward.length ? forward : candidates;
      const choice = Math.floor(sourceNoise(time * .0009 + bead.routeIndex * 17) * pool.length), next = pool[Math.min(choice, pool.length - 1)];
      bead.routeIndex = next.index; const enterFromB = next.a === arrivingAt;
      bead.direction = enterFromB ? -1 : 1; bead.distance = enterFromB ? next.samples.total : 0;
      if (sourceNoise(time * .0011 + next.index) < policy.COLOR_CHANGE_CHANCE * .2) bead.color = next.color;
      scene.stats.transitions++;
      const cooled = time - arrivingAt.lastBranchAt >= policy.BRANCH_COOLDOWN_MS, wantsSplit = sourceNoise(time * .0021 + next.index * 3) < policy.SPLIT_CHANCE;
      if (cooled && wantsSplit && scene.beads.length < policy.MAX_ROUTE_BEADS) {
        const alternate = candidates.filter(candidate => candidate !== next);
        if (alternate.length) {
          const alt = alternate[Math.floor(sourceNoise(time * .0023 + next.index) * alternate.length)], altFromB = alt.a === arrivingAt;
          scene.beads.push({ routeIndex: alt.index, distance: altFromB ? alt.samples.total : 0, direction: altFromB ? -1 : 1,
            color: alt.color, speed: bead.speed * (.85 + sourceNoise(time * .0027) * .3), glow: .55 + sourceNoise(time * .0029) * .45,
            bornAt: time, lastSplitAt: time });
          arrivingAt.lastBranchAt = time; bead.lastSplitAt = time; scene.stats.splits++;
        }
      }
    }
  }
  while (scene.beads.length > policy.MAX_ROUTE_BEADS) { scene.beads.shift(); scene.stats.retirements++; }
  for (const bead of scene.beads) {
    const route = scene.routes[bead.routeIndex]; if (!route) continue;
    const point = sourceBeadPosition(route, bead.distance), radius = (4 + bead.glow * 1.25) * size;
    context.beginPath(); context.arc(point.x, point.y, radius + 4.2 * size, 0, Math.PI * 2); context.fillStyle = colors[bead.color]; context.globalAlpha = intensity * .22 * bead.glow; context.fill();
    context.beginPath(); context.arc(point.x, point.y, radius, 0, Math.PI * 2); context.strokeStyle = '#0E0F12'; context.lineWidth = 1.35 * size; context.globalAlpha = intensity * .92; context.stroke();
    context.beginPath(); context.arc(point.x, point.y, radius * .76, 0, Math.PI * 2); context.fillStyle = colors[bead.color]; context.globalAlpha = intensity * .98; context.fill();
  }
}

function makeKeneScene(width,height,size,documentObject,colors,staticScale,controls) {
  const upper=[[0,.5],[.09,.5],[.09,.28],[.22,.28],[.22,.1],[.4,.1],[.4,.36],[.5,.36],[.5,.5],[.5,.64],[.6,.64],[.6,.9],[.78,.9],[.78,.72],[.91,.72],[.91,.5],[1,.5]],lower=upper.map(([x,y])=>[x,1-y]);
  const safe=sourceSafeBounds(width,height,size),columns=Math.min(12,Math.max(4,Math.ceil(width/(220*size)))),rows=Math.min(8,Math.max(4,Math.ceil(height/(220*size))));
  const tileWidth=safe.width/columns,tileHeight=safe.height/rows,paths=[],junctions=[];
  const place=(points,column,row)=>points.map(([x,y])=>({x:safe.left+(column+x)*tileWidth,y:safe.top+(row+y)*tileHeight}));
  const placeRotated=(points,cx,cy)=>points.map(([x,y])=>({x:cx-(y-.5)*tileWidth,y:cy+(x-.5)*tileHeight}));
  const add=(transform,color,layer)=>{paths.push({points:transform(upper),color,layer},{points:transform(lower),color:(color+2)%6,layer});};
  for(let row=0;row<rows;row++)for(let column=0;column<columns;column++)add(points=>place(points,column,row),((row*2+column)%6+6)%6,0);
  for(let row=0;row<rows;row++)for(let column=0;column<=columns;column++){const j={x:safe.left+column*tileWidth,y:safe.top+(row+.5)*tileHeight,color:((row*2+column)%6+6)%6};junctions.push(j);add(points=>placeRotated(points,j.x,j.y),(j.color+3)%6,1);}
  for(let row=0;row<rows;row++)for(let column=0;column<columns;column++)add(points=>place(points,column+.5,row+.5),((row*2+column+3)%6+6)%6,0);
  for(let row=0;row<rows;row++)for(let column=0;column<=columns;column++){const j={x:safe.left+(column+.5)*tileWidth,y:safe.top+(row+1)*tileHeight,color:((row*2+column+3)%6+6)%6};junctions.push(j);add(points=>placeRotated(points,j.x,j.y),(j.color+3)%6,1);}
  const graph=new Map(),key=point=>`${point.x.toFixed(3)}:${point.y.toFixed(3)}`,graphPoint=point=>{const k=key(point);if(!graph.has(k))graph.set(k,{x:point.x,y:point.y,key:k,neighbors:new Map()});return graph.get(k);};
  for(const path of paths)for(let i=1;i<path.points.length;i++){const a=graphPoint(path.points[i-1]),b=graphPoint(path.points[i]);a.neighbors.set(b.key,b);b.neighbors.set(a.key,a);}
  const junctionNodes=junctions.map(j=>graph.get(key(j))).filter(Boolean),outside=node=>node&&node.x>=safe.left-tileWidth&&node.x<=safe.right+tileWidth&&node.y>=safe.top-tileHeight&&node.y<=safe.bottom+tileHeight;
  const sceneSeed=sourceNoise(width*31+height*17+Math.round(size*100))*10000,starts=junctionNodes.filter(outside);
  const randomWalk=seed=>{let current=starts[Math.floor(sourceNoise(seed)*starts.length)];if(!current)return[];let previous=null,points=[{x:current.x,y:current.y}];for(let step=0;step<48;step++){let candidates=[...current.neighbors.values()].filter(node=>node!==previous&&outside(node));if(!candidates.length)candidates=[...current.neighbors.values()].filter(outside);if(!candidates.length)break;const choice=Math.floor(sourceNoise(seed+step*37+current.x*.013+current.y*.017)*candidates.length),next=candidates[Math.min(choice,candidates.length-1)];if(!next)break;points.push({x:next.x,y:next.y});previous=current;current=next;}return points;};
  const snakePoints=Array.from({length:36},(_,i)=>randomWalk(sceneSeed+i*113)).filter(route=>route.length>1).slice(0,24);
  const snakeRoutes=snakePoints.map(sourcePolyline);
  const snakes=Array.from({length:64},(_,index)=>{const seed=sceneSeed+index*131;return{routeIndex:snakeRoutes.length?Math.floor(sourceNoise(seed)*snakeRoutes.length):0,reverse:sourceNoise(seed+17)>.5,progress:sourceNoise(seed+23),cycle:0,lengthNoise:sourceNoise(seed+43),lifetimeNoise:sourceNoise(seed+61),speedNoise:sourceNoise(seed+71),lastTime:0,transitionAlpha:1,lastHead:null};});
  const staticCanvas=documentObject.createElement('canvas'),pixelRatio=Math.min(MAX_DPR,staticScale);
  staticCanvas.width=Math.max(1,Math.floor(width*pixelRatio));staticCanvas.height=Math.max(1,Math.floor(height*pixelRatio));
  const ctx=staticCanvas.getContext('2d');
  if(ctx){ctx.setTransform(pixelRatio,0,0,pixelRatio,0,0);ctx.lineCap='round';ctx.lineJoin='round';for(const path of paths){ctx.beginPath();path.points.forEach((point,index)=>index?ctx.lineTo(point.x,point.y):ctx.moveTo(point.x,point.y));ctx.strokeStyle='#0E0F12';ctx.lineWidth=3.4*size;ctx.globalAlpha=path.layer?.2:.24;ctx.stroke();ctx.strokeStyle=colors[path.color];ctx.lineWidth=7*size;ctx.globalAlpha=.025;ctx.stroke();ctx.strokeStyle=colors[path.color];ctx.lineWidth=1.2*size;ctx.globalAlpha=path.layer?.3:.36;ctx.stroke();}for(const j of junctions){ctx.fillStyle=colors[j.color];ctx.globalAlpha=.06;ctx.beginPath();ctx.arc(j.x,j.y,7*size,0,Math.PI*2);ctx.fill();ctx.globalAlpha=.7;ctx.beginPath();ctx.arc(j.x,j.y,1.8*size,0,Math.PI*2);ctx.fill();}ctx.globalAlpha=1;}
  return{kind:'clanker-kene-weave',width,height,paths,junctions,snakeRoutes,snakes,snakeSeed:sceneSeed,staticCanvas,staticScale:pixelRatio,paintTrail:controls.snakePaintTrail===true,trailSegments:[]};
}

function drawKene(context,scene,time,pref,colors,reducedMotion,controls) {
  const{width,height,staticCanvas}=scene,size=pref.size,intensity=pref.intensity,renderTime=reducedMotion?0:time;
  context.lineCap='round';context.lineJoin='round';
  if(staticCanvas){context.save();context.globalAlpha*=intensity;context.drawImage(staticCanvas,0,0,staticCanvas.width,staticCanvas.height,0,0,width,height);context.restore();}
  const snakeCount=Math.round(finite(controls.snakeCount,7,1,64));
  const baseTraverse=16000/Math.max(.25,finite(controls.snakeSpeed,100,25,500)/100);
  const speedVariation=controls.snakeSpeedVariationToggle===true?finite(controls.snakeSpeedVariation,30,0,100)/100:0;
  const lengthVariation=finite(controls.snakeLengthVariation,0,0,100)/100;
  const lifetimeVariation=finite(controls.snakeLifetimeVariation,0,0,100)/100;
  for(let signalIndex=0;signalIndex<snakeCount;signalIndex++){
    if(!scene.snakeRoutes.length||!scene.snakes[signalIndex])break;
    const snake=scene.snakes[signalIndex],previousTime=snake.lastTime,elapsed=previousTime&&renderTime>previousTime?Math.min(80,renderTime-previousTime):0;
    snake.lastTime=renderTime;
    const oldRouteIndex=snake.routeIndex,oldReverse=snake.reverse,oldCycle=snake.cycle,oldRoute=scene.snakeRoutes[oldRouteIndex];
    if(!oldRoute)continue;
    const random=scene.snakeSeed+signalIndex*131+oldCycle*47;
    const tailSteps=Math.max(8,Math.round(64*(1+(snake.lengthNoise*2-1)*lengthVariation*.6)));
    const lengthRatio=tailSteps/64;
    let duration=baseTraverse*(1+(snake.speedNoise*2-1)*speedVariation*.45)*(1+(snake.lifetimeNoise*2-1)*lifetimeVariation*.45);
    if(controls.shorterLastLonger===true&&lengthRatio<1)duration*=1+(1-lengthRatio)*finite(controls.shorterLifetimeScale,100,0,200)/100;
    if(controls.longerDisappearSooner===true&&lengthRatio>1)duration*=Math.max(.2,1-(lengthRatio-1)*finite(controls.longerLifetimeScale,100,0,200)/100);
    const oldHeadProgress=oldReverse?1-snake.progress:snake.progress;
    snake.progress+=elapsed/Math.max(1,duration);const rolledOver=snake.progress>=1;
    if(rolledOver){snake.progress%=1;const anchor=snake.reverse?oldRoute.points[0]:oldRoute.points[oldRoute.points.length-1],nextReverse=sourceNoise(random+17)>.5;let bestIndex=snake.routeIndex,bestDistance=Infinity;
      scene.snakeRoutes.forEach((candidate,index)=>{const endpoint=nextReverse?candidate.points[candidate.points.length-1]:candidate.points[0],distance=Math.hypot(endpoint.x-anchor.x,endpoint.y-anchor.y);if(distance<bestDistance){bestDistance=distance;bestIndex=index;}});
      snake.routeIndex=bestIndex;snake.reverse=nextReverse;snake.cycle++;snake.lengthNoise=sourceNoise(scene.snakeSeed+signalIndex*131+snake.cycle*47+43);snake.lifetimeNoise=sourceNoise(scene.snakeSeed+signalIndex*131+snake.cycle*47+61);snake.speedNoise=sourceNoise(scene.snakeSeed+signalIndex*131+snake.cycle*47+71);snake.transitionAlpha=1;}
    const progress=Math.max(0,Math.min(1,snake.progress)),route=scene.snakeRoutes[snake.routeIndex],reverse=snake.reverse,headProgress=reverse?1-progress:progress,headColorIndex=Math.floor(sourceNoise(random+31)*colors.length),tail=[];
    for(let step=tailSteps;step>=0;step--){const pointProgress=headProgress+(reverse?step:-step)*.0024;if(pointProgress>=0&&pointProgress<=1)tail.push(sourcePointOnPolyline(route,pointProgress));}
    if(tail.length<2)continue;
    const fadeIn=Math.min(2200,duration*.5),elapsedMs=progress*duration,fadeInAlpha=elapsedMs<fadeIn?Math.max(0,elapsedMs/fadeIn):1,remaining=(1-progress)*duration,fadeOut=Math.min(2200,duration*.5),fadeOutAlpha=remaining<fadeOut?Math.max(0,remaining/fadeOut):1;
    const fade=Math.max(Math.min(1,fadeInAlpha,fadeOutAlpha),snake.transitionAlpha);snake.transitionAlpha=Math.max(0,snake.transitionAlpha-elapsed/2200);
    const tailSegments=tail.length-1,fadeBuckets=8;
    const strokeBuckets=(style,lineWidth,alpha,taper=2.25)=>{context.strokeStyle=style;context.lineWidth=lineWidth;for(let bucket=0;bucket<fadeBuckets;bucket++){const first=Math.max(1,Math.floor(bucket*tailSegments/fadeBuckets)+1),last=Math.min(tailSegments,Math.floor((bucket+1)*tailSegments/fadeBuckets));if(first>last)continue;context.beginPath();context.moveTo(tail[first-1].x,tail[first-1].y);for(let i=first;i<=last;i++)context.lineTo(tail[i].x,tail[i].y);const midpoint=((first+last)/2)/tailSegments;context.globalAlpha=intensity*alpha*fade*Math.pow(midpoint,taper);context.stroke();}};
    context.beginPath();context.moveTo(tail[0].x,tail[0].y);for(let i=1;i<tail.length;i++)context.lineTo(tail[i].x,tail[i].y);
    context.strokeStyle=colors[headColorIndex];context.lineWidth=11*size;context.globalAlpha=intensity*fade*.025;context.stroke();context.lineWidth=6.5*size;context.globalAlpha=intensity*fade*.055;context.stroke();
    strokeBuckets('#0E0F12',7.5*size,.72);strokeBuckets(colors[headColorIndex],3*size,1);
    const head=tail[tail.length-1];
    if(scene.paintTrail&&elapsed>0&&snake.lastHead&&snake.lastHead.routeIndex===snake.routeIndex&&snake.lastHead.cycle===snake.cycle){scene.trailSegments.push({x1:snake.lastHead.x,y1:snake.lastHead.y,x2:head.x,y2:head.y,color:headColorIndex,time:renderTime});if(scene.trailSegments.length>MAX_KENE_TRAIL_SEGMENTS)scene.trailSegments.splice(0,scene.trailSegments.length-MAX_KENE_TRAIL_SEGMENTS);}
    snake.lastHead={x:head.x,y:head.y,routeIndex:snake.routeIndex,cycle:snake.cycle};
    context.fillStyle=colors[headColorIndex];context.beginPath();context.arc(head.x,head.y,10*size,0,Math.PI*2);context.globalAlpha=intensity*fade*.045;context.fill();context.beginPath();context.arc(head.x,head.y,6.2*size,0,Math.PI*2);context.globalAlpha=intensity*fade*.12;context.fill();context.beginPath();context.arc(head.x,head.y,5.1*size,0,Math.PI*2);context.fillStyle='#0E0F12';context.globalAlpha=intensity*fade*.8;context.fill();context.beginPath();context.arc(head.x,head.y,3.8*size,0,Math.PI*2);context.fillStyle=colors[headColorIndex];context.globalAlpha=intensity*fade;context.fill();
  }
  if(scene.paintTrail){scene.trailSegments=scene.trailSegments.filter(segment=>renderTime-segment.time<KENE_TRAIL_LIFETIME_MS);context.save();context.lineCap='round';context.lineWidth=Math.max(1.2,2.2*size);for(const segment of scene.trailSegments){const fade=Math.max(0,1-(renderTime-segment.time)/KENE_TRAIL_LIFETIME_MS);context.beginPath();context.moveTo(segment.x1,segment.y1);context.lineTo(segment.x2,segment.y2);context.strokeStyle=colors[segment.color%colors.length];context.globalAlpha=intensity*.3*fade;context.stroke();}context.restore();}else scene.trailSegments.length=0;
}

function makeLcarsScene(width, height, size) {
  const safe = sourceSafeBounds(width, height, size), { left, top, right, bottom } = safe;
  const rail = Math.max(9, Math.min(26, safe.inset * .82)) * Math.max(.65, size), radius = rail * .92;
  const armLongH = safe.width * .30, armLongV = safe.height * .34, armShortH = safe.width * .17, armShortV = safe.height * .19;
  const elbows = [
    { x:left,y:top,dirX:1,dirY:1,armH:armLongH,armV:armLongV,colorIndex:0,accentIndex:1,primary:true },
    { x:right,y:bottom,dirX:-1,dirY:-1,armH:armLongH*.92,armV:armLongV*.86,colorIndex:1,accentIndex:0,primary:true },
    { x:right,y:top,dirX:-1,dirY:1,armH:armShortH,armV:armShortV,colorIndex:1,accentIndex:0,primary:false },
    { x:left,y:bottom,dirX:1,dirY:-1,armH:armShortH*.84,armV:armShortV*1.08,colorIndex:0,accentIndex:1,primary:false },
  ].map(e=>({...e,rail,radius,hx:e.dirX>0?e.x:e.x-e.armH,hy:e.dirY>0?e.y:e.y-rail,vx:e.dirX>0?e.x:e.x-rail,vy:e.dirY>0?e.y:e.y-e.armV}));
  const barGap=4*size, barH=rail*.62;
  const makeBar=(y,x0,x1,seed,colorIndex)=>{const segments=[];let cursor=x0,index=0;while(cursor<x1-barH){const noise=sourceNoise(seed+index*17),segW=Math.min(x1-cursor,barH*(1.6+noise*3.4));segments.push({x:cursor,y,w:segW,h:barH,colorIndex:(colorIndex+index)%6,alphaBand:.34+(index%3)*.1,phase:sourceNoise(seed+index*31+7)});cursor+=segW+barGap;index++;}return {y,x0,x1,segments,seed,barH};};
  const bars=[makeBar(top+rail*1.35,left+armLongH*.55,right-armShortH*1.1,11,0),makeBar(bottom-rail*1.35-barH,left+armShortH*.7,right-armLongH*.48,29,1)];
  const tile=Math.max(10,rail*1.15),tiles=[
    {x:left+armLongH*.30,y:top+rail*2.4,w:tile*2.2,h:tile,colorIndex:1,level:.62,phase:.12},
    {x:left+armLongH*.30+tile*2.6,y:top+rail*2.4,w:tile*1.5,h:tile,colorIndex:0,level:.38,phase:.58},
    {x:right-armShortH*.55,y:bottom-rail*2.4-tile,w:tile*1.9,h:tile,colorIndex:1,level:.71,phase:.33},
    {x:right-armShortH*.55,y:bottom-rail*2.4-tile*2.3,w:tile*1.3,h:tile,colorIndex:0,level:.25,phase:.81},
  ];
  const scans=bars.map((bar,index)=>({barIndex:index,stepCount:Math.max(6,bar.segments.length*2),speed:.55+index*.22,thickness:bar.barH*.38}));
  const scanner = createLcarsScanner();
  return { kind:'clanker-lcars',width,height,elbows,bars,tiles,scans,scanner,scannerControls:{},rail,radius,barH,tile,safeBounds:safe,motionTime:0,motionLastTime:null };
}

function drawCapsule(context,x,y,w,h,r,color,alpha) {
  context.beginPath();
  if (typeof context.roundRect === 'function') context.roundRect(x,y,w,h,r); else context.rect(x,y,w,h);
  context.fillStyle=color; context.globalAlpha=alpha; context.fill();
}

function drawLcars(context,scene,time,pref,colors,reducedMotion) {
  const intensity=pref.intensity,size=pref.size;
  if (reducedMotion) scene.motionLastTime=null;
  else {const elapsed=scene.motionLastTime==null?0:Math.min(120,Math.max(0,time-scene.motionLastTime));scene.motionLastTime=time;scene.motionTime+=elapsed;}
  const renderTime=reducedMotion?0:scene.motionTime,primary=colors[0],accent=colors[1],lilac=colors[5]||colors[1];
  for(const elbow of scene.elbows){
    const baseAlpha=intensity*(elbow.primary?.30:.20),edgeAlpha=intensity*(elbow.primary?.46:.30);
    drawCapsule(context,elbow.hx,elbow.hy,elbow.armH,elbow.rail,elbow.rail/2,colors[elbow.colorIndex],baseAlpha);
    drawCapsule(context,elbow.vx,elbow.vy,elbow.rail,elbow.armV,elbow.rail/2,colors[elbow.colorIndex],baseAlpha);
    if(elbow.primary){const stripe=elbow.rail*.28;
      drawCapsule(context,elbow.hx+elbow.rail*.5,elbow.dirY>0?elbow.hy+elbow.rail-stripe:elbow.hy,Math.max(6,elbow.armH-elbow.rail*.5),stripe,stripe/2,colors[elbow.accentIndex],edgeAlpha*.55);
      drawCapsule(context,elbow.dirX>0?elbow.vx+elbow.rail-stripe:elbow.vx,elbow.vy+elbow.rail*.5,stripe,Math.max(6,elbow.armV-elbow.rail*.5),stripe/2,colors[elbow.accentIndex],edgeAlpha*.55);}
    const endR=elbow.rail*.5;context.beginPath();context.arc(elbow.dirX>0?elbow.hx+elbow.armH-endR:elbow.hx+endR,elbow.hy+endR,endR*.62,0,Math.PI*2);context.fillStyle=primary;context.globalAlpha=intensity*.16;context.fill();
    context.beginPath();context.arc(elbow.vx+endR,elbow.dirY>0?elbow.vy+elbow.armV-endR:elbow.vy+endR,endR*.62,0,Math.PI*2);context.fillStyle=lilac;context.globalAlpha=intensity*.14;context.fill();
  }
  const pulsePeriod=5200;
  for(const bar of scene.bars){
    for(const segment of bar.segments)drawCapsule(context,segment.x,segment.y,segment.w,segment.h,segment.h/2,colors[segment.colorIndex],intensity*segment.alphaBand*.62);
    const clock=((renderTime/pulsePeriod)+bar.seed*.017)%1,pulseSegment=bar.segments[Math.floor(clock*bar.segments.length)];
    if(pulseSegment){drawCapsule(context,pulseSegment.x,pulseSegment.y,pulseSegment.w,pulseSegment.h,pulseSegment.h/2,accent,intensity*.34);drawCapsule(context,pulseSegment.x,pulseSegment.y,pulseSegment.w,pulseSegment.h,pulseSegment.h/2,primary,intensity*.10);}
  }
  for(const tile of scene.tiles){drawCapsule(context,tile.x,tile.y,tile.w,tile.h,tile.h*.32,colors[tile.colorIndex],intensity*.22);
    const breathe=reducedMotion?1:1+Math.sin(renderTime/2400+tile.phase*Math.PI*2)*.12,levelW=(tile.w-tile.h*.55)*Math.max(.12,Math.min(1,tile.level*breathe));
    drawCapsule(context,tile.x+tile.h*.28,tile.y+tile.h*.34,levelW,tile.h*.32,tile.h*.16,colors[(tile.colorIndex+1)%colors.length],intensity*.52);
    drawCapsule(context,tile.x+tile.w-tile.h*.38,tile.y+tile.h*.22,tile.h*.16,tile.h*.56,tile.h*.08,lilac,intensity*.18);}
  for(const scan of scene.scans){const bar=scene.bars[scan.barIndex];if(!bar||!bar.segments.length)continue;
    const step=reducedMotion?Math.floor(scan.stepCount*.38):Math.floor((renderTime/2800*scan.speed)%scan.stepCount),progress=step/scan.stepCount,x=bar.x0+(bar.x1-bar.x0)*progress,w=Math.min(bar.barH*1.4,bar.x1-x);if(w<=0)continue;
    drawCapsule(context,x,bar.y+(bar.barH-scan.thickness)/2,w,scan.thickness,scan.thickness/2,primary,intensity*.20);}
  context.globalAlpha=intensity*.12;context.strokeStyle='#0E0F12';context.lineWidth=size;
  for(const elbow of scene.elbows){const cx=elbow.dirX>0?elbow.x+elbow.rail*.5:elbow.x-elbow.rail*.5,cy=elbow.dirY>0?elbow.y+elbow.rail*.5:elbow.y-elbow.rail*.5;context.beginPath();context.moveTo(cx-elbow.rail*.28,cy);context.lineTo(cx+elbow.rail*.28,cy);context.moveTo(cx,cy-elbow.rail*.28);context.lineTo(cx,cy+elbow.rail*.28);context.stroke();}
  scene.scanner.draw(context, { time:renderTime, reduced:reducedMotion, bounds:scene.safeBounds, size, intensity, colors, controls:scene.scannerControls });
}

function traceGemPolygon(context, shape, radius) {
  context.beginPath();
  if (shape === 0) {
    context.moveTo(0, -radius); context.lineTo(radius * .8, 0); context.lineTo(0, radius); context.lineTo(-radius * .8, 0);
  } else if (shape === 1) {
    context.moveTo(-radius * .78, -radius * .35); context.lineTo(-radius * .18, -radius); context.lineTo(radius * .82, -radius * .42);
    context.lineTo(radius * .58, radius * .72); context.lineTo(-radius * .55, radius * .9);
  } else if (shape === 2) {
    context.moveTo(0, -radius); context.lineTo(radius * .9, radius * .7); context.lineTo(-radius * .9, radius * .7);
  } else {
    context.moveTo(-radius * .72, -radius * .58); context.lineTo(radius * .42, -radius * .88); context.lineTo(radius, 0);
    context.lineTo(radius * .35, radius * .86); context.lineTo(-radius * .82, radius * .52);
  }
  context.closePath();
}

function boundedSpriteDpr(sides, requestedDpr, maxPixels) {
  const logicalPixels = sides.reduce((total, side) => total + side * side, 0);
  let dpr = Math.min(requestedDpr, Math.sqrt(maxPixels / Math.max(1, logicalPixels)));
  const backingPixels = scale => sides.reduce((total, side) => {
    const dimension = Math.max(1, Math.ceil(side * scale));
    return total + dimension * dimension;
  }, 0);
  if (backingPixels(dpr) > maxPixels) {
    let low = 0, high = dpr;
    for (let iteration = 0; iteration < 20; iteration++) {
      const middle = (low + high) / 2;
      if (backingPixels(middle) <= maxPixels) low = middle;
      else high = middle;
    }
    dpr = low;
  }
  return dpr;
}

function sourceDriftRadius(shard, size, controls) {
  if (controls.legacySizeVariation != null) {
    const variation = controls.legacySizeVariation / 100;
    return Math.max(1.5 * size, (shard.baseRadius + shard.radiusNoise * 5 * variation) * size);
  }
  const floor = finite(controls.gemSizeFloor, 0, 0, 1000);
  const ceiling = finite(controls.gemSizeCeiling, floor, floor, 1000);
  const unitNoise = Math.max(0, Math.min(1, (shard.radiusNoise + 1) / 2));
  return Math.max(0, shard.baseRadius * (floor + (ceiling - floor) * unitNoise) / 100 * size);
}

function createGemGlowSprites(shards, size, colors, documentObject, requestedDpr, controls) {
  const brightShards = shards.filter(shard => shard.glowNoise < controls.glowLikelihood);
  const geometries = brightShards.map(shard => {
    const radius = sourceDriftRadius(shard, size, controls);
    if (radius <= 0) return null;
    const blur = 9 * size;
    const padding = radius + blur * 3;
    return { shard, radius, blur, padding, side: padding * 2 };
  });
  const validGeometries = geometries.filter(Boolean);
  const spriteDpr = boundedSpriteDpr(validGeometries.map(gem => gem.side), requestedDpr, MAX_GEM_GLOW_SPRITE_PIXELS);
  const sprites = new Map();
  for (const gem of validGeometries) {
    const canvas = documentObject.createElement('canvas');
    canvas.width = Math.max(1, Math.ceil(gem.side * spriteDpr));
    canvas.height = canvas.width;
    const context = canvas.getContext('2d');
    if (!context) continue;
    context.setTransform(spriteDpr, 0, 0, spriteDpr, 0, 0);
    context.translate(gem.padding, gem.padding);
    traceGemPolygon(context, gem.shard.shape, gem.radius);
    context.fillStyle = colors[gem.shard.color];
    context.shadowColor = colors[gem.shard.color];
    context.shadowBlur = gem.blur * spriteDpr / requestedDpr;
    context.fill();
    sprites.set(gem.shard, { canvas, padding: gem.padding, side: gem.side });
  }
  return sprites;
}

function makeGemScene(width,height,size,documentObject,colors,dpr,controls) {
  const safe=sourceSafeBounds(width,height,size),baseCount=Math.max(140,Math.ceil(width*height/5600)),count=Math.min(MAX_PARTICLES,Math.ceil(baseCount*2.5));
  const shards=Array.from({length:count},(_,index)=>{const seed=index*47+11;return {
    x:safe.left+sourceNoise(seed)*safe.width,y:safe.top+sourceNoise(seed+5)*safe.height,baseRadius:9,radiusNoise:sourceNoise(seed+9)*2-1,
    stretch:.7+sourceNoise(seed+13)*.55,rotation:sourceNoise(seed+17)*Math.PI*2,angle:0,color:index%6,shape:index%4,phase:sourceNoise(seed+23)*Math.PI*2,
    drift:(3+sourceNoise(seed+29)*9)*size,driftSpeedNoise:sourceNoise(seed+43),rotationNoise:sourceNoise(seed+47),rotationSpeedNoise:sourceNoise(seed+53),
    rotationDirection:sourceNoise(seed+59)<.5?-1:1,glowNoise:sourceNoise(seed+31),intensityNoise:sourceNoise(seed+37)*2-1,renderX:null,renderY:null};});
  return {kind:'clanker-gem-drift',width,height,baseCount,driftRenderTime:null,shards,
    glowSprites:createGemGlowSprites(shards,size,colors,documentObject,dpr,controls)};
}

function drawGem(context,scene,time,pref,colors,reducedMotion,controls) {
  const size=pref.size,intensity=pref.intensity,previousTime=scene.driftRenderTime;
  scene.driftRenderTime=time;
  const elapsed=previousTime==null?0:(time<=previousTime?0:Math.min(250,time-previousTime));
  const lerp=previousTime==null?1:(time<=previousTime?0:1-Math.exp(-elapsed/48));
  const count=Math.min(scene.shards.length, Math.round(scene.baseCount * controls.totalQuantity * (scene.pressureScale || 1)));
  for(let index=0;index<count;index++){const shard=scene.shards[index];
    const speed=controls.driftSpeed*(1+(shard.driftSpeedNoise*2-1)*controls.driftSpeedVariation*.65),phaseTime=reducedMotion?0:time*speed;
    const rawX=shard.x+Math.sin(phaseTime/(5900+index%7*340)+shard.phase)*shard.drift*speed;
    const rawY=shard.y+Math.cos(phaseTime/(7000+index%5*410)+shard.phase)*shard.drift*.72*speed;
    if(shard.renderX==null){shard.renderX=rawX;shard.renderY=rawY;}else{shard.renderX+=(rawX-shard.renderX)*lerp;shard.renderY+=(rawY-shard.renderY)*lerp;}
    const rotationSpeed=controls.rotationSpeed*(1+(shard.rotationSpeedNoise*2-1)*controls.rotationSpeedVariation*.65);
    if(!reducedMotion&&shard.rotationNoise<controls.rotationLikelihood&&elapsed>0)shard.angle+=elapsed*.00045*rotationSpeed*shard.rotationDirection;
    const x=shard.renderX,y=shard.renderY,radius=sourceDriftRadius(shard, size, controls),bright=shard.glowNoise<controls.glowLikelihood;
    if (radius <= 0) continue;
    const alphaScale=controls.middleIntensity*Math.max(0,1+shard.intensityNoise*.28*controls.intensityVariation),rotation=shard.rotation+shard.angle,edge=Math.max(0,Math.min(1,Math.min(x,y,scene.width-x,scene.height-y)/(radius+12*size)));
    if(!edge)continue;context.save();context.translate(x,y);context.rotate(rotation);context.scale(shard.stretch,1);traceGemPolygon(context,shard.shape,radius);
    context.fillStyle=colors[shard.color];context.strokeStyle='#0E0F12';context.lineWidth=(bright?2:1.4)*size;context.globalAlpha=Math.min(1,intensity*alphaScale*(bright?.62:.22))*edge;
    const glowSprite=bright?scene.glowSprites?.get(shard):null;
    if(glowSprite){context.shadowBlur=0;context.drawImage(glowSprite.canvas,-glowSprite.padding,-glowSprite.padding,glowSprite.side,glowSprite.side);}
    else if(bright){context.shadowColor=colors[shard.color];context.shadowBlur=9*size;context.fill();context.shadowBlur=0;}
    else context.fill();
    context.globalAlpha=Math.min(1,intensity*alphaScale*(bright?.8:.34))*edge;context.stroke();context.beginPath();context.moveTo(0,-radius*.7);context.lineTo(0,0);context.lineTo(radius*.5,radius*.34);context.strokeStyle=colors[(shard.color+2)%colors.length];context.lineWidth=.9*size;context.globalAlpha=Math.min(1,intensity*alphaScale*(bright?.58:.26))*edge;context.stroke();context.restore();
  }
}

function emojiDriftBaseCount(width, height) {
  return Math.max(140, Math.ceil(width * height / 5600));
}

function makeEmojiDriftScene(width, height, size, controls, emojiAssets) {
  const safeBounds = sourceSafeBounds(width, height, size);
  const baseCount = emojiDriftBaseCount(width, height);
  const count = Math.min(MAX_PARTICLES, Math.ceil(baseCount * 2.5));
  const emojiDecks = createEmojiDecks(emojiAssets, controls, width * 31 + height * 17 + Math.round(size * 100));
  const systemGlyphs = createEmojiDeck(SYSTEM_EMOJI_GLYPHS, width * 17 + height * 31);
  return { kind: 'clanker-emoji-drift', width, height, baseCount: Math.min(baseCount, count), driftRenderTime: null, emojiAssets, emojiDecks,
    shards: Array.from({ length: count }, (_, index) => {
      const seed = index * 47 + 11;
      let randomState = (Math.floor(seed * 8191 + index * 131) >>> 0) || 1;
      const random = () => { randomState = (randomState * 1664525 + 1013904223) >>> 0; return randomState / 0x100000000; };
      const phase = sourceNoise(seed + 23) * Math.PI * 2;
      return { x: safeBounds.left + sourceNoise(seed) * safeBounds.width,
        y: safeBounds.top + sourceNoise(seed + 5) * safeBounds.height, baseRadius: 9,
        radiusNoise: sourceNoise(seed + 9) * 2 - 1,
        rotation: sourceNoise(seed + 17) * Math.PI * 2, angle: 0, color: index % 6,
        phase, headingX: Math.cos(phase), headingY: Math.sin(phase), drift: (3 + sourceNoise(seed + 29) * 9) * size,
        driftSpeedNoise: sourceNoise(seed + 43), rotationNoise: sourceNoise(seed + 47),
        rotationSpeedNoise: sourceNoise(seed + 53), rotationDirection: sourceNoise(seed + 59) < .5 ? -1 : 1,
        glowNoise: sourceNoise(seed + 31), intensityNoise: sourceNoise(seed + 37) * 2 - 1,
        driftMotionTime: 0, glyph: systemGlyphs.next(),
        artwork: chooseEmojiArtwork(emojiDecks, controls, random) };
    }) };
}

function makeCodeRainScene(pattern, width, height, size, controls, emojiAssets) {
  const mode = pattern === 'clanker-emoji-rain' ? 'emoji' : 'matrix';
  let seed = Math.floor(width * 65537 + height * 257 + size * 8191) >>> 0;
  const random = () => { seed = (seed * 1664525 + 1013904223) >>> 0; return seed / 0x100000000; };
  return { kind: pattern, width, height, mode, lastTime: null, random,
    rain: createJunctionRainScene({ width, height, size, mode,
      controls: junctionRendererControls(pattern, controls),
      emojiCharset: SYSTEM_EMOJI_GLYPHS, emojiAssets, random }) };
}

function drawEmojiSprite(context, emojiSprites, sprite, x, y, width, height, { centered = false, glowColor = '' } = {}) {
  const left = centered ? x - width / 2 : x;
  const top = centered ? y - height / 2 : y;
  if (glowColor) {
    const glow = emojiSprites.glow(glowColor);
    if (glow) {
      context.shadowBlur = 0;
      context.drawImage(glow.canvas, left - width * .45, top - height * .45, width * 1.9, height * 1.9);
    }
  }
  context.shadowBlur = 0;
  context.drawImage(sprite.canvas, left, top, width, height);
}

function rainRandom(scene) { return scene.random(); }

function sourceDriftFrame(scene, time) {
  const previous = scene.driftRenderTime;
  scene.driftRenderTime = time;
  if (!Number.isFinite(previous) || time <= previous) return { lerp: Number.isFinite(previous) ? 0 : 1, elapsed: 0 };
  const elapsed = Math.min(MAX_FRAME_DELTA, Math.max(0, time - previous));
  return { lerp: 1 - Math.exp(-elapsed / 48), elapsed };
}

function sourceDriftState(shard, index, size, frame, controls) {
  const driftSpeed = controls.driftSpeed * (1 + (shard.driftSpeedNoise * 2 - 1) * controls.driftSpeedVariation * .65);
  const phaseTime = shard.driftMotionTime;
  const driftX = Math.sin(phaseTime / (5900 + index % 7 * 340) + shard.phase) * shard.drift * driftSpeed;
  const driftY = Math.cos(phaseTime / (7000 + index % 5 * 410) + shard.phase) * shard.drift * .72 * driftSpeed;
  const rawX = shard.x + driftX, rawY = shard.y + driftY;
  if (!Number.isFinite(shard.renderX) || !Number.isFinite(shard.renderY)) { shard.renderX = rawX; shard.renderY = rawY; }
  else { shard.renderX += (rawX - shard.renderX) * frame.lerp; shard.renderY += (rawY - shard.renderY) * frame.lerp; }
  if (frame.elapsed > 0 && controls.driftSpeed > 0 && shard.rotationNoise < controls.rotationLikelihood)
    shard.angle += frame.elapsed * .00045 * controls.rotationSpeed * (1 + (shard.rotationSpeedNoise * 2 - 1) * controls.rotationSpeedVariation * .65) * shard.rotationDirection;
  return { x: shard.renderX, y: shard.renderY,
    radius: sourceDriftRadius(shard, size, controls),
    bright: shard.glowNoise < controls.glowLikelihood,
    alphaScale: controls.middleIntensity * Math.max(0, 1 + shard.intensityNoise * .28 * controls.intensityVariation),
    rotation: shard.rotation + shard.angle };
}

function makeSourceScene(pattern, width, height, documentObject, colors, size = 1, staticScale = 0, canvasDpr = 1, controls = {}, emojiAssets = []) {
  if (pattern === 'clanker-routefield') return makeRoutefieldScene(width, height, size);
  if (pattern === 'clanker-kene-weave') return makeKeneScene(width, height, size, documentObject, colors, staticScale, controls);
  if (pattern === 'clanker-lcars') return makeLcarsScene(width, height, size);
  if (pattern === 'clanker-gem-drift') return makeGemScene(width, height, size, documentObject, colors, canvasDpr, driftRendererControls(controls));
  if (pattern === 'clanker-emoji-drift') return makeEmojiDriftScene(width, height, size, driftRendererControls(controls), emojiAssets);
  if (pattern === 'clanker-matrix-rain' || pattern === 'clanker-emoji-rain') return makeCodeRainScene(pattern, width, height, size, controls, emojiAssets);
  if (pattern === 'synapse') {
    const grid = 92;
    const cols = Math.ceil(width / grid), rows = Math.ceil(height / grid);
    const count = Math.min(MAX_PARTICLES, Math.max(48, Math.ceil(width * height / 18000)));
    const neurons = Array.from({ length: count }, (_, index) => {
      const seed = index * 31 + 7;
      return { x: sourceNoise(seed) * width, y: sourceNoise(seed + 5) * height, color: index % 6,
        radius: 1.2 + sourceNoise(seed + 11) * 2.2, phase: sourceNoise(seed + 17) * Math.PI * 2 };
    });
    const edges = [];
    neurons.forEach((node, index) => {
      const nearby = neurons.slice(index + 1).map(other => ({ other, distance: Math.hypot(node.x - other.x, node.y - other.y) }))
        .filter(item => item.distance < grid * 1.7).sort((a, b) => a.distance - b.distance).slice(0, 2);
      nearby.forEach(item => edges.push({ a: node, b: item.other, color: (index + edges.length) % 6 }));
    });
    const pulses = Array.from({ length: 18 }, (_, index) => {
      const seed = index * 43 + 19;
      const pulse = { horizontal: sourceNoise(seed + 7) > .5, speed: .025 + sourceNoise(seed + 3) * .035,
        phase: sourceNoise(seed + 13), color: index % 6 };
      pulse.anchor = Math.floor(sourceNoise(seed + 11) * ((pulse.horizontal ? rows : cols) + 1)) * grid;
      return pulse;
    });
    return { kind: pattern, width, height, neurons, edges, pulses };
  }
  if (pattern === 'rain') {
    const drops = Array.from({ length: 130 }, (_, index) => {
      const seed = index * 37 + 5;
      return { x: sourceNoise(seed) * width, length: 20 + sourceNoise(seed + 3) * 52,
        speed: .035 + sourceNoise(seed + 7) * .07, phase: sourceNoise(seed + 11),
        alpha: .15 + sourceNoise(seed + 17) * .24, color: index % 6 };
    });
    const streaks = colors.map(color => {
      const surface = documentObject.createElement('canvas');
      surface.width = 4; surface.height = 128;
      const paint = surface.getContext('2d');
      if (paint) {
        const gradient = paint.createLinearGradient(0, 0, 0, 128);
        gradient.addColorStop(0, 'transparent'); gradient.addColorStop(1, color);
        paint.fillStyle = gradient; paint.fillRect(0, 0, 4, 128);
      }
      return surface;
    });
    return { kind: pattern, width, height, drops, streaks };
  }
  if (pattern === 'constellations') {
    const stars = Array.from({ length: 88 }, (_, i) => {
      const seed = i * 41 + 3;
      return { x: sourceNoise(seed) * width, y: sourceNoise(seed + 5) * height,
        driftX: 2 + sourceNoise(seed + 7) * 8, driftY: 2 + sourceNoise(seed + 11) * 8,
        r: .8 + sourceNoise(seed + 13) * 1.8, phase: sourceNoise(seed + 17) * Math.PI * 2, color: i % 6 };
    });
    return { kind: pattern, width, height, stars };
  }
  if (pattern === 'perlin-flow') {
    const count = Math.min(MAX_PARTICLES, Math.max(54, Math.ceil(width * height / 24000)));
    const streams = Array.from({ length: count }, (_, index) => {
      const seed = index * 53 + 7;
      let x = sourceNoise(seed) * width, y = sourceNoise(seed + 5) * height;
      const points = [{ x, y }];
      for (let step = 0; step < 42; step++) {
        const noise = sourceSmoothNoise(x * .0038 + index * .17, y * .0038 + 80);
        const angle = noise * Math.PI * 4 + index * .07;
        x += Math.cos(angle) * 11; y += Math.sin(angle) * 11;
        if (x < -12 || x > width + 12 || y < -12 || y > height + 12) break;
        points.push({ x, y });
      }
      return { ...sourcePolyline(points), color: index % 6, phase: sourceNoise(seed + 11) };
    }).filter(stream => stream.points.length > 4);
    return { kind: pattern, width, height, streams };
  }
  if (pattern === 'petals') {
    const petals = Array.from({ length: 64 }, (_, index) => {
      const seed = index * 47 + 3;
      return { x: sourceNoise(seed) * width, size: 3 + sourceNoise(seed + 5) * 5,
        rot: sourceNoise(seed + 7) * Math.PI * 2, vr: (-sourceNoise(seed + 11) + .5) * .0012,
        speed: .018 + sourceNoise(seed + 13) * .028, phase: sourceNoise(seed + 17),
        drift: sourceNoise(seed + 19) * Math.PI * 2, wobble: 8 + sourceNoise(seed + 23) * 22, color: index % 6 };
    });
    return { kind: pattern, width, height, petals };
  }
  if (pattern === 'sparkles') {
    const sparkles = Array.from({ length: 96 }, (_, i) => {
      const seed = i * 43 + 13;
      return { x: sourceNoise(seed) * width, y: sourceNoise(seed + 5) * height,
        size: 2 + sourceNoise(seed + 7) * 5, phase: sourceNoise(seed + 11) * Math.PI * 2,
        speed: .00045 + sourceNoise(seed + 17) * .00085, life: .45 + sourceNoise(seed + 19) * .55,
        color: i % 6, bright: i % 13 === 0 };
    });
    return { kind: pattern, width, height, sparkles };
  }
  if (pattern === 'embers') {
    const embers = Array.from({ length: 96 }, (_, index) => {
      const seed = index * 59 + 7;
      return { x: sourceNoise(seed) * width, phase: sourceNoise(seed + 5), speed: .012 + sourceNoise(seed + 11) * .03,
        r: .7 + sourceNoise(seed + 13) * 1.8, wobble: sourceNoise(seed + 17) * Math.PI * 2,
        drift: 5 + sourceNoise(seed + 19) * 20, color: [1, 4, 3][index % 3], bright: index % 11 === 0 };
    });
    const spriteSides = embers.map(ember => {
      const radius = ember.r * size, blur = (ember.bright ? 10 : 4) * size;
      return Math.max(1, (radius + blur * 3) * 2);
    });
    const spriteDpr = boundedSpriteDpr(spriteSides, canvasDpr, MAX_EMBER_SPRITE_PIXELS);
    return { kind: pattern, width, height, embers, spriteDpr };
  }
  return null;
}

function emojiWrapOffset(position, extent, margin) {
  if (position >= -margin && position <= extent + margin) return 0;
  const span = extent + margin * 2;
  return ((position + margin) % span + span) % span - margin - position;
}

function drawSourceScene(context, scene, now, pref, palette, reducedMotion, documentObject, controls, obstacleCache, driftControls, emojiSprites) {
  const { width, height } = scene;
  const time = reducedMotion ? 0 : now;
  const size = pref.size;
  const colors = palette;
  context.clearRect(0, 0, width, height);
  if (scene.kind === 'clanker-kene-weave') {
    drawKene(context, scene, time, pref, colors, reducedMotion, controls);
  } else if (scene.kind === 'clanker-routefield') {
    drawRoutefield(context, scene, time, pref, colors, reducedMotion);
  } else if (scene.kind === 'clanker-lcars') {
    drawLcars(context, scene, time, pref, colors, reducedMotion);
  } else if (scene.kind === 'clanker-gem-drift') {
    drawGem(context, scene, time, pref, colors, reducedMotion, driftControls);
  } else if (scene.kind === 'clanker-emoji-drift') {
    const frame = sourceDriftFrame(scene, time);
    const count = Math.min(scene.shards.length, Math.round(scene.baseCount * driftControls.totalQuantity * (scene.pressureScale || 1)));
    const previewStride = Math.max(1, Math.ceil(count / EMOJI_DRIFT_PREVIEW_SLOTS));
    context.textAlign = 'center';
    context.textBaseline = 'middle';
    for (let index = 0; index < count; index++) {
      const shard = scene.shards[index];
      if (!reducedMotion && frame.elapsed > 0) {
        const speedScale = .9 * driftControls.driftSpeed * (1 + (shard.driftSpeedNoise * 2 - 1) * driftControls.driftSpeedVariation * .9);
        const travel = 7.5 * size * speedScale * frame.elapsed / 1000;
        shard.x += shard.headingX * travel;
        shard.y += shard.headingY * travel;
        shard.driftMotionTime += frame.elapsed * speedScale;
      }
      const drift = sourceDriftState(shard, index, size, frame, driftControls);
      if (drift.radius <= 0) continue;
      if (shard.artwork && !shard.loadedArtwork) {
        shard.loadedArtwork = emojiSprites?.get(shard.artwork);
        if (shard.loadedArtwork) shard.artworkArrived = time;
      }
      const artwork = shard.loadedArtwork;
      const color = colors[shard.color];
      const imageHeight = Math.max(8, drift.radius * 2.3);
      const imageWidth = artwork ? imageHeight * artwork.width / artwork.height : imageHeight;
      const margin = Math.hypot(imageWidth, imageHeight) * (drift.bright ? .95 : .5);
      const wrapX = emojiWrapOffset(drift.x, scene.width, margin);
      const wrapY = emojiWrapOffset(drift.y, scene.height, margin);
      if (wrapX || wrapY) {
        shard.x += wrapX;
        shard.y += wrapY;
        shard.renderX += wrapX;
        shard.renderY += wrapY;
      }
      if (!artwork && shard.artwork && index % previewStride !== 0) continue;
      const alpha = Math.min(1, pref.intensity * drift.alphaScale * (drift.bright ? .78 : .34));
      if (alpha <= 0) continue;
      context.save();
      context.translate(shard.renderX, shard.renderY);
      context.rotate(drift.rotation);
      if (artwork) {
        const fade = reducedMotion ? 1 : clamp((time - shard.artworkArrived) / 180, 0, 1);
        if (fade < 1 && shard.nativeArtwork) {
          context.globalAlpha = alpha * (1 - fade);
          drawEmojiSprite(context, emojiSprites, shard.nativeArtwork, 0, 0, imageHeight, imageHeight, { centered: true });
        }
        context.globalAlpha = alpha * fade;
        drawEmojiSprite(context, emojiSprites, artwork, 0, 0, imageWidth, imageHeight,
          { centered: true, glowColor: drift.bright ? color : '' });
      } else {
        context.globalAlpha = alpha;
        shard.nativeArtwork ||= emojiSprites?.native(shard.glyph, color);
        if (shard.nativeArtwork) {
          drawEmojiSprite(context, emojiSprites, shard.nativeArtwork, 0, 0, imageHeight, imageHeight,
            { centered: true, glowColor: drift.bright ? color : '' });
        } else {
          context.font = `${imageHeight}px emoji, system-ui, sans-serif`;
          context.fillStyle = color;
          context.fillText(shard.glyph, 0, 0);
        }
      }
      context.restore();
    }
  } else if (scene.kind === 'clanker-matrix-rain' || scene.kind === 'clanker-emoji-rain') {
    const rain = scene.rain;
    let deltaMs = rain.lastTime == null ? 0 : Math.min(MAX_FRAME_DELTA, Math.max(0, time - rain.lastTime));
    rain.lastTime = time;
    const random = () => rainRandom(scene);
    if (reducedMotion) {
      stepJunctionRain(rain, { controls: rain.controls, reduced: true, hitAt: obstacleCache?.hitAt, random });
    } else while (deltaMs > 0) {
      const stepMs = Math.min(50, deltaMs);
      const deltaSeconds = stepMs / 1000;
      stepJunctionRain(rain, { controls: rain.controls, deltaSeconds, reduced: reducedMotion,
        hitAt: obstacleCache?.hitAt, random });
      deltaMs -= stepMs;
    }
    const drops = rain.drops;
    context.textBaseline = 'alphabetic'; context.textAlign = 'left';
    context.font = `${Math.max(3, rain.fontSize)}px monospace`;
    for (const behind of [true, false]) for (const drop of drops) {
      if (drop.behind !== behind) continue;
      const paletteIndex = Math.floor(drop.paletteVariant * colors.length) % colors.length;
      context.globalAlpha = Math.min(1, pref.intensity * drop.alpha);
      context.fillStyle = variedRainColor(colors[paletteIndex] || colors[0], drop.colorShift, rain.controls.colorVariance);
      context.font = `${Math.max(3, Math.round(rain.fontSize * drop.scale))}px ${drop.emoji ? 'emoji, system-ui, sans-serif' : 'monospace'}`;
      const artwork = drop.emoji ? emojiSprites?.get(drop.artwork) : null;
      if (artwork) {
        const imageHeight = Math.max(5, Math.round(rain.fontSize * drop.scale));
        const imageWidth = imageHeight * artwork.width / artwork.height;
        drawEmojiSprite(context, emojiSprites, artwork, drop.x, drop.y - imageHeight, imageWidth, imageHeight);
      } else context.fillText(drop.ch, drop.x, drop.y);
    }
  } else if (scene.kind === 'synapse') {
    for (const edge of scene.edges) {
      context.beginPath(); context.moveTo(edge.a.x, edge.a.y); context.lineTo(edge.b.x, edge.b.y);
      context.strokeStyle = colors[edge.color]; context.lineWidth = .7 * size; context.globalAlpha = .12 * pref.intensity; context.stroke();
    }
    for (const node of scene.neurons) {
      const pulse = .72 + Math.sin(time / 2600 + node.phase) * .18;
      context.beginPath(); context.arc(node.x, node.y, node.radius * size * pulse, 0, Math.PI * 2);
      context.fillStyle = colors[node.color]; context.globalAlpha = .34 * pref.intensity; context.fill();
    }
    for (const p of scene.pulses) {
      const span = (p.horizontal ? width : height) + 84;
      const head = (time * p.speed + p.phase * span) % span - 42;
      const x = p.horizontal ? head : p.anchor, y = p.horizontal ? p.anchor : head;
      const tx = x - (p.horizontal ? 42 : 0), ty = y - (p.horizontal ? 0 : 42);
      const gradient = context.createLinearGradient(tx, ty, x, y);
      gradient.addColorStop(0, 'transparent'); gradient.addColorStop(1, colors[p.color]);
      context.strokeStyle = gradient; context.globalAlpha = .56 * pref.intensity; context.lineWidth = 1.4 * size;
      context.beginPath(); context.moveTo(tx, ty); context.lineTo(x, y); context.stroke();
      context.globalAlpha = .9 * pref.intensity; context.fillStyle = colors[p.color];
      context.beginPath(); context.arc(x, y, 2 * size, 0, Math.PI * 2); context.fill();
    }
  } else if (scene.kind === 'rain') {
    for (const drop of scene.drops) {
      const length = drop.length * size, span = height + length * 2;
      const y = ((drop.phase + time / 1000 * drop.speed) % 1) * span - length;
      const lineWidth = 1.2 * Math.min(2, Math.max(.6, size));
      context.globalAlpha = drop.alpha * pref.intensity;
      context.drawImage(scene.streaks[drop.color], drop.x - lineWidth / 2, y - length, lineWidth, length);
    }
  } else if (scene.kind === 'constellations') {
    const points = scene.stars.map(star => ({ ...star,
      drawX: star.x + Math.sin(time / 8500 + star.phase) * star.driftX,
      drawY: star.y + Math.cos(time / 9800 + star.phase) * star.driftY }));
    context.lineWidth = .6 * size;
    for (let i = 0; i < points.length; i++) for (let j = i + 1; j < points.length; j++) {
      const dx = points[i].drawX - points[j].drawX, dy = points[i].drawY - points[j].drawY;
      const distance = Math.sqrt(dx * dx + dy * dy);
      if (distance >= 148) continue;
      context.strokeStyle = colors[(points[i].color + points[j].color) % colors.length];
      context.globalAlpha = (1 - distance / 148) * .16 * pref.intensity;
      context.beginPath(); context.moveTo(points[i].drawX, points[i].drawY); context.lineTo(points[j].drawX, points[j].drawY); context.stroke();
    }
    for (const star of points) {
      const twinkle = .5 + .5 * Math.sin(time / 1700 + star.phase);
      context.fillStyle = colors[star.color]; context.globalAlpha = (.18 + twinkle * .34) * pref.intensity;
      context.beginPath(); context.arc(star.drawX, star.drawY, star.r * size, 0, Math.PI * 2); context.fill();
    }
  } else if (scene.kind === 'perlin-flow') {
    for (const [index, stream] of scene.streams.entries()) {
      context.beginPath();
      stream.points.forEach((point, pointIndex) => pointIndex ? context.lineTo(point.x, point.y) : context.moveTo(point.x, point.y));
      context.strokeStyle = colors[stream.color]; context.lineWidth = Math.max(.65, size * .85);
      context.globalAlpha = .16 * pref.intensity; context.stroke();
      if (index % 6 !== 0) continue;
      const head = sourcePointOnPolyline(stream, time / (10500 + index * 37) + stream.phase);
      context.beginPath(); context.arc(head.x, head.y, 2.1 * size, 0, Math.PI * 2);
      context.fillStyle = colors[(stream.color + 2) % colors.length]; context.globalAlpha = .8 * pref.intensity; context.fill();
    }
  } else if (scene.kind === 'petals') {
    for (const p of scene.petals) {
      const progress = (p.phase + time / 1000 * p.speed) % 1;
      const y = progress * (height + 40) - 20, x = p.x + Math.sin(time / 2600 + p.drift) * p.wobble;
      context.save(); context.translate(x, y); context.rotate(p.rot + time * p.vr);
      context.globalAlpha = .24 * pref.intensity; context.fillStyle = colors[p.color];
      context.beginPath(); context.ellipse(-p.size * .2 * size, 0, p.size * .6 * size, p.size * .3 * size, .3, 0, Math.PI * 2); context.fill();
      context.globalAlpha = .16 * pref.intensity;
      context.beginPath(); context.ellipse(p.size * .2 * size, 0, p.size * .6 * size, p.size * .3 * size, -.3, 0, Math.PI * 2); context.fill();
      context.restore();
    }
  } else if (scene.kind === 'sparkles') {
    for (const sparkle of scene.sparkles) {
      const glow = .5 + .5 * Math.sin(time * sparkle.speed + sparkle.phase);
      const alpha = (.06 + glow * (sparkle.bright ? .42 : .2)) * sparkle.life * pref.intensity;
      const radius = sparkle.size * (.72 + glow * .28) * size;
      context.save(); context.translate(sparkle.x, sparkle.y); context.fillStyle = colors[sparkle.color]; context.globalAlpha = alpha;
      context.beginPath(); context.moveTo(0, -radius); context.quadraticCurveTo(radius * .15, -radius * .15, radius, 0);
      context.quadraticCurveTo(radius * .15, radius * .15, 0, radius); context.quadraticCurveTo(-radius * .15, radius * .15, -radius, 0);
      context.quadraticCurveTo(-radius * .15, -radius * .15, 0, -radius); context.fill(); context.restore();
    }
  } else if (scene.kind === 'embers') {
    const sprites = scene.sprites || (scene.sprites = scene.embers.map(ember => {
      const radius = ember.r * size, blur = (ember.bright ? 10 : 4) * size;
      const padding = radius + blur * 3, logicalSize = Math.max(1, padding * 2);
      const sprite = documentObject.createElement('canvas');
      const dpr = Math.min(scene.spriteDpr, MAX_DPR);
      const backingSize = Math.max(1, Math.ceil(logicalSize * dpr));
      sprite.width = backingSize; sprite.height = backingSize;
      const spriteContext = sprite.getContext('2d');
      if (!spriteContext) return null;
      spriteContext.setTransform(backingSize / logicalSize, 0, 0, backingSize / logicalSize, 0, 0);
      spriteContext.fillStyle = colors[ember.color]; spriteContext.shadowColor = colors[ember.color]; spriteContext.shadowBlur = blur;
      spriteContext.beginPath(); spriteContext.arc(logicalSize / 2, logicalSize / 2, radius, 0, Math.PI * 2); spriteContext.fill();
      return { canvas: sprite, width: logicalSize, height: logicalSize };
    }));
    context.globalCompositeOperation = 'lighter';
    for (const [index, ember] of scene.embers.entries()) {
      const lifeRatio = (ember.phase + time / 1000 * ember.speed) % 1;
      const fade = Math.min(1, lifeRatio * 7, (1 - lifeRatio) * 7);
      const x = ember.x + Math.sin(time / 1800 + ember.wobble) * ember.drift;
      const y = height + 18 - lifeRatio * (height + 36);
      const sprite = sprites[index];
      context.globalAlpha = fade * (ember.bright ? .82 : .38) * pref.intensity;
      if (sprite) context.drawImage(sprite.canvas, x - sprite.width / 2, y - sprite.height / 2, sprite.width, sprite.height);
    }
    context.globalAlpha = 1; context.globalCompositeOperation = 'source-over';
  }
  context.globalAlpha = 1;
  context.globalCompositeOperation = 'source-over';
}

function variedRainColor(color, amount, variance) {
  if (!(variance > 0) || !/^#[\da-f]{6}$/i.test(color)) return color;
  const factor = clamp(1 + ((amount * 2 - 1) * variance), .45, 1.55);
  const channels = [1, 3, 5].map(offset => clamp(Math.round(parseInt(color.slice(offset, offset + 2), 16) * factor), 0, 255));
  return `rgb(${channels[0]} ${channels[1]} ${channels[2]})`;
}

function drawFrame(context, state, now, reducedMotion) {
  const { width, height, preferences: pref } = state;
  if (state.sourceScene) {
    drawSourceScene(context, state.sourceScene, now, pref, state.palette, reducedMotion, state.documentObject, state.controls, state.obstacleCache, state.driftControls, state.emojiSprites);
    return;
  }
  context.clearRect(0, 0, width, height);
  const scale = pref.size;
  if (pref.pattern === 'dots') {
    // The upstream selector is a static radial-gradient tile, not an animation.
    const spacing = 20 * scale;
    context.globalAlpha = pref.intensity * .05;
    context.fillStyle = state.palette[0];
    for (let y = spacing / 2; y < height; y += spacing)
      for (let x = spacing / 2; x < width; x += spacing) {
        context.beginPath(); context.arc(x, y, Math.max(.7, scale), 0, Math.PI * 2); context.fill();
      }
  } else if (pref.pattern === 'clanker-blueprint') {
    // Adaptation of static/login.html's original 240% layered gradient and
    // clanker-login-status-sweep (22s, ease-in-out, alternate).
    const phase = reducedMotion ? .5 : (1 - Math.cos(2 * Math.PI * (now / 22000))) / 2;
    const sweepX = width * (-1.35 + 2.7 * phase);
    const gradient = context.createLinearGradient(sweepX, 0, sweepX + width * 2.4, 0);
    gradient.addColorStop(0, 'transparent'); gradient.addColorStop(.34, 'transparent');
    gradient.addColorStop(.39, 'rgba(236,99,92,.28)'); gradient.addColorStop(.46, 'rgba(244,184,39,.30)');
    gradient.addColorStop(.53, 'rgba(236,99,92,.25)'); gradient.addColorStop(.58, 'rgba(217,75,156,.22)');
    gradient.addColorStop(.64, 'transparent'); gradient.addColorStop(1, 'transparent');
    context.globalAlpha = pref.intensity; context.fillStyle = gradient; context.fillRect(0, 0, width, height);
    for (const point of [{ x: width * .13, y: height * .24, color: '#EC635C', alpha: .48 },
      { x: width * .82, y: height * .72, color: '#55BDEA', alpha: .42 }]) {
      context.fillStyle = point.color; context.globalAlpha = pref.intensity * point.alpha;
      context.beginPath(); context.arc(point.x, point.y, 2 * scale, 0, Math.PI * 2); context.fill();
    }
  }
  context.globalAlpha = 1;
}

export function createDashboardEffect({ host, preferences, windowObject = globalThis.window, documentObject = globalThis.document, matchMedia = query => windowObject.matchMedia(query) } = {}) {
  if (!host || !windowObject || !documentObject) throw new TypeError('An effect host and browser document are required.');
  let canvas = null;
  let context = null;
  let emojiSprites = null;
  let emojiPackAvailable = false;
  let emojiPackProbe = null;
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
  const removeCanvas = () => {
    emojiLoadRepaintGate?.cancel();
    pixelCeiling = MAX_PIXELS;
    backpressureActive = false;
    lateProbeCount = 0;
    probeCost = 0;
    if (emojiInvalidator) LOCAL_EMOJI_INVALIDATORS.delete(emojiInvalidator);
    emojiInvalidator = null;
    obstacleCache?.dispose(); obstacleCache = null;
    emojiSprites?.clear(); emojiSprites = null;
    canvas?.remove(); canvas = null; context = null; state = null;
  };
  let current = normalizePreferences(preferences);
  let visible = true;
  let disposed = false;
  let raf = 0;
  let probeRaf = 0;
  let frameTimer = 0;
  let lastFrame = 0;
  let probeCost = 0;
  let lateProbeCount = 0;
  let backpressureActive = false;
  let pixelCeiling = MAX_PIXELS;
  let animationTime = 0;
  let width = 1;
  let height = 1;
  let state;
  let mediaQuery;
  let resizeObserver;
  let obstacleCache;
  let emojiInvalidator;
  let emojiLoadRepaintGate;

  function resize() {
    emojiLoadRepaintGate?.cancel();
    if (!current.enabled || current.pattern === 'none' || !visible || documentObject.hidden)
      return;
    if (!ensureCanvas()) return;
    const bounds = host.getBoundingClientRect();
    width = Math.max(1, Math.floor(bounds.width));
    height = Math.max(1, Math.floor(bounds.height));
    const requestedDpr = Math.min(MAX_DPR, Math.max(1, windowObject.devicePixelRatio || 1));
    const area = width * height;
    const kene = current.pattern === 'clanker-kene-weave';
    const auxiliaryReserve = current.pattern === 'clanker-gem-drift' ? MAX_GEM_GLOW_SPRITE_PIXELS
      : current.pattern === 'embers' ? MAX_EMBER_SPRITE_PIXELS : 0;
    const mainPixelBudget = backpressureActive ? pixelCeiling : Math.max(1, pixelCeiling - auxiliaryReserve);
    const dpr = Math.min(requestedDpr, Math.sqrt((kene ? pixelCeiling * .7 : mainPixelBudget) / area));
    const staticScale = kene ? Math.min(requestedDpr, Math.sqrt(pixelCeiling * .3 / area)) : 0;
    const palette = effectPalette(host, documentObject, current.color);
    const patternControls = getBackgroundControls(current.pattern, current.controls);
    const driftControls = current.pattern === 'clanker-gem-drift' || current.pattern === 'clanker-emoji-drift'
      ? driftRendererControls(patternControls) : null;
    const needsEmojiImages = current.pattern === 'clanker-emoji-drift' || current.pattern === 'clanker-emoji-rain'
      || (current.pattern === 'clanker-matrix-rain' && patternControls.splashEmojiMix === true);
    if (needsEmojiImages && !emojiPackProbe && typeof windowObject.Image === 'function') {
      emojiPackProbe = new windowObject.Image();
      emojiPackProbe.onload = () => {
        emojiPackAvailable = true;
        if (!disposed) resize();
      };
      emojiPackProbe.src = new URL('./emoji-assets/pack/0.webp', import.meta.url).href;
    }
    const renderKey = JSON.stringify([current.pattern, width, height, dpr, staticScale, current.size, palette, patternControls, needsEmojiImages && emojiPackAvailable]);
    if (state?.renderKey === renderKey) {
      state.preferences = current;
      state.palette = palette;
      state.controls = patternControls;
      state.driftControls = driftControls;
      drawFrame(context, state, animationTime, !shouldRun());
      return;
    }
    canvas.width = Math.max(1, Math.floor(width * dpr));
    canvas.height = Math.max(1, Math.floor(height * dpr));
    context.setTransform(dpr, 0, 0, dpr, 0, 0);
    const emojiDrift = current.pattern === 'clanker-emoji-drift';
    const emojiDriftKey = emojiDrift ? JSON.stringify([current.size, palette, emojiPackAvailable, driftControls.useOneEmojiPool, driftControls.emojiKitchenLikelihood]) : null;
    const reuseDrift = emojiDrift && state?.emojiDriftKey === emojiDriftKey;
    const emojiAssets = reuseDrift ? state.sourceScene.emojiAssets
      : needsEmojiImages && emojiPackAvailable ? localEmojiAssetList(width * 31 + height * 17) : [];
    const needsSprites = emojiDrift || emojiAssets.length > 0;
    if (emojiSprites && (!needsSprites || state?.preferences.pattern !== current.pattern || (emojiDrift && !reuseDrift))) {
      emojiSprites.clear();
      emojiSprites = null;
    }
    if (needsSprites && !emojiSprites)
      emojiSprites = createEmojiSpriteCache(documentObject, emojiDrift ? EMOJI_DRIFT_IMAGE_LOADS : MAX_EMOJI_IMAGE_LOADS);

    const sourceScene = reuseDrift ? state.sourceScene
      : makeSourceScene(current.pattern, width, height, documentObject, palette, current.size, staticScale, dpr, patternControls, emojiAssets);
    if (reuseDrift) {
      sourceScene.width = width;
      sourceScene.height = height;
      sourceScene.baseCount = Math.min(sourceScene.shards.length, emojiDriftBaseCount(width, height));
    }
    if (current.pattern === 'clanker-matrix-rain' || current.pattern === 'clanker-emoji-rain') {
      if (!obstacleCache) obstacleCache = createOwnedWidgetObstacleCache(documentObject, host);
      else obstacleCache.refresh();
    } else if (obstacleCache) { obstacleCache.dispose(); obstacleCache = null; }
    if (emojiInvalidator) LOCAL_EMOJI_INVALIDATORS.delete(emojiInvalidator);
    state = { width, height, preferences: current, palette, documentObject, sourceScene, renderKey, emojiSprites, emojiDriftKey,
      controls: patternControls, driftControls, obstacleCache };
    emojiInvalidator = emojiAssets.length ? () => {
      if (shouldRun()) return;
      emojiLoadRepaintGate?.invalidate();
    } : null;
    if (emojiInvalidator) LOCAL_EMOJI_INVALIDATORS.add(emojiInvalidator);
    if (current.enabled && current.pattern !== 'none') drawFrame(context, state, reuseDrift ? animationTime : 0, true);
    else context.clearRect(0, 0, width, height);
  }

  function shouldRun() {
    if (disposed || !visible || !current.enabled || current.pattern === 'none' || current.pattern === 'dots'
        || documentObject.hidden || mediaQuery?.matches) return false;
    if ((current.pattern === 'clanker-gem-drift' || current.pattern === 'clanker-emoji-drift') && state?.driftControls) {
      const controls = state.driftControls;
      return controls.driftSpeed > 0 || (controls.rotationLikelihood > 0 && controls.rotationSpeed > 0);
    }
    return true;
  }

  function frameInterval() {
    if ((current.pattern === 'clanker-gem-drift' || current.pattern === 'clanker-emoji-drift') && state?.driftControls) {
      const controls = state.driftControls;
      const motion = Math.min(1, Math.max(controls.driftSpeed,
        controls.rotationLikelihood > 0 ? controls.rotationSpeed : 0));
      return 1000 / (8 + 16 * Math.sqrt(motion));
    }
    return FRAME_INTERVAL;
  }

  function canPaintEmojiAssets() {
    return !disposed && visible && current.enabled && current.pattern !== 'none'
      && !documentObject.hidden && !!state?.sourceScene && !!context;
  }

  emojiLoadRepaintGate = createEmojiLoadRepaintGate({
    requestFrame: callback => windowObject.requestAnimationFrame(callback),
    cancelFrame: frameId => windowObject.cancelAnimationFrame(frameId),
    canPaint: canPaintEmojiAssets,
    isContinuous: shouldRun,
    paint: () => drawFrame(context, state, animationTime, true),
  });

  function stop() {
    if (raf) windowObject.cancelAnimationFrame(raf);
    raf = 0;
    if (probeRaf) windowObject.cancelAnimationFrame(probeRaf);
    probeRaf = 0;
    if (frameTimer) windowObject.clearTimeout(frameTimer);
    frameTimer = 0;
    emojiLoadRepaintGate?.cancel();
  }

  function scheduleFrame() {
    if (raf || frameTimer || !shouldRun()) return;
    const drift = current.pattern === 'clanker-gem-drift' || current.pattern === 'clanker-emoji-drift';
    const interval = backpressureActive
      ? Math.max(frameInterval(), drift
        ? Math.min(DRIFT_BACKPRESSURE_MAX_INTERVAL, Math.min(MAX_BACKPRESSURE_INTERVAL, probeCost * 3))
        : Math.max(BACKPRESSURE_MIN_INTERVAL, Math.min(MAX_BACKPRESSURE_INTERVAL, probeCost * 3)))
      : frameInterval();
    frameTimer = windowObject.setTimeout(() => {
      frameTimer = 0;
      if (shouldRun()) raf = windowObject.requestAnimationFrame(frame);
    }, interval);
  }

  function probePaint(startedAt) {
    if (probeRaf || !windowObject.performance?.now) return;
    probeRaf = windowObject.requestAnimationFrame(() => {
      probeRaf = 0;
      if (!shouldRun()) return;
      if (emojiSprites?.isWarming) {
        lateProbeCount = 0;
        return;
      }
      const elapsed = Math.max(0, windowObject.performance.now() - startedAt);
      probeCost = probeCost ? probeCost * .7 + elapsed * .3 : elapsed;
      if (elapsed > LATE_PAINT_THRESHOLD_MS) lateProbeCount += 1;
      else lateProbeCount = 0;
      if (!backpressureActive && lateProbeCount >= 2) {
        backpressureActive = true;
        pixelCeiling = BACKPRESSURE_PIXELS;
        resize();
      }
    });
  }

  function frame(timestamp) {
    raf = 0;
    if (!shouldRun()) return;
    const elapsed = lastFrame ? Math.min(MAX_FRAME_DELTA, Math.max(0, timestamp - lastFrame)) : FRAME_INTERVAL;
    lastFrame = timestamp;
    animationTime += elapsed;
    const submittedAt = windowObject.performance?.now?.() ?? 0;
    if (state?.sourceScene) {
      // Keep drift paints cheap enough to hold the smooth cadence: under
      // backpressure draw fewer shards (floor 35%) instead of painting rarely.
      state.sourceScene.pressureScale = backpressureActive
        ? Math.max(.35, Math.min(1, 16 / Math.max(8, probeCost)))
        : 1;
    }
    drawFrame(context, state, animationTime, false);
    probePaint(submittedAt);
    // Keep configured speed under the longer adaptive cadence while bounding pause recovery.
    state.lastDelta = elapsed;
    scheduleFrame();
  }

  function reconcile(resetTime = false) {
    stop();
    lastFrame = 0;
    if (resetTime) animationTime = 0;
    if (!current.enabled || current.pattern === 'none') {
      removeCanvas();
      return;
    }
    if (!visible || documentObject.hidden) return;
    resize();
    if (context) {
      if (shouldRun()) raf = windowObject.requestAnimationFrame(frame);
      else drawFrame(context, state, animationTime, true);
    }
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
    updatePreferences(next) {
      const normalized = normalizePreferences(next);
      const palette = effectPalette(host, documentObject, normalized.color);
      if (JSON.stringify(normalized) === JSON.stringify(current)
          && (!state || JSON.stringify(palette) === JSON.stringify(state.palette))) return;
      current = normalized;
      reconcile();
    },
    setVisible(value) { visible = value === true; reconcile(); },
    dispose() {
      if (disposed) return;
      disposed = true; stop(); resizeObserver?.disconnect();
      if (emojiPackProbe) emojiPackProbe.onload = null;
      mediaQuery?.removeEventListener?.('change', reducedMotionChanged);
      documentObject.removeEventListener('visibilitychange', visibilityChanged);
      windowObject.removeEventListener('resize', resize);
      removeCanvas();
    },
  };
}
