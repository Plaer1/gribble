/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#pragma once

#include <AK/Function.h>
#include <AK/Optional.h>
#include <AK/String.h>
#include <LibURL/URL.h>
#include <UI/Qt/GestureRecognizer.h>

#include <QElapsedTimer>
#include <QMouseEvent>
#include <QPointF>
#include <QObject>
#include <QPainterPath>
#include <QPointer>
#include <QTimer>

#include <memory>

class QContextMenuEvent;
class QWidget;
class QWheelEvent;

namespace Ladybird {

class GestureInputFilter final : public QObject {
public:
    struct Callbacks {
        Function<void(String command, Optional<URL::URL> captured_link)> on_command;
        Function<Optional<URL::URL>()> hovered_link;
        Function<bool()> can_handle;
        Function<void()> cancel_page_press;
        Function<void()> on_combined_right_gesture_claim;
        Function<void(QPointF)> on_box_select_start;
        Function<void(QPointF)> on_box_select_move;
        Function<void()> on_box_select_end;
        Function<bool()> is_combined_mode;
        Function<void(StringView)> on_progress;
        Function<void(QWidget&, bool)> on_widget_trail;
        Function<bool()> native_option_held;
    };

    GestureInputFilter(QWidget&, GestureRecognizer::Configuration, Callbacks);
    virtual ~GestureInputFilter() override;

    void cancel();
    void reconfigure(GestureRecognizer::Configuration);
    void radial_menu_claimed();
    void pointer_locked();

private:
    virtual bool eventFilter(QObject*, QEvent*) override;

    u64 monotonic_time_ms() const;
    bool has_capture_state() const;
    bool handle_press(QMouseEvent&);
    bool handle_move(QMouseEvent&);
    bool option_held(Qt::KeyboardModifiers) const;
    void finish_hover_stroke();
    void discard_hover_stroke();
    bool handle_release(QMouseEvent&);
    bool handle_wheel(QWheelEvent&);
    bool handle_context_menu(QContextMenuEvent&);
    void begin_buffered_press(QMouseEvent&, GestureRecognizer::Button, Optional<URL::URL>);
    void discard_buffered_press_and_suppress_release();
    bool cancel_active_gesture(GestureRecognizer::CancelReason, bool cancel_forwarded_press);
    void on_timeout();
    bool invoke_cancel_page_press();
    bool invoke_progress(StringView);
    void dispatch_command(String, Optional<URL::URL>);
    void replay_click(QMouseEvent& release_event);
    void suppress_next_mouse_context_menu();
    void stop_timeout_if_idle();
    Optional<URL::URL> hovered_link() const;
    static GestureRecognizer::Button button_for(Qt::MouseButton);
    void start_trail(QPointF);
    void extend_trail(QPointF, bool gesture_recognized);
    void clear_trail();

    QPointer<QWidget> m_target;
    QPointer<QWidget> m_window;
    GestureRecognizer m_recognizer;
    Callbacks m_callbacks;
    QElapsedTimer m_clock;
    QTimer m_timeout_timer;
    QTimer m_hover_idle_timer;
    Optional<QPointF> m_hover_last_point;
    Optional<URL::URL> m_hover_link;
    std::unique_ptr<QMouseEvent> m_buffered_press;
    Optional<GestureRecognizer::Button> m_buffered_button;
    Optional<URL::URL> m_buffered_link;
    bool m_swallow_left_release { false };
    bool m_swallow_right_release { false };
    bool m_forwarded_left_press { false };
    bool m_combined_right_tracking { false };
    bool m_box_select_active { false };
    bool m_combined_right_claimed { false };
    Optional<URL::URL> m_combined_right_link;
    bool m_replaying { false };
    bool m_ignore_mouse_context_menu { false };
    u64 m_ignore_mouse_context_menu_before_ms { 0 };
    // The stroke trail is drawn over the page once a press has moved far enough to be a gesture.
    QPointer<QWidget> m_trail_overlay;
    int m_trail_accent_index { -1 };
    QPainterPath m_pending_trail;
    bool m_trail_tracking { false };

public:
    QWidget* trail_overlay_for_testing() const { return m_trail_overlay.data(); }
    size_t trail_point_count_for_testing() const;
};

}
