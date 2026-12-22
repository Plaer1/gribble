/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/StdLibExtras.h>
#include <LibTest/TestCase.h>
#include <UI/Qt/GestureInputFilter.h>

#include <QApplication>
#include <QContextMenuEvent>
#include <QEventLoop>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QTimer>
#include <QWheelEvent>
#include <QWidget>

using Filter = Ladybird::GestureInputFilter;
using Recognizer = Ladybird::GestureRecognizer;

namespace {

class Target final : public QWidget {
public:
    int moves { 0 };
    int presses { 0 };
    int releases { 0 };
    int context_menus { 0 };
    int wheel_events { 0 };
    int double_clicks { 0 };
    ulong last_press_timestamp { 0 };
    ulong last_release_timestamp { 0 };

private:
    virtual void mouseMoveEvent(QMouseEvent*) override { ++moves; }
    virtual void mousePressEvent(QMouseEvent* event) override
    {
        ++presses;
        last_press_timestamp = event->timestamp();
    }
    virtual void mouseDoubleClickEvent(QMouseEvent* event) override
    {
        ++double_clicks;
        mousePressEvent(event);
    }
    virtual void mouseReleaseEvent(QMouseEvent* event) override
    {
        ++releases;
        last_release_timestamp = event->timestamp();
    }
    virtual void contextMenuEvent(QContextMenuEvent*) override { ++context_menus; }
    virtual void wheelEvent(QWheelEvent*) override { ++wheel_events; }
};

struct Fixture {
    Fixture()
    {
        callbacks.on_command = [&](String, Optional<URL::URL>) { ++commands; };
        callbacks.hovered_link = [] { return Optional<URL::URL> {}; };
        callbacks.can_handle = [] { return true; };
        callbacks.cancel_page_press = [&] { ++cancellations; };
        filter = new Filter(target, Recognizer::default_configuration(), move(callbacks));
    }

    Target target;
    Filter::Callbacks callbacks;
    Filter* filter { nullptr };
    int commands { 0 };
    int cancellations { 0 };
};

void send_press(Target& target, Qt::MouseButton button, Qt::MouseButtons buttons, Qt::KeyboardModifiers modifiers = Qt::NoModifier, ulong timestamp = 0)
{
    QMouseEvent event { QEvent::MouseButtonPress, QPointF { 5, 7 }, QPointF { 5, 7 }, button, buttons, modifiers };
    event.setTimestamp(timestamp);
    QApplication::sendEvent(&target, &event);
}

void send_release(Target& target, Qt::MouseButton button, Qt::MouseButtons buttons = Qt::NoButton, ulong timestamp = 0, QPointF position = { 5, 7 })
{
    QMouseEvent event { QEvent::MouseButtonRelease, position, position, button, buttons, Qt::NoModifier };
    event.setTimestamp(timestamp);
    QApplication::sendEvent(&target, &event);
}

}

TEST_CASE(plain_right_click_replays_exact_press_and_release)
{
    Fixture fixture;
    send_press(fixture.target, Qt::RightButton, Qt::RightButton, Qt::NoModifier, 123);
    EXPECT_EQ(fixture.target.presses, 0);
    send_release(fixture.target, Qt::RightButton, Qt::NoButton, 456);
    EXPECT_EQ(fixture.target.presses, 1);
    EXPECT_EQ(fixture.target.releases, 1);
    EXPECT_EQ(fixture.target.last_press_timestamp, 123UL);
    EXPECT_EQ(fixture.target.last_release_timestamp, 456UL);
    EXPECT_EQ(fixture.commands, 0);
}

TEST_CASE(right_stroke_drops_press_and_dispatches_once)
{
    Fixture fixture;
    send_press(fixture.target, Qt::RightButton, Qt::RightButton);
    QMouseEvent move_event { QEvent::MouseMove, QPointF { 40, 7 }, QPointF { 40, 7 }, Qt::NoButton, Qt::RightButton, Qt::NoModifier };
    QApplication::sendEvent(&fixture.target, &move_event);
    QMouseEvent continued_move { QEvent::MouseMove, QPointF { 45, 7 }, QPointF { 45, 7 }, Qt::NoButton, Qt::RightButton, Qt::NoModifier };
    QApplication::sendEvent(&fixture.target, &continued_move);
    EXPECT_EQ(fixture.target.moves, 0);
    send_release(fixture.target, Qt::RightButton, Qt::NoButton, 0, QPointF { 40, 7 });
    EXPECT_EQ(fixture.target.presses, 0);
    EXPECT_EQ(fixture.target.releases, 0);
    EXPECT_EQ(fixture.commands, 1);
}

TEST_CASE(combined_right_tap_stays_native_below_sensitivity_and_drag_claims_above)
{
    Target target;
    int commands = 0;
    int cancellations = 0;
    int claims = 0;
    bool combined = true;
    auto configuration = Recognizer::default_configuration();
    configuration.threshold = 20;
    configuration.bindings.clear();
    configuration.bindings.append({ Web::Interaction::GestureTrigger::Stroke, "R"_string, false, "COMMAND_PAGE_BACK"_string });
    Filter::Callbacks callbacks;
    callbacks.is_combined_mode = [&] { return combined; };
    callbacks.on_combined_right_gesture_claim = [&] { ++claims; };
    callbacks.cancel_page_press = [&] { ++cancellations; };
    callbacks.on_command = [&](String, Optional<URL::URL>) { ++commands; };
    Filter filter(target, move(configuration), move(callbacks));

    send_press(target, Qt::RightButton, Qt::RightButton);
    QMouseEvent small_move { QEvent::MouseMove, QPointF { 18, 7 }, QPointF { 18, 7 }, Qt::NoButton, Qt::RightButton, Qt::NoModifier };
    QApplication::sendEvent(&target, &small_move);
    send_release(target, Qt::RightButton);
    EXPECT_EQ(target.presses, 1);
    EXPECT_EQ(target.releases, 1);
    EXPECT_EQ(commands, 0);
    EXPECT_EQ(cancellations, 0);

    send_press(target, Qt::RightButton, Qt::RightButton, Qt::ShiftModifier);
    QMouseEvent shifted_move { QEvent::MouseMove, QPointF { 40, 7 }, QPointF { 40, 7 }, Qt::NoButton, Qt::RightButton, Qt::ShiftModifier };
    QApplication::sendEvent(&target, &shifted_move);
    send_release(target, Qt::RightButton, Qt::NoButton, 0, QPointF { 40, 7 });
    EXPECT_EQ(target.presses, 2);
    EXPECT_EQ(target.releases, 2);
    EXPECT_EQ(commands, 0);
    EXPECT_EQ(cancellations, 0);

    send_press(target, Qt::RightButton, Qt::RightButton);
    QMouseEvent threshold_move { QEvent::MouseMove, QPointF { 26, 7 }, QPointF { 26, 7 }, Qt::NoButton, Qt::RightButton, Qt::NoModifier };
    QApplication::sendEvent(&target, &threshold_move);
    send_release(target, Qt::RightButton, Qt::NoButton, 0, QPointF { 26, 7 });
    EXPECT_EQ(claims, 1);
    EXPECT_EQ(target.presses, 3); // The forwarded press is canceled through the callback.
    EXPECT_EQ(target.releases, 2);
    EXPECT_EQ(commands, 1);
    EXPECT_EQ(cancellations, 1);
}

TEST_CASE(combined_radial_hold_claim_wins_and_mode_change_finishes_forwarded_press)
{
    Target target;
    int commands = 0;
    bool combined = true;
    Filter::Callbacks callbacks;
    callbacks.is_combined_mode = [&] { return combined; };
    callbacks.on_combined_right_gesture_claim = [] {};
    callbacks.on_command = [&](String, Optional<URL::URL>) { ++commands; };
    Filter filter(target, Recognizer::default_configuration(), move(callbacks));

    send_press(target, Qt::RightButton, Qt::RightButton);
    filter.radial_menu_claimed(); // The radial hold timer claimed this press first.
    QMouseEvent move_event { QEvent::MouseMove, QPointF { 40, 7 }, QPointF { 40, 7 }, Qt::NoButton, Qt::RightButton, Qt::NoModifier };
    QApplication::sendEvent(&target, &move_event);
    send_release(target, Qt::RightButton, Qt::NoButton, 0, QPointF { 40, 7 });
    EXPECT_EQ(target.presses, 1);
    EXPECT_EQ(target.releases, 1);
    EXPECT_EQ(commands, 0);

    send_press(target, Qt::RightButton, Qt::RightButton);
    combined = false;
    filter.cancel(); // Changing modes while held clears the candidate without losing the native release.
    send_release(target, Qt::RightButton);
    EXPECT_EQ(target.presses, 2);
    EXPECT_EQ(target.releases, 2);
    EXPECT_EQ(commands, 0);
}

TEST_CASE(combined_multidirection_stroke_continues_after_initial_claim)
{
    Target target;
    int commands = 0;
    int claims = 0;
    int cancellations = 0;
    int progress_updates = 0;
    bool saw_full_sequence = false;
    Filter::Callbacks callbacks;
    callbacks.is_combined_mode = [] { return true; };
    callbacks.on_combined_right_gesture_claim = [&] { ++claims; };
    callbacks.cancel_page_press = [&] { ++cancellations; };
    callbacks.on_command = [&](String command, Optional<URL::URL>) {
        EXPECT_EQ(command, "COMMAND_PAGE_BACK"sv);
        ++commands;
    };
    callbacks.on_progress = [&](StringView sequence) {
        ++progress_updates;
        saw_full_sequence |= sequence == "RDL"sv;
    };
    auto configuration = Recognizer::default_configuration();
    configuration.bindings.clear();
    configuration.bindings.append({ Web::Interaction::GestureTrigger::Stroke, "RDL"_string, false, "COMMAND_PAGE_BACK"_string });
    Filter filter(target, move(configuration), move(callbacks));

    send_press(target, Qt::RightButton, Qt::RightButton);
    auto send_move = [&](QPointF position) {
        QMouseEvent event { QEvent::MouseMove, position, position, Qt::NoButton, Qt::RightButton, Qt::NoModifier };
        QApplication::sendEvent(&target, &event);
    };
    send_move({ 30, 7 });
    EXPECT(filter.trail_overlay_for_testing());
    auto initial_count = filter.trail_point_count_for_testing();
    send_move({ 30, 7 });
    EXPECT_EQ(filter.trail_point_count_for_testing(), initial_count);
    send_move({ 31, 7 });
    EXPECT_EQ(filter.trail_point_count_for_testing(), initial_count + 1);
    send_move({ 30, 32 });
    send_move({ 5, 32 });
    send_release(target, Qt::RightButton, Qt::NoButton, 0, QPointF { 5, 32 });

    EXPECT_EQ(claims, 1);
    EXPECT_EQ(cancellations, 1);
    EXPECT_EQ(commands, 1);
    EXPECT(saw_full_sequence);
    EXPECT_EQ(progress_updates, 3);
    EXPECT(!filter.trail_overlay_for_testing());
    EXPECT_EQ(target.releases, 0);
}

TEST_CASE(hover_skips_activation_checks_and_normal_stroke_trail_stays_bounded)
{
    Target target;
    size_t checks = 0;
    int trail_shows = 0;
    int trail_hides = 0;
    Filter::Callbacks callbacks;
    callbacks.can_handle = [&] { ++checks; return true; };
    callbacks.on_widget_trail = [&](QWidget&, bool visible) {
        if (visible)
            ++trail_shows;
        else
            ++trail_hides;
    };
    Filter filter(target, Recognizer::default_configuration(), move(callbacks));
    auto send_move = [&](int x, Qt::MouseButtons buttons) {
        QPointF point { static_cast<qreal>(x), 7 };
        QMouseEvent event { QEvent::MouseMove, point, point, Qt::NoButton, buttons, Qt::NoModifier };
        QApplication::sendEvent(&target, &event);
    };
    target.setMouseTracking(true);
    auto initial_checks = checks;
    for (int x = 0; x < 48; ++x)
        send_move(x, Qt::NoButton);
    EXPECT_EQ(checks, initial_checks);
    EXPECT_EQ(trail_shows, 0);
    send_press(target, Qt::RightButton, Qt::RightButton);
    for (int x = 6; x <= 2060; ++x)
        send_move(x, Qt::RightButton);
    EXPECT(filter.trail_overlay_for_testing());
    EXPECT_EQ(filter.trail_point_count_for_testing(), 1032u);
    filter.cancel();
    EXPECT(!filter.trail_overlay_for_testing());
    EXPECT_EQ(filter.trail_point_count_for_testing(), 0u);
    EXPECT_EQ(trail_shows, 1);
    EXPECT_EQ(trail_hides, 1);
}

TEST_CASE(native_option_stroke_dispatches_without_a_button_press)
{
    Target target;
    target.setMouseTracking(true);
    bool option_held = true;
    size_t commands = 0;
    Filter::Callbacks callbacks;
    callbacks.native_option_held = [&] { return option_held; };
    callbacks.on_command = [&](String, Optional<URL::URL>) { ++commands; };
    auto configuration = Recognizer::default_configuration();
    configuration.alt_left_enabled = true;
    Filter filter(target, configuration, move(callbacks));

    auto send_move = [&](qreal x) {
        QPointF point { x, 7 };
        QMouseEvent event { QEvent::MouseMove, point, point, Qt::NoButton, Qt::NoButton, Qt::NoModifier };
        QApplication::sendEvent(&target, &event);
    };
    auto release_option = [&] {
        option_held = false;
        QKeyEvent event { QEvent::KeyRelease, Qt::Key_Alt, Qt::NoModifier };
        QApplication::sendEvent(&target, &event);
    };

    send_move(5);
    send_move(40);
    EXPECT_EQ(commands, 0u);
    EXPECT(filter.trail_point_count_for_testing() >= 2);
    release_option();
    EXPECT_EQ(commands, 1u);
    EXPECT_EQ(filter.trail_point_count_for_testing(), 0u);

    option_held = true;
    send_move(5);
    send_move(40);
    QFocusEvent focus_out { QEvent::FocusOut };
    QApplication::sendEvent(&target, &focus_out);
    release_option();
    EXPECT_EQ(commands, 1u);
    EXPECT_EQ(target.presses, 0);
    EXPECT_EQ(target.releases, 0);
    EXPECT_EQ(filter.trail_point_count_for_testing(), 0u);
}

TEST_CASE(combined_shift_right_does_not_complete_pending_rocker_or_cancel_left_click)
{
    Target target;
    int commands = 0;
    int cancellations = 0;
    Filter::Callbacks callbacks;
    callbacks.is_combined_mode = [] { return true; };
    callbacks.cancel_page_press = [&] { ++cancellations; };
    callbacks.on_command = [&](String, Optional<URL::URL>) { ++commands; };
    auto configuration = Recognizer::default_configuration();
    configuration.bindings.clear();
    configuration.bindings.append({ Web::Interaction::GestureTrigger::Rocker, "LR"_string, false, "COMMAND_PAGE_BACK"_string });
    Filter filter(target, move(configuration), move(callbacks));

    send_press(target, Qt::LeftButton, Qt::LeftButton);
    send_press(target, Qt::RightButton, Qt::LeftButton | Qt::RightButton, Qt::ShiftModifier);
    send_release(target, Qt::RightButton, Qt::LeftButton);
    send_release(target, Qt::LeftButton);

    EXPECT_EQ(commands, 0);
    EXPECT_EQ(cancellations, 0);
    EXPECT_EQ(target.presses, 2);
    EXPECT_EQ(target.releases, 2);
}

TEST_CASE(combined_right_left_rocker_cancels_radial_hold_and_right_page_press)
{
    auto run_case = [](bool bind_rocker) {
        Target target;
        int commands = 0;
        int cancellations = 0;
        int radial_claim_cancellations = 0;
        Filter::Callbacks callbacks;
        callbacks.is_combined_mode = [] { return true; };
        callbacks.on_combined_right_gesture_claim = [&] { ++radial_claim_cancellations; };
        callbacks.cancel_page_press = [&] { ++cancellations; };
        callbacks.on_command = [&](String command, Optional<URL::URL>) {
            EXPECT_EQ(command, "COMMAND_PAGE_BACK"sv);
            ++commands;
        };
        auto configuration = Recognizer::default_configuration();
        configuration.bindings.clear();
        if (bind_rocker)
            configuration.bindings.append({ Web::Interaction::GestureTrigger::Rocker, "RL"_string, false, "COMMAND_PAGE_BACK"_string });
        Filter filter(target, move(configuration), move(callbacks));

        send_press(target, Qt::RightButton, Qt::RightButton);
        send_press(target, Qt::LeftButton, Qt::LeftButton | Qt::RightButton);
        send_release(target, Qt::LeftButton, Qt::RightButton);
        send_release(target, Qt::RightButton);

        EXPECT_EQ(commands, bind_rocker ? 1 : 0);
        EXPECT_EQ(radial_claim_cancellations, 1);
        EXPECT_EQ(cancellations, 1);
        EXPECT_EQ(target.presses, 1);
        EXPECT_EQ(target.releases, 0);
    };

    run_case(true);
    run_case(false);
}

TEST_CASE(box_selection_claims_both_button_orders_and_preserves_the_next_click)
{
    auto verify_chord = [](Qt::MouseButton first, Qt::MouseButton second) {
        Target target;
        int starts = 0;
        int moves = 0;
        int ends = 0;
        int cancels = 0;
        Filter::Callbacks callbacks;
        callbacks.is_combined_mode = [] { return true; };
        callbacks.on_box_select_start = [&](QPointF) { ++starts; };
        callbacks.on_box_select_move = [&](QPointF) { ++moves; };
        callbacks.on_box_select_end = [&] { ++ends; };
        callbacks.cancel_page_press = [&] { ++cancels; };
        Filter filter(target, Recognizer::default_configuration(), move(callbacks));

        send_press(target, first, first);
        send_press(target, second, first | second);
        EXPECT_EQ(starts, 1);
        EXPECT_EQ(cancels, 1);
        EXPECT_EQ(target.presses, 1);

        QMouseEvent move_event { QEvent::MouseMove, QPointF { 40, 30 }, QPointF { 40, 30 }, Qt::NoButton, first | second, Qt::NoModifier };
        QApplication::sendEvent(&target, &move_event);
        EXPECT_EQ(moves, 1);

        send_release(target, second, first);
        send_release(target, first);
        EXPECT_EQ(ends, 1);
        EXPECT_EQ(cancels, 2);
        EXPECT_EQ(target.releases, 0);

        send_press(target, Qt::LeftButton, Qt::LeftButton);
        send_release(target, Qt::LeftButton);
        EXPECT_EQ(target.presses, 2);
        EXPECT_EQ(target.releases, 1);
    };

    verify_chord(Qt::LeftButton, Qt::RightButton);
    verify_chord(Qt::RightButton, Qt::LeftButton);
}

TEST_CASE(double_click_press_is_buffered_for_gesture_recognition)
{
    Fixture fixture;
    QMouseEvent double_click { QEvent::MouseButtonDblClick, QPointF { 5, 7 }, QPointF { 5, 7 }, Qt::RightButton, Qt::RightButton, Qt::NoModifier };
    double_click.setTimestamp(321);
    QApplication::sendEvent(&fixture.target, &double_click);
    EXPECT_EQ(fixture.target.double_clicks, 0);
    QMouseEvent move_event { QEvent::MouseMove, QPointF { 40, 7 }, QPointF { 40, 7 }, Qt::NoButton, Qt::RightButton, Qt::NoModifier };
    QApplication::sendEvent(&fixture.target, &move_event);
    send_release(fixture.target, Qt::RightButton, Qt::NoButton, 0, QPointF { 40, 7 });
    EXPECT_EQ(fixture.target.double_clicks, 0);
    EXPECT_EQ(fixture.commands, 1);
}

TEST_CASE(ordinary_left_click_and_unmodified_wheel_are_untouched)
{
    Fixture fixture;
    send_press(fixture.target, Qt::LeftButton, Qt::LeftButton);
    send_release(fixture.target, Qt::LeftButton);
    EXPECT_EQ(fixture.target.presses, 1);
    EXPECT_EQ(fixture.target.releases, 1);
    QWheelEvent wheel { QPointF { 5, 7 }, QPointF { 5, 7 }, QPoint {}, QPoint { 0, 120 }, Qt::NoButton, Qt::NoModifier, Qt::NoScrollPhase, false };
    QApplication::sendEvent(&fixture.target, &wheel);
    EXPECT_EQ(fixture.target.wheel_events, 1);
}

TEST_CASE(escape_drops_buffered_right_press_and_release)
{
    Fixture fixture;
    send_press(fixture.target, Qt::RightButton, Qt::RightButton);
    QKeyEvent escape { QEvent::KeyPress, Qt::Key_Escape, Qt::NoModifier };
    EXPECT(QApplication::sendEvent(&fixture.target, &escape));
    send_release(fixture.target, Qt::RightButton);
    QContextMenuEvent context_menu { QContextMenuEvent::Mouse, QPoint { 5, 7 }, QPoint { 5, 7 } };
    QApplication::sendEvent(&fixture.target, &context_menu);
    EXPECT_EQ(fixture.target.presses, 0);
    EXPECT_EQ(fixture.target.releases, 0);
    EXPECT_EQ(fixture.target.context_menus, 0);
    EXPECT_EQ(fixture.commands, 0);
}

TEST_CASE(explicit_cancel_drops_buffered_press)
{
    Fixture fixture;
    send_press(fixture.target, Qt::RightButton, Qt::RightButton);
    fixture.filter->cancel();
    send_release(fixture.target, Qt::RightButton);
    EXPECT_EQ(fixture.target.presses, 0);
    EXPECT_EQ(fixture.target.releases, 0);
    EXPECT_EQ(fixture.commands, 0);
}

TEST_CASE(lost_mouse_grab_cancels_buffered_right_press_and_swallows_late_release)
{
    Fixture fixture;
    send_press(fixture.target, Qt::RightButton, Qt::RightButton);

    QEvent ungrab { QEvent::UngrabMouse };
    QApplication::sendEvent(&fixture.target, &ungrab);
    send_release(fixture.target, Qt::RightButton);
    QContextMenuEvent context_menu { QContextMenuEvent::Mouse, QPoint { 5, 7 }, QPoint { 5, 7 } };
    QApplication::sendEvent(&fixture.target, &context_menu);

    EXPECT_EQ(fixture.target.presses, 0);
    EXPECT_EQ(fixture.target.releases, 0);
    EXPECT_EQ(fixture.target.context_menus, 0);
    EXPECT_EQ(fixture.commands, 0);
    EXPECT_EQ(fixture.cancellations, 0);
}

TEST_CASE(lost_mouse_grab_cancels_forwarded_rocker_press_once)
{
    Fixture fixture;
    send_press(fixture.target, Qt::LeftButton, Qt::LeftButton);
    EXPECT_EQ(fixture.target.presses, 1);

    QEvent ungrab { QEvent::UngrabMouse };
    QApplication::sendEvent(&fixture.target, &ungrab);
    send_release(fixture.target, Qt::LeftButton);

    EXPECT_EQ(fixture.target.presses, 1);
    EXPECT_EQ(fixture.target.releases, 0);
    EXPECT_EQ(fixture.cancellations, 1);
    EXPECT_EQ(fixture.commands, 0);
}

TEST_CASE(ungrab_after_completed_click_does_not_cancel_or_duplicate_it)
{
    Fixture fixture;
    send_press(fixture.target, Qt::RightButton, Qt::RightButton);
    send_release(fixture.target, Qt::RightButton);

    QEvent ungrab { QEvent::UngrabMouse };
    QApplication::sendEvent(&fixture.target, &ungrab);

    EXPECT_EQ(fixture.target.presses, 1);
    EXPECT_EQ(fixture.target.releases, 1);
    EXPECT_EQ(fixture.target.context_menus, 0);
    EXPECT_EQ(fixture.cancellations, 0);
    EXPECT_EQ(fixture.commands, 0);
}

TEST_CASE(reconfigure_during_stroke_consumes_original_release)
{
    Fixture fixture;
    send_press(fixture.target, Qt::RightButton, Qt::RightButton);
    auto disabled_configuration = Recognizer::default_configuration();
    disabled_configuration.enabled = false;
    fixture.filter->reconfigure(move(disabled_configuration));
    send_release(fixture.target, Qt::RightButton);
    QContextMenuEvent context_menu { QContextMenuEvent::Mouse, QPoint { 5, 7 }, QPoint { 5, 7 } };
    QApplication::sendEvent(&fixture.target, &context_menu);
    EXPECT_EQ(fixture.target.presses, 0);
    EXPECT_EQ(fixture.target.releases, 0);
    EXPECT_EQ(fixture.target.context_menus, 0);
    EXPECT_EQ(fixture.commands, 0);
}

TEST_CASE(alt_left_is_buffered_only_when_enabled)
{
    Target target;
    auto configuration = Recognizer::default_configuration();
    configuration.alt_left_enabled = true;
    Filter::Callbacks callbacks;
    int commands = 0;
    callbacks.on_command = [&](String, Optional<URL::URL>) { ++commands; };
    callbacks.can_handle = [] { return true; };
    new Filter(target, move(configuration), move(callbacks));
    send_press(target, Qt::LeftButton, Qt::LeftButton, Qt::AltModifier);
    send_release(target, Qt::LeftButton);
    EXPECT_EQ(target.presses, 1);
    EXPECT_EQ(target.releases, 1);
    EXPECT_EQ(commands, 0);
}

TEST_CASE(rocker_orders_suppress_both_releases_and_cancel_forwarded_press)
{
    {
        Fixture fixture;
        send_press(fixture.target, Qt::LeftButton, Qt::LeftButton);
        send_press(fixture.target, Qt::RightButton, Qt::LeftButton | Qt::RightButton);
        send_release(fixture.target, Qt::LeftButton, Qt::RightButton);
        send_release(fixture.target, Qt::RightButton);
        EXPECT_EQ(fixture.target.presses, 1);
        EXPECT_EQ(fixture.target.releases, 0);
        EXPECT_EQ(fixture.cancellations, 1);
        EXPECT_EQ(fixture.commands, 1);
    }
    {
        Fixture fixture;
        send_press(fixture.target, Qt::RightButton, Qt::RightButton);
        send_press(fixture.target, Qt::LeftButton, Qt::LeftButton | Qt::RightButton);
        send_release(fixture.target, Qt::RightButton, Qt::LeftButton);
        send_release(fixture.target, Qt::LeftButton);
        EXPECT_EQ(fixture.target.presses, 0);
        EXPECT_EQ(fixture.target.releases, 0);
        EXPECT_EQ(fixture.cancellations, 0);
        EXPECT_EQ(fixture.commands, 1);
    }
}

TEST_CASE(configured_wheel_gesture_cancels_forwarded_left_press)
{
    Target target;
    auto configuration = Recognizer::default_configuration();
    configuration.bindings.append({ Recognizer::Trigger::Wheel, "wheel_up"_string, false, "WHEEL_ACTION"_string });
    Filter::Callbacks callbacks;
    int commands = 0;
    int cancellations = 0;
    callbacks.on_command = [&](String, Optional<URL::URL>) { ++commands; };
    callbacks.can_handle = [] { return true; };
    callbacks.cancel_page_press = [&] { ++cancellations; };
    new Filter(target, move(configuration), move(callbacks));

    send_press(target, Qt::LeftButton, Qt::LeftButton);
    QWheelEvent wheel { QPointF { 5, 7 }, QPointF { 5, 7 }, QPoint {}, QPoint { 0, 120 }, Qt::LeftButton, Qt::ControlModifier, Qt::NoScrollPhase, false };
    EXPECT(QApplication::sendEvent(&target, &wheel));
    send_release(target, Qt::LeftButton);
    EXPECT_EQ(commands, 1);
    EXPECT_EQ(cancellations, 1);
    EXPECT_EQ(target.releases, 0);
}

TEST_CASE(command_callback_can_delete_filter)
{
    Target target;
    Filter* filter { nullptr };
    Filter::Callbacks callbacks;
    callbacks.can_handle = [] { return true; };
    callbacks.on_command = [&](String, Optional<URL::URL>) {
        delete filter;
        filter = nullptr;
    };
    filter = new Filter(target, Recognizer::default_configuration(), move(callbacks));
    send_press(target, Qt::RightButton, Qt::RightButton);
    QMouseEvent move_event { QEvent::MouseMove, QPointF { 40, 7 }, QPointF { 40, 7 }, Qt::NoButton, Qt::RightButton, Qt::NoModifier };
    QApplication::sendEvent(&target, &move_event);
    send_release(target, Qt::RightButton, Qt::NoButton, 0, QPointF { 40, 7 });
    EXPECT(filter == nullptr);
    EXPECT_EQ(target.presses, 0);
    EXPECT_EQ(target.releases, 0);
}

TEST_CASE(reconfigure_survives_filter_deletion_from_cancel_callback)
{
    Target target;
    Filter* filter { nullptr };
    Filter::Callbacks callbacks;
    callbacks.can_handle = [] { return true; };
    callbacks.cancel_page_press = [&] {
        delete filter;
        filter = nullptr;
    };
    filter = new Filter(target, Recognizer::default_configuration(), move(callbacks));
    send_press(target, Qt::LeftButton, Qt::LeftButton);
    auto configuration = Recognizer::default_configuration();
    filter->reconfigure(move(configuration));
    EXPECT(filter == nullptr);
    EXPECT_EQ(target.presses, 1);
    EXPECT_EQ(target.releases, 0);
}

TEST_CASE(unknown_stroke_is_dropped_without_dispatch)
{
    Fixture fixture;
    send_press(fixture.target, Qt::RightButton, Qt::RightButton);
    QMouseEvent move_event { QEvent::MouseMove, QPointF { 40, 7 }, QPointF { 40, 7 }, Qt::NoButton, Qt::RightButton, Qt::NoModifier };
    QApplication::sendEvent(&fixture.target, &move_event);
    QMouseEvent second_move { QEvent::MouseMove, QPointF { 40, 40 }, QPointF { 40, 40 }, Qt::NoButton, Qt::RightButton, Qt::NoModifier };
    QApplication::sendEvent(&fixture.target, &second_move);
    send_release(fixture.target, Qt::RightButton, Qt::NoButton, 0, QPointF { 40, 40 });
    EXPECT_EQ(fixture.target.presses, 0);
    EXPECT_EQ(fixture.target.releases, 0);
    EXPECT_EQ(fixture.commands, 0);
}

TEST_CASE(timeout_drops_buffered_press)
{
    Target target;
    auto configuration = Recognizer::default_configuration();
    configuration.timeout_ms = 1;
    Filter::Callbacks callbacks;
    int commands = 0;
    callbacks.on_command = [&](String, Optional<URL::URL>) { ++commands; };
    callbacks.can_handle = [] { return true; };
    new Filter(target, move(configuration), move(callbacks));
    send_press(target, Qt::RightButton, Qt::RightButton);
    QEventLoop loop;
    QTimer::singleShot(10, &loop, &QEventLoop::quit);
    loop.exec();
    send_release(target, Qt::RightButton);
    EXPECT_EQ(target.presses, 0);
    EXPECT_EQ(target.releases, 0);
    EXPECT_EQ(commands, 0);
}

TEST_CASE(pointer_lock_preserves_triggering_press_and_releases_gesture_capture)
{
    Fixture fixture;
    send_press(fixture.target, Qt::LeftButton, Qt::LeftButton);
    fixture.filter->pointer_locked();
    send_release(fixture.target, Qt::LeftButton);
    EXPECT_EQ(fixture.target.presses, 1);
    EXPECT_EQ(fixture.target.releases, 1);
    EXPECT_EQ(fixture.cancellations, 0);

    send_press(fixture.target, Qt::RightButton, Qt::RightButton);
    EXPECT_EQ(fixture.target.presses, 1);
    fixture.filter->pointer_locked();
    send_release(fixture.target, Qt::RightButton);
    EXPECT_EQ(fixture.target.releases, 2);
    EXPECT_EQ(fixture.commands, 0);
}
