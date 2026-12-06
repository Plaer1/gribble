/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Error.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <AK/Vector.h>
#include <LibWebCommon/Interaction/GestureConfiguration.h>

#include <QPointF>

namespace Ladybird {

class GestureRecognizer {
public:
    enum class Button : u8 {
        Left,
        Right,
        Middle,
        Other,
    };

    using Trigger = Web::Interaction::GestureTrigger;

    enum class WheelDirection : u8 {
        Up,
        Down,
        Left,
        Right,
    };

    enum class CancelReason : u8 {
        Explicit,
        FocusLoss,
        PointerLock,
        InvalidInput,
        Timeout,
    };

    using Binding = Web::Interaction::GestureBinding;
    using Configuration = Web::Interaction::GestureConfiguration;

    struct Result {
        Optional<String> command {};
        bool consumed { false };
        bool request_context_menu { false };
        String recorded_sequence {};
    };

    static Configuration default_configuration();
    static ErrorOr<Configuration> decode_configuration(StringView);
    static ErrorOr<String> encode_configuration(Configuration const&);

    explicit GestureRecognizer(Configuration = default_configuration());

    Result press(Button, QPointF logical_position, u64 monotonic_ms, bool alt_pressed, bool over_link = false);
    Result move(QPointF logical_position, u64 monotonic_ms);
    Result release(Button, QPointF logical_position, u64 monotonic_ms);
    Result wheel(WheelDirection, bool gesture_modifier_pressed, bool right_button_held, u64 monotonic_ms, bool over_link = false);
    Result cancel(CancelReason, u64 monotonic_ms);
    bool has_traveled() const { return m_traveled; }
    size_t direction_count() const { return m_directions.size(); }
    String current_sequence() const { return recorded_sequence(); }

    Configuration const& configuration() const { return m_configuration; }

private:
    using Direction = Web::Interaction::GestureMotionDirection;

    bool advance_clock(u64, Result&);
    bool point_is_finite(QPointF) const;
    void add_motion(QPointF);
    String recorded_sequence() const;
    Optional<String> find_command(Trigger, StringView, bool over_link) const;
    void reset_gesture();
    bool gesture_is_active() const;
    Configuration m_configuration;
    Optional<u64> m_last_timestamp_ms;
    Optional<u64> m_gesture_started_ms;
    Optional<QPointF> m_segment_anchor;
    Optional<Direction> m_last_direction;
    Vector<Direction, Web::Interaction::MAX_GESTURE_STROKE_SEQUENCE_LENGTH> m_directions;
    bool m_right_candidate { false };
    bool m_left_candidate { false };
    bool m_stroke_enabled_for_press { false };
    bool m_over_link { false };
    bool m_traveled { false };
    bool m_invalid_sequence { false };
    bool m_suppress_right_release { false };
    bool m_suppress_left_release { false };
};

}
