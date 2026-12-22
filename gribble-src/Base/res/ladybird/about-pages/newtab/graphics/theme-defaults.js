/* Theme appearance fallbacks. Per-effect controls live in background-controls.js.
 * Adapted from Open Clank static/js/themeDefaults.js, AGPL-3.0-only.
 */
const CLANKER_DARK = Object.freeze({
  pattern: 'clanker-signal-weave',
  effectColor: '#62C7E8',
  intensity: 0.2,
  size: 1.8,
});

const CLANKER_LIGHT = Object.freeze({
  pattern: 'clanker-kene-weave',
  effectColor: '#2469D8',
  intensity: 0.70,
  size: 1.8,
});

export function themeAppearanceDefaults(isLight) {
  return isLight ? CLANKER_LIGHT : CLANKER_DARK;
}
