// Usage: node check-pattern-defaults.mjs app-debug.apk /path/to/desktop/about-pages
import assert from 'node:assert/strict';
import {execFileSync} from 'node:child_process';
import {join, resolve} from 'node:path';
import {pathToFileURL} from 'node:url';
import * as android from '../../../Base/res/ladybird/about-pages/background-controls.js';

const [apk, root] = process.argv.slice(2);
const desktop = await import(pathToFileURL(join(resolve(root), 'background-controls.js')));
const catalog = JSON.parse(execFileSync('unzip', ['-p', apk, 'assets/patterns.json']));
const patterns = Object.keys(desktop.BACKGROUND_EFFECT_CONTROLS);
assert.deepEqual(catalog.filter(item => item.controls.length).map(item => item.key).sort(), patterns.sort());
let count = 0;
for (const {key, controls, defaults} of catalog) {
    const expected = desktop.BACKGROUND_EFFECT_CONTROLS[key] || [];
    const pairs = defs => defs.map(entry => [entry.key, entry.default]);
    assert.deepEqual(pairs(controls), pairs(expected), key);
    assert.deepEqual(defaults, desktop.getBackgroundControls(key, {}), key);
    const samples = [{}, {splashRainSpeed: 0.33, splashColorVariance: 0.32},
        {gemSizeVariation: 90}, {gemSizeFloor: 30}, {gemSizeFloor: 290, gemSizeCeiling: 130},
        {advancedSettings: false, snakeCount: 11, weaveIntensity: 0, pulseWeave: false}];
    for (const sample of samples) {
        const values = {[key]: sample};
        assert.deepEqual(android.getBackgroundControls(key, values), desktop.getBackgroundControls(key, values), key);
    }
    count += controls.length;
}
console.log('Verified', count, 'controls across', catalog.length, 'pattern choices');
