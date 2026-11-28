/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <LibWebCommon/Interaction/GestureConfiguration.h>

#include <AK/JsonArray.h>
#include <AK/JsonObject.h>
#include <AK/JsonValue.h>
#include <AK/StdLibExtras.h>
#include <LibWebCommon/RustFFI.h>

#include <cmath>

namespace Web::Interaction {

GestureMotionDirection gesture_motion_direction(double start_x, double start_y, double end_x, double end_y, double threshold, GestureMotionDirection previous)
{
    return static_cast<GestureMotionDirection>(FFI::gesture_motion_direction(start_x, start_y, end_x, end_y, threshold, to_underlying(previous)));
}

static constexpr size_t MAX_CONFIG_BYTES = 64 * 1024;
static constexpr size_t MAX_BINDINGS = 256;
static constexpr size_t MAX_COMMAND_LENGTH = 128;
static constexpr u64 MAX_TIMEOUT_MS = 10'000;
static constexpr double MIN_THRESHOLD = 1.0;
static constexpr double MAX_THRESHOLD = 256.0;

static Error invalid_configuration()
{
    return Error::from_string_literal("Invalid gesture configuration");
}

static StringView trigger_name(GestureTrigger trigger)
{
    switch (trigger) {
    case GestureTrigger::Stroke:
        return "stroke"sv;
    case GestureTrigger::Rocker:
        return "rocker"sv;
    case GestureTrigger::Wheel:
        return "wheel"sv;
    }
    VERIFY_NOT_REACHED();
}

static Optional<GestureTrigger> parse_trigger(StringView name)
{
    if (name == "stroke"sv)
        return GestureTrigger::Stroke;
    if (name == "rocker"sv)
        return GestureTrigger::Rocker;
    if (name == "wheel"sv)
        return GestureTrigger::Wheel;
    return {};
}

GestureConfiguration default_gesture_configuration()
{
    GestureConfiguration config;
    auto add = [&](GestureTrigger trigger, StringView sequence, StringView command, bool over_link = false) {
        config.bindings.append({ trigger, MUST(String::from_utf8(sequence)), over_link, MUST(String::from_utf8(command)) });
    };
    add(GestureTrigger::Stroke, "L"sv, "COMMAND_PAGE_BACK"sv);
    add(GestureTrigger::Stroke, "R"sv, "COMMAND_PAGE_FORWARD"sv);
    add(GestureTrigger::Stroke, "D"sv, "COMMAND_NEW_TAB"sv);
    add(GestureTrigger::Stroke, "DU"sv, "COMMAND_NEW_BACKGROUND_TAB"sv);
    add(GestureTrigger::Stroke, "D"sv, "COMMAND_NEW_TAB_LINK"sv, true);
    add(GestureTrigger::Stroke, "DU"sv, "COMMAND_NEW_BACKGROUND_TAB_LINK"sv, true);
    add(GestureTrigger::Stroke, "DR"sv, "COMMAND_CLOSE_TAB"sv);
    add(GestureTrigger::Stroke, "UD"sv, "COMMAND_PAGE_REFRESH"sv);
    add(GestureTrigger::Stroke, "U"sv, "COMMAND_STOP_PAGE"sv);
    add(GestureTrigger::Stroke, "UR"sv, "COMMAND_TAB_REOPEN_RECENTLY_CLOSED"sv);
    add(GestureTrigger::Stroke, "LD"sv, "COMMAND_PAGE_REWIND"sv);
    add(GestureTrigger::Stroke, "RU"sv, "COMMAND_PAGE_FAST_FORWARD"sv);
    add(GestureTrigger::Rocker, "RL"sv, "COMMAND_PAGE_BACK"sv);
    add(GestureTrigger::Rocker, "LR"sv, "COMMAND_PAGE_FORWARD"sv);
    return config;
}

ErrorOr<void> validate_gesture_configuration(GestureConfiguration const& config)
{
    if (!std::isfinite(config.threshold) || config.threshold < MIN_THRESHOLD || config.threshold > MAX_THRESHOLD || config.timeout_ms == 0 || config.timeout_ms > MAX_TIMEOUT_MS || config.bindings.size() > MAX_BINDINGS)
        return invalid_configuration();

    for (size_t i = 0; i < config.bindings.size(); ++i) {
        auto const& binding = config.bindings[i];
        if (binding.command.is_empty() || binding.command.byte_count() > MAX_COMMAND_LENGTH || binding.sequence.is_empty() || binding.sequence.byte_count() > MAX_GESTURE_STROKE_SEQUENCE_LENGTH)
            return invalid_configuration();
        for (auto character : binding.command.bytes()) {
            if (!((character >= 'A' && character <= 'Z') || (character >= '0' && character <= '9') || character == '_'))
                return invalid_configuration();
        }
        switch (binding.trigger) {
        case GestureTrigger::Stroke:
            for (auto character : binding.sequence.bytes()) {
                if (character != 'R' && character != 'D' && character != 'L' && character != 'U')
                    return invalid_configuration();
            }
            break;
        case GestureTrigger::Rocker:
            if (binding.sequence != "RL"sv && binding.sequence != "LR"sv)
                return invalid_configuration();
            if (binding.over_link)
                return invalid_configuration();
            break;
        case GestureTrigger::Wheel:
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

ErrorOr<String> encode_gesture_configuration(GestureConfiguration const& config)
{
    TRY(validate_gesture_configuration(config));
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

ErrorOr<GestureConfiguration> decode_gesture_configuration(StringView serialized)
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

    GestureConfiguration config;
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
    TRY(validate_gesture_configuration(config));
    return config;
}

}
