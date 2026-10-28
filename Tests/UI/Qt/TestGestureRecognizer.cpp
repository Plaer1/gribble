/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/StdLibExtras.h>
#include <LibTest/TestCase.h>
#include <UI/Qt/GestureRecognizer.h>

#include <limits>

using Recognizer = Ladybird::GestureRecognizer;

static Recognizer::Result perform_stroke(Recognizer& recognizer, StringView sequence, u64 timestamp = 1, bool over_link = false)
{
    QPointF position(100, 100);
    recognizer.press(Recognizer::Button::Right, position, timestamp++, false, over_link);
    for (auto direction : sequence.bytes()) {
        switch (direction) {
        case 'R':
            position.rx() += 25;
            break;
        case 'D':
            position.ry() += 25;
            break;
        case 'L':
            position.rx() -= 25;
            break;
        case 'U':
            position.ry() -= 25;
            break;
        default:
            VERIFY_NOT_REACHED();
        }
        recognizer.move(position, timestamp++);
    }
    return recognizer.release(Recognizer::Button::Right, position, timestamp);
}

TEST_CASE(jitter_threshold_collapse_and_direction_hysteresis)
{
    Recognizer recognizer;
    recognizer.press(Recognizer::Button::Right, QPointF(0, 0), 0, false);
    recognizer.move(QPointF(19, 0), 1);
    auto click = recognizer.release(Recognizer::Button::Right, QPointF(19, 0), 2);
    EXPECT(click.request_context_menu);
    EXPECT(!click.consumed);
    EXPECT(!click.command.has_value());
    auto duplicate_release = recognizer.release(Recognizer::Button::Right, QPointF(19, 0), 2);
    EXPECT(!duplicate_release.request_context_menu);

    recognizer.press(Recognizer::Button::Right, QPointF(0, 0), 3, false);
    recognizer.move(QPointF(20, 0), 4); // Logical coordinates: exact threshold is enough regardless of device pixel ratio.
    auto exact_threshold = recognizer.release(Recognizer::Button::Right, QPointF(20, 0), 5);
    EXPECT_EQ(exact_threshold.command.value(), "COMMAND_PAGE_FORWARD"_string);

    recognizer.press(Recognizer::Button::Right, QPointF(0, 0), 6, false);
    recognizer.move(QPointF(25, 0), 7);
    recognizer.move(QPointF(41, 19), 8); // 49 degrees from the segment anchor stays Right within hysteresis.
    recognizer.move(QPointF(49, 38), 9); // Repeated Down collapses; it does not add another segment.
    auto result = recognizer.release(Recognizer::Button::Right, QPointF(49, 38), 10);
    EXPECT(result.consumed);
    EXPECT_EQ(result.recorded_sequence, "RD"_string);
    EXPECT(!result.command.has_value());

    recognizer.press(Recognizer::Button::Right, QPointF(0, 0), 11, false);
    auto invalid_button = recognizer.press(static_cast<Recognizer::Button>(255), QPointF(0, 0), 12, false);
    EXPECT(invalid_button.consumed);
    auto after_cancel = recognizer.release(Recognizer::Button::Right, QPointF(0, 0), 13);
    EXPECT(!after_cancel.request_context_menu);
    EXPECT(!after_cancel.command.has_value());
}

TEST_CASE(verified_vivaldi_default_direction_map_and_link_priority)
{
    struct Expected {
        StringView sequence;
        StringView command;
    };
    constexpr Expected defaults[] = {
        { "L"sv, "COMMAND_PAGE_BACK"sv },
        { "R"sv, "COMMAND_PAGE_FORWARD"sv },
        { "D"sv, "COMMAND_NEW_TAB"sv },
        { "DU"sv, "COMMAND_NEW_BACKGROUND_TAB"sv },
        { "DR"sv, "COMMAND_CLOSE_TAB"sv },
        { "UD"sv, "COMMAND_PAGE_REFRESH"sv },
        { "U"sv, "COMMAND_STOP_PAGE"sv },
        { "UR"sv, "COMMAND_TAB_REOPEN_RECENTLY_CLOSED"sv },
        { "LD"sv, "COMMAND_PAGE_REWIND"sv },
        { "RU"sv, "COMMAND_PAGE_FAST_FORWARD"sv },
    };
    for (auto const& expected : defaults) {
        Recognizer recognizer;
        auto result = perform_stroke(recognizer, expected.sequence);
        EXPECT(result.command.has_value());
        if (result.command.has_value())
            EXPECT_EQ(result.command.value(), expected.command);
        EXPECT_EQ(result.recorded_sequence, expected.sequence);
    }

    Recognizer background;
    auto background_result = perform_stroke(background, "DU"sv);
    EXPECT_EQ(background_result.command.value(), "COMMAND_NEW_BACKGROUND_TAB"_string);

    Recognizer link;
    auto link_result = perform_stroke(link, "D"sv, 100, true);
    EXPECT_EQ(link_result.command.value(), "COMMAND_NEW_TAB_LINK"_string);
    Recognizer plain;
    auto plain_result = perform_stroke(plain, "D"sv, 200, false);
    EXPECT_EQ(plain_result.command.value(), "COMMAND_NEW_TAB"_string);
}

TEST_CASE(rocker_orders_fire_once_and_suppress_context_menu)
{
    Recognizer right_then_left;
    auto command = right_then_left.press(Recognizer::Button::Right, QPointF(0, 0), 0, false);
    EXPECT(!command.command.has_value());
    command = right_then_left.press(Recognizer::Button::Left, QPointF(0, 0), 1, false);
    EXPECT_EQ(command.command.value(), "COMMAND_PAGE_BACK"_string);
    EXPECT(command.consumed);
    EXPECT_EQ(command.recorded_sequence, "RL"_string);
    auto release_left = right_then_left.release(Recognizer::Button::Left, QPointF(0, 0), 2);
    auto release_right = right_then_left.release(Recognizer::Button::Right, QPointF(0, 0), 3);
    EXPECT(release_left.consumed);
    EXPECT(release_right.consumed);
    EXPECT(!release_left.request_context_menu);
    EXPECT(!release_right.request_context_menu);
    EXPECT(!release_left.command.has_value());
    EXPECT(!release_right.command.has_value());

    Recognizer left_then_right;
    left_then_right.press(Recognizer::Button::Left, QPointF(0, 0), 10, false);
    auto forward = left_then_right.press(Recognizer::Button::Right, QPointF(0, 0), 11, false);
    EXPECT_EQ(forward.command.value(), "COMMAND_PAGE_FORWARD"_string);
    left_then_right.release(Recognizer::Button::Right, QPointF(0, 0), 12);
    left_then_right.release(Recognizer::Button::Left, QPointF(0, 0), 13);
}

TEST_CASE(alt_left_unknown_incomplete_cancel_timeout_and_clock_rollback)
{
    Recognizer::Configuration custom;
    custom.alt_left_enabled = true;
    custom.timeout_ms = 50;
    custom.bindings.append({ Recognizer::Trigger::Stroke, "RU"_string, false, "CUSTOM_ACTION"_string });
    Recognizer recognizer(move(custom));
    auto ignored = recognizer.press(Recognizer::Button::Left, QPointF(0, 0), 1, false);
    EXPECT(!ignored.consumed);
    recognizer.release(Recognizer::Button::Left, QPointF(0, 0), 2);

    recognizer.press(Recognizer::Button::Left, QPointF(0, 0), 3, true);
    recognizer.move(QPointF(25, 0), 4);
    auto partial = recognizer.release(Recognizer::Button::Left, QPointF(25, 0), 5);
    EXPECT(partial.consumed);
    EXPECT(!partial.command.has_value());
    EXPECT_EQ(partial.recorded_sequence, "R"_string);

    auto unknown = perform_stroke(recognizer, "L"sv, 6);
    EXPECT(unknown.consumed);
    EXPECT(!unknown.command.has_value());
    EXPECT(!unknown.request_context_menu);

    recognizer.press(Recognizer::Button::Left, QPointF(0, 0), 20, true);
    auto timed_out = recognizer.move(QPointF(25, 0), 71);
    EXPECT(timed_out.consumed);
    EXPECT(!timed_out.command.has_value());

    recognizer.press(Recognizer::Button::Left, QPointF(0, 0), 80, true);
    auto backwards = recognizer.move(QPointF(25, 0), 79);
    EXPECT(backwards.consumed);
    EXPECT(!backwards.command.has_value());
    auto cancelled = recognizer.cancel(Recognizer::CancelReason::PointerLock, 81);
    EXPECT(!cancelled.command.has_value());

    auto non_finite = recognizer.press(Recognizer::Button::Right, QPointF(std::numeric_limits<double>::infinity(), 0), 82, false);
    EXPECT(!non_finite.command.has_value());
}

TEST_CASE(wheel_requires_explicit_gesture_and_configuration_roundtrips)
{
    Recognizer::Configuration config;
    config.bindings.append({ Recognizer::Trigger::Wheel, "wheel_up"_string, false, "SCROLL_ACTION"_string });
    Recognizer recognizer(config);
    auto ordinary_scroll = recognizer.wheel(Recognizer::WheelDirection::Up, false, false, 1);
    EXPECT(!ordinary_scroll.consumed);
    EXPECT(!ordinary_scroll.command.has_value());
    auto gesture_scroll = recognizer.wheel(Recognizer::WheelDirection::Up, false, true, 2);
    EXPECT(gesture_scroll.consumed);
    EXPECT_EQ(gesture_scroll.command.value(), "SCROLL_ACTION"_string);
    auto modified_scroll = recognizer.wheel(Recognizer::WheelDirection::Up, true, false, 3);
    EXPECT_EQ(modified_scroll.command.value(), "SCROLL_ACTION"_string);
    auto invalid_wheel = recognizer.wheel(static_cast<Recognizer::WheelDirection>(255), true, false, 4);
    EXPECT(!invalid_wheel.command.has_value());
    EXPECT(!invalid_wheel.consumed);

    auto defaults = Recognizer::default_configuration();
    auto serialized = MUST(Recognizer::encode_configuration(defaults));
    auto decoded = MUST(Recognizer::decode_configuration(serialized));
    EXPECT_EQ(decoded.bindings.size(), defaults.bindings.size());
    EXPECT_EQ(decoded.bindings[0].command, "COMMAND_PAGE_BACK"_string);
    EXPECT_EQ(decoded.alt_left_enabled, false);

    auto duplicate_config = defaults;
    duplicate_config.bindings.append(duplicate_config.bindings[0]);
    EXPECT(Recognizer::encode_configuration(duplicate_config).is_error());
    auto non_finite_config = defaults;
    non_finite_config.threshold = std::numeric_limits<double>::quiet_NaN();
    EXPECT(Recognizer::encode_configuration(non_finite_config).is_error());
    StringView duplicate_json = "{\"version\":1,\"enabled\":true,\"rightButtonEnabled\":true,\"altLeftEnabled\":false,\"rockerEnabled\":true,\"threshold\":20,\"timeoutMs\":10000,\"bindings\":[{\"trigger\":\"stroke\",\"sequence\":\"R\",\"overLink\":false,\"command\":\"ONE\"},{\"trigger\":\"stroke\",\"sequence\":\"R\",\"overLink\":false,\"command\":\"TWO\"}]}"sv;
    EXPECT(Recognizer::decode_configuration(duplicate_json).is_error());
    StringView bad_number = "{\"version\":1,\"enabled\":true,\"rightButtonEnabled\":true,\"altLeftEnabled\":false,\"rockerEnabled\":true,\"threshold\":1e999,\"timeoutMs\":10000,\"bindings\":[]}"sv;
    EXPECT(Recognizer::decode_configuration(bad_number).is_error());
}
