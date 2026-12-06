/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/StringView.h>

namespace Web::ContentBlocking {

// A function expression for an isolated world, called with the JSON text of an array of procedural filters. It
// evaluates them against the document now and after DOM mutations, with coalesced, time-budgeted passes.
extern StringView const procedural_filter_evaluator_source;

// A function expression for an isolated world, called with a one-shot native `commit(selector)` (returns whether the
// browser accepted the rule) and a mode ("pick" or "zap"). It shows the element picker or zapper overlay.
extern StringView const element_picker_source;

}
