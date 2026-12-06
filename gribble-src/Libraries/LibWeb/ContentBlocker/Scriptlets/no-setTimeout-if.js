// Copyright (c) 2026-present, the Ladybird developers.
// SPDX-License-Identifier: BSD-2-Clause
//
// no-setTimeout-if(needle, delay): defuses setTimeout() calls whose callback text matches the needle and whose
// delay matches ("" for any, "n" exact, "!n" anything else).
function ladybirdNoSetTimeoutIf(needle, delay) {
    ladybirdDefuseTimer("setTimeout", needle, delay);
}
