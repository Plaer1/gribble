/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <UI/Qt/GestureRecognizer.h>

#include <AK/Math.h>
#include <AK/StdLibExtras.h>
#include <AK/StringBuilder.h>
#include <LibWebCommon/Interaction/GestureConfiguration.h>

#include <cmath>

namespace Ladybird {

GestureRecognizer::Configuration GestureRecognizer::default_configuration()
{
    return Web::Interaction::default_gesture_configuration();
}

ErrorOr<String> GestureRecognizer::encode_configuration(Configuration const& configuration)
{
    return Web::Interaction::encode_gesture_configuration(configuration);
}

ErrorOr<GestureRecognizer::Configuration> GestureRecognizer::decode_configuration(StringView serialized)
{
    return Web::Interaction::decode_gesture_configuration(serialized);
}

GestureRecognizer::GestureRecognizer(Configuration config)
    : m_configuration(AK::move(config))
{
    VERIFY(!Web::Interaction::validate_gesture_configuration(m_configuration).is_error());
}

bool GestureRecognizer::advance_clock(u64 timestamp, Result& result)
{
    if (m_last_timestamp_ms.has_value() && timestamp < m_last_timestamp_ms.value()) {
        result.consumed = gesture_is_active();
        reset_gesture();
        m_left_candidate = false;
        m_right_candidate = false;
        m_suppress_left_release = false;
        m_suppress_right_release = false;
        m_last_timestamp_ms = timestamp;
        return false;
    }
    m_last_timestamp_ms = timestamp;
    if (m_gesture_started_ms.has_value() && timestamp - m_gesture_started_ms.value() > m_configuration.timeout_ms) {
        result.recorded_sequence = recorded_sequence();
        result.consumed = gesture_is_active();
        reset_gesture();
        m_left_candidate = false;
        m_right_candidate = false;
        m_suppress_left_release = false;
        m_suppress_right_release = false;
        return false;
    }
    return true;
}

bool GestureRecognizer::point_is_finite(QPointF point) const
{
    return std::isfinite(point.x()) && std::isfinite(point.y());
}

GestureRecognizer::Direction GestureRecognizer::classify_direction(long double dx, long double dy) const
{
    auto angle = std::atan2(dy, dx) * 180.0L / 3.14159265358979323846L;
    if (angle < 0)
        angle += 360.0L;
    auto nearest = static_cast<int>(std::floor((angle + 45.0L) / 90.0L)) % 4;
    auto direction = static_cast<Direction>(nearest);
    if (m_last_direction.has_value()) {
        auto current = static_cast<int>(m_last_direction.value());
        auto angular_distance = std::abs(angle - current * 90.0L);
        angular_distance = min(angular_distance, 360.0L - angular_distance);
        if (angular_distance <= 55.0L)
            direction = m_last_direction.value();
    }
    return direction;
}

void GestureRecognizer::add_motion(QPointF point)
{
    if (!m_segment_anchor.has_value()) {
        m_segment_anchor = point;
        return;
    }
    auto dx = static_cast<long double>(point.x()) - static_cast<long double>(m_segment_anchor->x());
    auto dy = static_cast<long double>(point.y()) - static_cast<long double>(m_segment_anchor->y());
    auto distance = std::hypot(dx, dy);
    if (distance < static_cast<long double>(m_configuration.threshold))
        return;
    m_traveled = true;
    auto direction = classify_direction(dx, dy);
    if (!m_last_direction.has_value() || m_last_direction.value() != direction) {
        if (m_directions.size() == Web::Interaction::MAX_GESTURE_STROKE_SEQUENCE_LENGTH) {
            m_invalid_sequence = true;
        } else if (!m_invalid_sequence) {
            m_directions.append(direction);
        }
        m_last_direction = direction;
    }
    m_segment_anchor = point;
}

String GestureRecognizer::recorded_sequence() const
{
    if (m_directions.is_empty())
        return {};
    StringBuilder builder;
    for (auto direction : m_directions) {
        switch (direction) {
        case Direction::Right:
            builder.append('R');
            break;
        case Direction::Down:
            builder.append('D');
            break;
        case Direction::Left:
            builder.append('L');
            break;
        case Direction::Up:
            builder.append('U');
            break;
        }
    }
    return MUST(builder.to_string());
}

Optional<String> GestureRecognizer::find_command(Trigger trigger, StringView sequence, bool over_link) const
{
    if (over_link) {
        for (auto const& binding : m_configuration.bindings) {
            if (binding.trigger == trigger && binding.sequence == sequence && binding.over_link)
                return binding.command;
        }
    }
    for (auto const& binding : m_configuration.bindings) {
        if (binding.trigger == trigger && binding.sequence == sequence && !binding.over_link)
            return binding.command;
    }
    return {};
}

void GestureRecognizer::reset_gesture()
{
    m_gesture_started_ms.clear();
    m_segment_anchor.clear();
    m_last_direction.clear();
    m_directions.clear();
    m_stroke_enabled_for_press = false;
    m_over_link = false;
    m_traveled = false;
    m_invalid_sequence = false;
}

bool GestureRecognizer::gesture_is_active() const
{
    return m_stroke_enabled_for_press || m_traveled || m_left_candidate || m_right_candidate || m_suppress_left_release || m_suppress_right_release;
}

GestureRecognizer::Result GestureRecognizer::press(Button button, QPointF point, u64 timestamp, bool alt_pressed, bool over_link)
{
    Result result;
    if (!advance_clock(timestamp, result))
        return result;
    if (!point_is_finite(point)) {
        result = cancel(CancelReason::InvalidInput, timestamp);
        return result;
    }
    if (button != Button::Left && button != Button::Right && button != Button::Middle && button != Button::Other)
        return cancel(CancelReason::InvalidInput, timestamp);
    if (button == Button::Other || button == Button::Middle)
        return result;

    bool right = button == Button::Right;
    if (right && m_left_candidate && m_configuration.enabled && m_configuration.rocker_enabled) {
        result.command = find_command(Trigger::Rocker, "LR"sv, false);
        result.recorded_sequence = "LR"_string;
        result.consumed = true;
        m_suppress_left_release = true;
        m_suppress_right_release = true;
        m_left_candidate = false;
        m_right_candidate = false;
        reset_gesture();
        return result;
    }
    if (!right && m_right_candidate && m_configuration.enabled && m_configuration.rocker_enabled) {
        result.command = find_command(Trigger::Rocker, "RL"sv, false);
        result.recorded_sequence = "RL"_string;
        result.consumed = true;
        m_suppress_left_release = true;
        m_suppress_right_release = true;
        m_left_candidate = false;
        m_right_candidate = false;
        reset_gesture();
        return result;
    }

    if (right) {
        m_right_candidate = true;
        m_stroke_enabled_for_press = m_configuration.enabled && m_configuration.right_button_enabled;
        m_over_link = over_link;
    } else {
        m_left_candidate = true;
        m_stroke_enabled_for_press = m_configuration.enabled && m_configuration.alt_left_enabled && alt_pressed;
        m_over_link = over_link;
    }
    if (m_gesture_started_ms.has_value()) {
        // A second button that did not form a configured rocker chord cancels the current stroke.
        result.consumed = m_stroke_enabled_for_press || m_traveled;
        result.recorded_sequence = recorded_sequence();
        reset_gesture();
        m_left_candidate = false;
        m_right_candidate = false;
        return result;
    }
    m_gesture_started_ms = timestamp;
    m_segment_anchor = point;
    return result;
}

GestureRecognizer::Result GestureRecognizer::move(QPointF point, u64 timestamp)
{
    Result result;
    if (!advance_clock(timestamp, result))
        return result;
    if (!point_is_finite(point))
        return cancel(CancelReason::InvalidInput, timestamp);
    if (m_stroke_enabled_for_press)
        add_motion(point);
    return result;
}

GestureRecognizer::Result GestureRecognizer::release(Button button, QPointF point, u64 timestamp)
{
    Result result;
    if (!advance_clock(timestamp, result))
        return result;
    if (!point_is_finite(point))
        return cancel(CancelReason::InvalidInput, timestamp);
    if (button != Button::Left && button != Button::Right && button != Button::Middle && button != Button::Other)
        return cancel(CancelReason::InvalidInput, timestamp);
    if (button == Button::Right && m_suppress_right_release) {
        m_suppress_right_release = false;
        result.consumed = true;
        return result;
    }
    if (button == Button::Left && m_suppress_left_release) {
        m_suppress_left_release = false;
        result.consumed = true;
        return result;
    }

    if (button == Button::Right) {
        if (!m_right_candidate)
            return result;
        if (m_stroke_enabled_for_press)
            add_motion(point);
        result.recorded_sequence = recorded_sequence();
        if (m_traveled) {
            result.consumed = true;
            if (!m_invalid_sequence && !result.recorded_sequence.is_empty())
                result.command = find_command(Trigger::Stroke, result.recorded_sequence, m_over_link);
        } else {
            result.request_context_menu = true;
        }
        m_right_candidate = false;
        reset_gesture();
        return result;
    }
    if (button == Button::Left) {
        if (!m_left_candidate)
            return result;
        if (m_stroke_enabled_for_press)
            add_motion(point);
        result.recorded_sequence = recorded_sequence();
        if (m_traveled) {
            result.consumed = true;
            if (!m_invalid_sequence && !result.recorded_sequence.is_empty())
                result.command = find_command(Trigger::Stroke, result.recorded_sequence, m_over_link);
        }
        m_left_candidate = false;
        reset_gesture();
        return result;
    }
    return result;
}

GestureRecognizer::Result GestureRecognizer::wheel(WheelDirection direction, bool modifier, bool right_button_held, u64 timestamp, bool over_link)
{
    Result result;
    if (!advance_clock(timestamp, result))
        return result;
    if (!m_configuration.enabled || (!modifier && !right_button_held))
        return result;
    StringView sequence;
    switch (direction) {
    case WheelDirection::Up:
        sequence = "wheel_up"sv;
        break;
    case WheelDirection::Down:
        sequence = "wheel_down"sv;
        break;
    case WheelDirection::Left:
        sequence = "wheel_left"sv;
        break;
    case WheelDirection::Right:
        sequence = "wheel_right"sv;
        break;
    default:
        return cancel(CancelReason::InvalidInput, timestamp);
    }
    result.recorded_sequence = MUST(String::from_utf8(sequence));
    result.command = find_command(Trigger::Wheel, sequence, over_link);
    result.consumed = result.command.has_value();
    if (right_button_held && m_right_candidate) {
        m_traveled = true;
        m_invalid_sequence = true;
    }
    return result;
}

GestureRecognizer::Result GestureRecognizer::cancel(CancelReason reason, u64 timestamp)
{
    Result result;
    result.recorded_sequence = recorded_sequence();
    result.consumed = gesture_is_active();
    if (reason == CancelReason::Timeout)
        result.consumed = true;
    reset_gesture();
    m_left_candidate = false;
    m_right_candidate = false;
    m_suppress_left_release = false;
    m_suppress_right_release = false;
    if (!m_last_timestamp_ms.has_value() || timestamp >= m_last_timestamp_ms.value())
        m_last_timestamp_ms = timestamp;
    return result;
}

}
