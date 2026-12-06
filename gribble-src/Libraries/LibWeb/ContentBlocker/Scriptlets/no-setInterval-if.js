// Copyright (c) 2026-present, the Ladybird developers.
// SPDX-License-Identifier: BSD-2-Clause
//
// no-setInterval-if(needle, delay): the setInterval() counterpart of no-setTimeout-if.
function ladybirdNoSetIntervalIf(needle, delay) {
    ladybirdDefuseTimer("setInterval", needle, delay);
}
