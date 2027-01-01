/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

import assert from 'node:assert/strict';
import { createEmojiDeck } from '../../Base/res/ladybird/about-pages/newtab/effects.js';

function seededRandom(seed) {
    return () => ((seed = (Math.imul(seed, 1664525) + 1013904223) >>> 0) / 0x100000000);
}

for (const length of [1, 2, 3, 96, 511, 512, 513, 1024, 19683, 200000]) {
    const deck = createEmojiDeck({ packed: true, length }, seededRandom(42));
    const seen = new Uint8Array(length);
    let previous;
    for (let draw = 0; draw < length; ++draw) {
        previous = deck.next().file;
        const index = Number(/^pack\/(\d+)\.webp$/.exec(previous)[1]);
        assert.equal(seen[index], 0, previous);
        seen[index] = 1;
    }
    assert.equal(seen[length - 1], 1);
    if (length > 1) assert.notEqual(deck.next().file, previous);
}

assert.equal(createEmojiDeck([]).next(), null);
assert.equal(createEmojiDeck(['standard.webp']).next().file, 'standard.webp');
const first = seed => createEmojiDeck({ packed: true, length: 200000 }, seededRandom(seed)).next().file;
assert.notEqual(first(42), first(43));
