/*
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include "../../Services/Compositor/XeFrameGeneration.h"
#include <cassert>
#include <limits>

int main()
{
    Compositor::TemporalUpscalingFrame const previous { 1, 2, 3, 1280, 720, 1920, 1080, .25f, -.25f, 1, 1, 1, .1f, 1000, 16, 1 };
    std::array<float, 16> const identity { 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1, 0, 0, 0, 0, 1 };
    Compositor::XeFrameInputs input { previous, identity, identity };
    assert(!input.matches(previous));
    ++input.frame.frame_number;
    auto native = input;
    native.frame.render_width = previous.output_width;
    native.frame.render_height = previous.output_height;
    assert(!native.frame.is_valid() && native.frame.is_valid(true));
    assert(input.matches(previous) && input.frame.continues(previous));
    ++input.frame.frame_number;
    assert(input.matches(previous) && !input.frame.continues(previous));
    auto other = previous;
    ++other.document_id;
    assert(!input.matches(other));
    other = previous;
    ++other.surface_generation;
    assert(!input.matches(other));
    other = previous;
    ++other.output_width;
    assert(!input.matches(other));
    input.frame.reversed_depth = true;
    assert(!input.matches(previous));
    input.frame.reversed_depth = false;
    input.view[6] = std::numeric_limits<float>::infinity();
    assert(!input.matches(previous));
    input.view = identity;
    input.projection = {};
    assert(!input.matches(previous));
}
