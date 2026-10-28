/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <UI/Qt/GestureRecognizer.h>

#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonParser.h>
#include <AK/JsonValue.h>
#include <AK/Math.h>
#include <AK/StdLibExtras.h>
#include <AK/StringBuilder.h>

#include <cmath>

namespace Ladybird {

static constexpr size_t MAX_CONFIG_BYTES = 64 * 1024;
static constexpr size_t MAX_BINDINGS = 256;
static constexpr size_t MAX_COMMAND_LENGTH = 128;
static constexpr size_t MAX_SEQUENCE_LENGTH = 16;
static constexpr u64 MAX_TIMEOUT_MS = 10'000;
static constexpr double MIN_THRESHOLD = 1.0;
static constexpr double MAX_THRESHOLD = 256.0;

static Error invalid_configuration()
{
    return Error::from_string_literal("Invalid gesture configuration");
}

static StringView trigger_name(GestureRecognizer::Trigger trigger)
{
    switch (trigger) {
    case GestureRecognizer::Trigger::Stroke:
        return "stroke"sv;
    case GestureRecognizer::Trigger::Rocker:
        return "rocker"sv;
    case GestureRecognizer::Trigger::Wheel:
        return "wheel"sv;
    }
    VERIFY_NOT_REACHED();
}

static Optional<GestureRecognizer::Trigger> parse_trigger(StringView name)
{
    if (name == "stroke"sv)
        return GestureRecognizer::Trigger::Stroke;
    if (name == "rocker"sv)
        return GestureRecognizer::Trigger::Rocker;
    if (name == "wheel"sv)
        return GestureRecognizer::Trigger::Wheel;
    return {};
}

GestureRecognizer::Configuration GestureRecognizer::default_configuration()
{
    Configuration config;
    auto add = [&](Trigger trigger, StringView sequence, StringView command, bool over_link = false) {
        config.bindings.append({ trigger, MUST(String::from_utf8(sequence)), over_link, MUST(String::from_utf8(command)) });
    };
    add(Trigger::Stroke, "L"sv, "COMMAND_PAGE_BACK"sv);
    add(Trigger::Stroke, "R"sv, "COMMAND_PAGE_FORWARD"sv);
    add(Trigger::Stroke, "D"sv, "COMMAND_NEW_TAB"sv);
    add(Trigger::Stroke, "DU"sv, "COMMAND_NEW_BACKGROUND_TAB"sv);
    add(Trigger::Stroke, "D"sv, "COMMAND_NEW_TAB_LINK"sv, true);
    add(Trigger::Stroke, "DU"sv, "COMMAND_NEW_BACKGROUND_TAB_LINK"sv, true);
    add(Trigger::Stroke, "DR"sv, "COMMAND_CLOSE_TAB"sv);
    add(Trigger::Stroke, "UD"sv, "COMMAND_PAGE_REFRESH"sv);
    add(Trigger::Stroke, "U"sv, "COMMAND_STOP_PAGE"sv);
    add(Trigger::Stroke, "UR"sv, "COMMAND_TAB_REOPEN_RECENTLY_CLOSED"sv);
    add(Trigger::Stroke, "LD"sv, "COMMAND_PAGE_REWIND"sv);
    add(Trigger::Stroke, "RU"sv, "COMMAND_PAGE_FAST_FORWARD"sv);
    add(Trigger::Rocker, "RL"sv, "COMMAND_PAGE_BACK"sv);
    add(Trigger::Rocker, "LR"sv, "COMMAND_PAGE_FORWARD"sv);
    return config;
}

ErrorOr<void> GestureRecognizer::validate_configuration(Configuration const& config)
{
    if (!std::isfinite(config.threshold) || config.threshold < MIN_THRESHOLD || config.threshold > MAX_THRESHOLD || config.timeout_ms == 0 || config.timeout_ms > MAX_TIMEOUT_MS || config.bindings.size() > MAX_BINDINGS)
        return invalid_configuration();

    for (size_t i = 0; i < config.bindings.size(); ++i) {
        auto const& binding = config.bindings[i];
        if (binding.command.is_empty() || binding.command.byte_count() > MAX_COMMAND_LENGTH || binding.sequence.is_empty() || binding.sequence.byte_count() > MAX_SEQUENCE_LENGTH)
            return invalid_configuration();
        for (auto character : binding.command.bytes()) {
            if (!((character >= 'A' && character <= 'Z') || (character >= '0' && character <= '9') || character == '_'))
                return invalid_configuration();
        }
        switch (binding.trigger) {
        case Trigger::Stroke:
            for (auto character : binding.sequence.bytes()) {
                if (character != 'R' && character != 'D' && character != 'L' && character != 'U')
                    return invalid_configuration();
            }
            break;
        case Trigger::Rocker:
            if (binding.sequence != "RL"sv && binding.sequence != "LR"sv)
                return invalid_configuration();
            if (binding.over_link)
                return invalid_configuration();
            break;
        case Trigger::Wheel:
            if (!binding.sequence.is_one_of("wheel_up"sv, "wheel_down"sv, "wheel_left"sv, "wheel_right"sv))
                return invalid_configuration();
            break;
        default:
            return invalid_configuration();
        }
        for (size_t other_index = 0; other_index < i; ++other_index) {
            auto const& other = config.bindings[other_index];
            if (binding.trigger == other.trigger && binding.sequence == other.sequence && binding.over_link == other.over_link)
                return invalid_configuration();
        }
    }
    return {};
}

ErrorOr<String> GestureRecognizer::encode_configuration(Configuration const& config)
{
    TRY(validate_configuration(config));
    JsonObject root;
    root.set("version"sv, 1);
    root.set("enabled"sv, config.enabled);
    root.set("rightButtonEnabled"sv, config.right_button_enabled);
    root.set("altLeftEnabled"sv, config.alt_left_enabled);
    root.set("rockerEnabled"sv, config.rocker_enabled);
    root.set("threshold"sv, config.threshold);
    root.set("timeoutMs"sv, static_cast<i64>(config.timeout_ms));
    JsonArray bindings;
    bindings.ensure_capacity(config.bindings.size());
    for (auto const& binding : config.bindings) {
        JsonObject object;
        object.set("trigger"sv, trigger_name(binding.trigger));
        object.set("sequence"sv, binding.sequence);
        object.set("overLink"sv, binding.over_link);
        object.set("command"sv, binding.command);
        TRY(bindings.append(AK::move(object)));
    }
    root.set("bindings"sv, AK::move(bindings));
    auto serialized = root.serialized();
    if (serialized.byte_count() > MAX_CONFIG_BYTES)
        return invalid_configuration();
    return serialized;
}

ErrorOr<GestureRecognizer::Configuration> GestureRecognizer::decode_configuration(StringView serialized)
{
    if (serialized.is_empty() || serialized.length() > MAX_CONFIG_BYTES)
        return invalid_configuration();
    auto parsed = TRY(JsonValue::from_string(serialized));
    if (!parsed.is_object())
        return invalid_configuration();
    auto const& root = parsed.as_object();
    auto version = root.get_integer<i64>("version"sv);
    auto enabled = root.get_bool("enabled"sv);
    auto right_enabled = root.get_bool("rightButtonEnabled"sv);
    auto alt_enabled = root.get_bool("altLeftEnabled"sv);
    auto rocker_enabled = root.get_bool("rockerEnabled"sv);
    auto threshold = root.get_double_with_precision_loss("threshold"sv);
    auto timeout = root.get_integer<i64>("timeoutMs"sv);
    auto bindings = root.get_array("bindings"sv);
    if (!version.has_value() || version.value() != 1 || !enabled.has_value() || !right_enabled.has_value() || !alt_enabled.has_value() || !rocker_enabled.has_value() || !threshold.has_value() || !timeout.has_value() || !bindings.has_value() || timeout.value() <= 0)
        return invalid_configuration();

    Configuration config;
    config.enabled = enabled.value();
    config.right_button_enabled = right_enabled.value();
    config.alt_left_enabled = alt_enabled.value();
    config.rocker_enabled = rocker_enabled.value();
    config.threshold = threshold.value();
    config.timeout_ms = static_cast<u64>(timeout.value());
    if (bindings->size() > MAX_BINDINGS)
        return invalid_configuration();
    config.bindings.ensure_capacity(bindings->size());
    for (auto const& value : bindings->values()) {
        if (!value.is_object())
            return invalid_configuration();
        auto const& object = value.as_object();
        auto trigger_text = object.get_string("trigger"sv);
        auto sequence = object.get_string("sequence"sv);
        auto over_link = object.get_bool("overLink"sv);
        auto command = object.get_string("command"sv);
        if (!trigger_text.has_value() || !sequence.has_value() || !over_link.has_value() || !command.has_value())
            return invalid_configuration();
        auto trigger = parse_trigger(trigger_text->bytes_as_string_view());
        if (!trigger.has_value())
            return invalid_configuration();
        config.bindings.append({ trigger.value(), sequence.release_value(), over_link.value(), command.release_value() });
    }
    TRY(validate_configuration(config));
    return config;
}

GestureRecognizer::GestureRecognizer(Configuration config)
    : m_configuration(AK::move(config))
{
    VERIFY(!validate_configuration(m_configuration).is_error());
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
        if (m_directions.size() == MAX_SEQUENCE_LENGTH) {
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
