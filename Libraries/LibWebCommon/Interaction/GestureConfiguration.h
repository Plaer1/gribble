/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <LibWebCommon/Export.h>

namespace Web::Interaction {

enum class GestureMotionDirection : u8 {
    Right,
    Down,
    Left,
    Up,
    BelowThreshold,
};

WEBCOMMON_API GestureMotionDirection gesture_motion_direction(double start_x, double start_y, double end_x, double end_y, double threshold, GestureMotionDirection previous);

enum class GestureTrigger : u8 {
    Stroke,
    Rocker,
    Wheel,
};

struct WEBCOMMON_API GestureBinding {
    GestureTrigger trigger { GestureTrigger::Stroke };
    String sequence {};
    bool over_link { false };
    String command {};
};

struct WEBCOMMON_API GestureConfiguration {
    bool enabled { true };
    bool right_button_enabled { true };
    bool alt_left_enabled { false };
    bool rocker_enabled { true };
    double threshold { 20.0 };
    u64 timeout_ms { 10000 };
    Vector<GestureBinding> bindings;
};

inline constexpr size_t MAX_GESTURE_STROKE_SEQUENCE_LENGTH = 16;

WEBCOMMON_API GestureConfiguration default_gesture_configuration();
WEBCOMMON_API ErrorOr<void> validate_gesture_configuration(GestureConfiguration const&);
WEBCOMMON_API ErrorOr<GestureConfiguration> decode_gesture_configuration(StringView);
WEBCOMMON_API ErrorOr<String> encode_gesture_configuration(GestureConfiguration const&);

}
