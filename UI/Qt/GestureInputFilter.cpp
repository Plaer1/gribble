/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <UI/Qt/GestureInputFilter.h>

#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QWheelEvent>
#include <QWidget>

#include <AK/StdLibExtras.h>

#include <cmath>

namespace Ladybird {

namespace {

// Draws the in-progress stroke above the page without taking mouse input.
class GestureTrailOverlay final : public QWidget {
public:
    GestureTrailOverlay(QWidget& parent, Vector<QPointF> const& points)
        : QWidget(&parent)
        , m_points(points)
    {
        setObjectName("GestureTrailOverlay");
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setAttribute(Qt::WA_NoSystemBackground);
        setAttribute(Qt::WA_TranslucentBackground);
        setFocusPolicy(Qt::NoFocus);
    }

private:
    virtual void paintEvent(QPaintEvent*) override
    {
        if (m_points.size() < 2)
            return;
        QPainter painter(this);
        painter.setRenderHint(QPainter::Antialiasing);
        QPainterPath path(m_points.first());
        for (size_t i = 1; i < m_points.size(); ++i)
            path.lineTo(m_points[i]);
        auto color = palette().color(QPalette::Highlight);
        color.setAlpha(200);
        painter.setPen(QPen(color, 4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.drawPath(path);
    }

    Vector<QPointF> const& m_points;
};

}

void GestureInputFilter::start_trail(QPointF point)
{
    m_trail_points.clear_with_capacity();
    m_trail_points.append(point);
    m_trail_tracking = true;
}

void GestureInputFilter::extend_trail(QPointF point, bool gesture_recognized)
{
    if (!m_trail_tracking || !m_target)
        return;
    // A trail is bounded; long strokes keep their most recent points.
    constexpr size_t maximum_trail_points = 2048;
    if (m_trail_points.size() == maximum_trail_points)
        m_trail_points.remove(0, maximum_trail_points / 2);
    m_trail_points.append(point);
    if (!m_trail_overlay && gesture_recognized) {
        auto* overlay = new GestureTrailOverlay(*m_target, m_trail_points);
        overlay->setGeometry(m_target->rect());
        overlay->show();
        overlay->raise();
        m_trail_overlay = overlay;
    }
    if (m_trail_overlay)
        m_trail_overlay->update();
}

void GestureInputFilter::clear_trail()
{
    m_trail_tracking = false;
    m_trail_points.clear_with_capacity();
    if (auto* overlay = m_trail_overlay.data()) {
        m_trail_overlay.clear();
        overlay->hide();
        overlay->deleteLater();
    }
}

GestureInputFilter::GestureInputFilter(QWidget& target, GestureRecognizer::Configuration configuration, Callbacks callbacks)
    : QObject(&target)
    , m_target(&target)
    , m_recognizer(move(configuration))
    , m_callbacks(move(callbacks))
{
    m_clock.start();
    m_timeout_timer.setSingleShot(true);
    QObject::connect(&m_timeout_timer, &QTimer::timeout, this, [this] { on_timeout(); });
    target.installEventFilter(this);
    if (auto* window = target.window(); window != &target) {
        m_window = window;
        window->installEventFilter(this);
    }
}

GestureInputFilter::~GestureInputFilter()
{
    // The overlay borrows m_trail_points; it must not outlive this filter.
    if (auto* overlay = m_trail_overlay.data())
        delete overlay;
}

void GestureInputFilter::cancel()
{
    if (has_capture_state())
        cancel_active_gesture(GestureRecognizer::CancelReason::Explicit, true);
}

void GestureInputFilter::radial_menu_claimed()
{
    if (!m_combined_right_tracking)
        return;
    clear_trail();
    m_recognizer.cancel(GestureRecognizer::CancelReason::Explicit, monotonic_time_ms());
    m_combined_right_tracking = false;
    m_combined_right_claimed = false;
    m_combined_right_link.clear();
}

void GestureInputFilter::reconfigure(GestureRecognizer::Configuration configuration)
{
    QPointer<GestureInputFilter> self(this);
    cancel();
    if (!self)
        return;
    self->m_recognizer = GestureRecognizer(AK::move(configuration));
}

u64 GestureInputFilter::monotonic_time_ms() const
{
    auto elapsed_nanoseconds = m_clock.nsecsElapsed();
    if (elapsed_nanoseconds < 0)
        return 0;
    return static_cast<u64>(elapsed_nanoseconds / 1'000'000);
}

bool GestureInputFilter::has_capture_state() const
{
    return m_buffered_press || m_swallow_left_release || m_swallow_right_release || m_forwarded_left_press || m_combined_right_tracking;
}

GestureRecognizer::Button GestureInputFilter::button_for(Qt::MouseButton button)
{
    switch (button) {
    case Qt::LeftButton:
        return GestureRecognizer::Button::Left;
    case Qt::RightButton:
        return GestureRecognizer::Button::Right;
    case Qt::MiddleButton:
        return GestureRecognizer::Button::Middle;
    default:
        return GestureRecognizer::Button::Other;
    }
}

Optional<URL::URL> GestureInputFilter::hovered_link() const
{
    if (!m_callbacks.hovered_link)
        return {};
    return m_callbacks.hovered_link();
}

void GestureInputFilter::begin_buffered_press(QMouseEvent& event, GestureRecognizer::Button button, Optional<URL::URL> link)
{
    m_buffered_press = std::make_unique<QMouseEvent>(event.type(), event.position(), event.scenePosition(), event.globalPosition(), event.button(), event.buttons(), event.modifiers(), event.pointingDevice());
    m_buffered_press->setTimestamp(event.timestamp());
    m_buffered_button = button;
    m_buffered_link = move(link);
    start_trail(event.position());
    if (button == GestureRecognizer::Button::Right)
        m_swallow_right_release = false;
    else
        m_swallow_left_release = false;
    m_timeout_timer.start(static_cast<int>(m_recognizer.configuration().timeout_ms));
}

void GestureInputFilter::discard_buffered_press_and_suppress_release()
{
    if (m_buffered_button == GestureRecognizer::Button::Right)
        m_swallow_right_release = true;
    else if (m_buffered_button == GestureRecognizer::Button::Left)
        m_swallow_left_release = true;
    m_buffered_press.reset();
    m_buffered_button.clear();
    m_buffered_link.clear();
    m_timeout_timer.stop();
}

bool GestureInputFilter::invoke_cancel_page_press()
{
    if (!m_callbacks.cancel_page_press)
        return true;

    QPointer<GestureInputFilter> self(this);
    auto callback = move(m_callbacks.cancel_page_press);
    m_replaying = true;
    callback();
    if (!self)
        return false;
    self->m_replaying = false;
    self->m_callbacks.cancel_page_press = move(callback);
    return true;
}

bool GestureInputFilter::invoke_progress(StringView sequence)
{
    if (!m_callbacks.on_progress)
        return true;
    QPointer<GestureInputFilter> self(this);
    auto callback = move(m_callbacks.on_progress);
    callback(sequence);
    if (!self)
        return false;
    self->m_callbacks.on_progress = move(callback);
    return true;
}

void GestureInputFilter::dispatch_command(String command, Optional<URL::URL> link)
{
    if (!m_callbacks.on_command)
        return;
    QPointer<GestureInputFilter> self(this);
    auto callback = move(m_callbacks.on_command);
    callback(move(command), move(link));
    if (!self)
        return;
    self->m_callbacks.on_command = move(callback);
}

void GestureInputFilter::suppress_next_mouse_context_menu()
{
    m_ignore_mouse_context_menu = true;
    m_ignore_mouse_context_menu_before_ms = monotonic_time_ms() + 750;
}

void GestureInputFilter::stop_timeout_if_idle()
{
    if (!m_buffered_press)
        m_timeout_timer.stop();
}

bool GestureInputFilter::cancel_active_gesture(GestureRecognizer::CancelReason reason, bool cancel_forwarded_press)
{
    clear_trail();
    m_recognizer.cancel(reason, monotonic_time_ms());
    auto was_buffering_right_press = m_buffered_button == GestureRecognizer::Button::Right;
    discard_buffered_press_and_suppress_release();
    if (was_buffering_right_press)
        suppress_next_mouse_context_menu();

    auto should_cancel_page_press = cancel_forwarded_press && m_forwarded_left_press;
    m_forwarded_left_press = false;
    m_combined_right_tracking = false;
    m_combined_right_claimed = false;
    m_combined_right_link.clear();
    if (should_cancel_page_press) {
        m_swallow_left_release = true;
        return invoke_cancel_page_press();
    }
    return true;
}

void GestureInputFilter::on_timeout()
{
    clear_trail();
    m_recognizer.cancel(GestureRecognizer::CancelReason::Timeout, monotonic_time_ms());
    if (m_buffered_button == GestureRecognizer::Button::Right) {
        m_swallow_right_release = true;
        suppress_next_mouse_context_menu();
    } else if (m_buffered_button == GestureRecognizer::Button::Left) {
        m_swallow_left_release = true;
    }
    m_buffered_press.reset();
    m_buffered_button.clear();
    m_buffered_link.clear();
    // A left press used only as a possible rocker remains an ordinary page click on timeout.
    m_forwarded_left_press = false;
}

bool GestureInputFilter::handle_press(QMouseEvent& event)
{
    auto button = button_for(event.button());
    auto point = event.position();
    auto configuration = m_recognizer.configuration();
    auto is_alt_left_gesture = button == GestureRecognizer::Button::Left
        && configuration.enabled && configuration.alt_left_enabled && event.modifiers().testFlag(Qt::AltModifier);
    auto combined_shift_native = button == GestureRecognizer::Button::Right && m_callbacks.is_combined_mode
        && m_callbacks.is_combined_mode() && event.modifiers().testFlag(Qt::ShiftModifier);
    auto qualifies_for_buffer = (button == GestureRecognizer::Button::Right
                                    && !combined_shift_native && configuration.enabled && (configuration.right_button_enabled || configuration.rocker_enabled))
        || is_alt_left_gesture;
    auto link = qualifies_for_buffer ? hovered_link() : Optional<URL::URL> {};
    GestureRecognizer::Result result;
    if (combined_shift_native)
        m_recognizer.cancel(GestureRecognizer::CancelReason::Explicit, monotonic_time_ms());
    else
        result = m_recognizer.press(button, point, monotonic_time_ms(), event.modifiers().testFlag(Qt::AltModifier), link.has_value());

    if (result.command.has_value() || result.consumed) {
        auto combined_right_rocker = m_combined_right_tracking && button == GestureRecognizer::Button::Left;
        auto should_cancel_page_press = m_forwarded_left_press;
        auto command = move(result.command);
        auto command_link = m_buffered_link;
        if (!command_link.has_value())
            command_link = move(link);

        m_buffered_press.reset();
        m_buffered_button.clear();
        m_buffered_link.clear();
        m_timeout_timer.stop();
        m_forwarded_left_press = false;
        m_swallow_left_release = true;
        m_swallow_right_release = true;
        if (combined_right_rocker) {
            m_combined_right_tracking = false;
            m_combined_right_claimed = false;
            m_combined_right_link.clear();
            clear_trail();
        }
        m_recognizer.cancel(GestureRecognizer::CancelReason::Explicit, monotonic_time_ms());
        QPointer<GestureInputFilter> self(this);
        if (combined_right_rocker && self->m_callbacks.on_combined_right_gesture_claim) {
            auto callback = move(self->m_callbacks.on_combined_right_gesture_claim);
            callback();
            if (!self)
                return true;
            self->m_callbacks.on_combined_right_gesture_claim = move(callback);
        }
        if (combined_right_rocker && !self->invoke_cancel_page_press())
            return true;
        if (should_cancel_page_press && !invoke_cancel_page_press())
            return true;
        suppress_next_mouse_context_menu();
        if (command.has_value())
            dispatch_command(command.release_value(), move(command_link));
        return true;
    }

    if (m_buffered_press && m_buffered_button != button) {
        discard_buffered_press_and_suppress_release();
        m_recognizer.cancel(GestureRecognizer::CancelReason::Explicit, monotonic_time_ms());
        m_forwarded_left_press = false;
        return false;
    }

    if (qualifies_for_buffer) {
        // Combined mode lets the press reach the page and the radial controller. The gesture
        // filter observes it until movement crosses the recognizer's configured threshold.
        if (button == GestureRecognizer::Button::Right && m_callbacks.is_combined_mode && m_callbacks.is_combined_mode()) {
            m_combined_right_tracking = true;
            m_combined_right_claimed = false;
            m_combined_right_link = move(link);
            start_trail(event.position());
            return false;
        }
        begin_buffered_press(event, button, move(link));
        return true;
    }

    if (button == GestureRecognizer::Button::Left && configuration.enabled && configuration.rocker_enabled)
        m_forwarded_left_press = true;
    return false;
}

bool GestureInputFilter::handle_move(QMouseEvent& event)
{
    if (m_combined_right_tracking && !m_combined_right_claimed) {
        m_recognizer.move(event.position(), monotonic_time_ms());
        auto sequence = m_recognizer.current_sequence();
        auto gesture_claimed = m_recognizer.has_traveled();
        extend_trail(event.position(), gesture_claimed || !sequence.is_empty());
        if (gesture_claimed) {
            m_combined_right_claimed = true;
            m_swallow_right_release = true;
            suppress_next_mouse_context_menu();
            QPointer<GestureInputFilter> self(this);
            if (self->m_callbacks.on_combined_right_gesture_claim) {
                auto callback = move(self->m_callbacks.on_combined_right_gesture_claim);
                callback();
                if (!self)
                    return true;
                self->m_callbacks.on_combined_right_gesture_claim = move(callback);
            }
            if (!self->invoke_cancel_page_press())
                return true;
            if (!sequence.is_empty())
                if (!self->invoke_progress(sequence.bytes_as_string_view()))
                    return true;
            return true;
        }
        return false;
    }
    if (m_combined_right_tracking && m_combined_right_claimed) {
        m_recognizer.move(event.position(), monotonic_time_ms());
        auto sequence = m_recognizer.current_sequence();
        extend_trail(event.position(), true);
        if (!sequence.is_empty() && !invoke_progress(sequence.bytes_as_string_view()))
            return true;
        return true;
    }
    if (!has_capture_state())
        return false;

    auto result = m_recognizer.move(event.position(), monotonic_time_ms());
    extend_trail(event.position(), result.consumed || !result.recorded_sequence.is_empty() || (m_trail_tracking && !m_buffered_press));
    if (m_buffered_press) {
        if (result.consumed) {
            auto was_right = m_buffered_button == GestureRecognizer::Button::Right;
            discard_buffered_press_and_suppress_release();
            if (was_right)
                suppress_next_mouse_context_menu();
        }
        if (!result.recorded_sequence.is_empty() && !invoke_progress(result.recorded_sequence.bytes_as_string_view()))
            return true;
        return true;
    }

    if (result.consumed && m_forwarded_left_press)
        m_forwarded_left_press = false;
    return false;
}

void GestureInputFilter::replay_click(QMouseEvent& release_event)
{
    auto press_event = move(m_buffered_press);
    QMouseEvent release_copy(release_event.type(), release_event.position(), release_event.scenePosition(), release_event.globalPosition(), release_event.button(), release_event.buttons(), release_event.modifiers(), release_event.pointingDevice());
    release_copy.setTimestamp(release_event.timestamp());
    m_buffered_button.clear();
    m_buffered_link.clear();
    m_swallow_left_release = false;
    m_swallow_right_release = false;
    m_forwarded_left_press = false;
    m_timeout_timer.stop();
    suppress_next_mouse_context_menu();

    auto target = m_target;
    QPointer<GestureInputFilter> self(this);
    if (!target || !press_event)
        return;
    m_replaying = true;
    QCoreApplication::sendEvent(target, press_event.get());
    if (!target || !self)
        return;
    QCoreApplication::sendEvent(target, &release_copy);
    if (!self)
        return;
    self->m_replaying = false;
}

bool GestureInputFilter::handle_release(QMouseEvent& event)
{
    clear_trail();
    auto button = button_for(event.button());
    if (button == GestureRecognizer::Button::Right && m_combined_right_tracking) {
        m_combined_right_tracking = false;
        auto result = m_recognizer.release(button, event.position(), monotonic_time_ms());
        if (m_combined_right_claimed) {
            m_combined_right_claimed = false;
            m_swallow_right_release = false;
            stop_timeout_if_idle();
            if (result.command.has_value())
                dispatch_command(result.command.release_value(), move(m_combined_right_link));
            return true;
        }
        m_combined_right_claimed = false;
        m_combined_right_link.clear();
        return false;
    }
    if (m_buffered_press && m_buffered_button == button) {
        auto result = m_recognizer.release(button, event.position(), monotonic_time_ms());
        if (!result.consumed && !result.command.has_value()) {
            replay_click(event);
            return true;
        }

        auto link = move(m_buffered_link);
        m_buffered_press.reset();
        m_buffered_button.clear();
        m_timeout_timer.stop();
        if (button == GestureRecognizer::Button::Right)
            suppress_next_mouse_context_menu();
        if (button == GestureRecognizer::Button::Left)
            m_swallow_left_release = false;
        if (button == GestureRecognizer::Button::Right)
            m_swallow_right_release = false;
        if (result.command.has_value())
            dispatch_command(result.command.release_value(), move(link));
        return true;
    }

    if (button == GestureRecognizer::Button::Left && m_swallow_left_release) {
        m_swallow_left_release = false;
        stop_timeout_if_idle();
        return true;
    }
    if (button == GestureRecognizer::Button::Right && m_swallow_right_release) {
        m_swallow_right_release = false;
        suppress_next_mouse_context_menu();
        stop_timeout_if_idle();
        return true;
    }

    if (button == GestureRecognizer::Button::Left && m_forwarded_left_press) {
        auto result = m_recognizer.release(button, event.position(), monotonic_time_ms());
        auto should_cancel_page_press = result.consumed || result.command.has_value();
        m_forwarded_left_press = false;
        if (should_cancel_page_press) {
            m_swallow_left_release = true;
            if (!invoke_cancel_page_press())
                return true;
        }
        if (result.command.has_value())
            dispatch_command(result.command.release_value(), {});
        return result.consumed;
    }

    m_recognizer.release(button, event.position(), monotonic_time_ms());
    return false;
}

bool GestureInputFilter::handle_wheel(QWheelEvent& event)
{
    auto delta = event.angleDelta();
    GestureRecognizer::WheelDirection direction;
    if (std::abs(delta.y()) >= std::abs(delta.x())) {
        if (delta.y() == 0)
            return false;
        direction = delta.y() > 0 ? GestureRecognizer::WheelDirection::Up : GestureRecognizer::WheelDirection::Down;
    } else {
        direction = delta.x() > 0 ? GestureRecognizer::WheelDirection::Right : GestureRecognizer::WheelDirection::Left;
    }

    bool right_button_held = event.buttons().testFlag(Qt::RightButton) || m_buffered_button == GestureRecognizer::Button::Right;
    auto result = m_recognizer.wheel(direction, event.modifiers().testFlag(Qt::ControlModifier), right_button_held, monotonic_time_ms(), hovered_link().has_value());
    if (result.command.has_value()) {
        auto link = m_buffered_link;
        if (!link.has_value())
            link = hovered_link();
        if (m_buffered_press)
            discard_buffered_press_and_suppress_release();
        auto should_cancel_page_press = m_forwarded_left_press;
        m_forwarded_left_press = false;
        if (should_cancel_page_press) {
            m_swallow_left_release = true;
            if (!invoke_cancel_page_press())
                return true;
        }
        if (right_button_held) {
            m_swallow_right_release = true;
            suppress_next_mouse_context_menu();
        }
        auto command = result.command.release_value();
        dispatch_command(move(command), move(link));
        return true;
    }

    if (m_buffered_press && result.consumed) {
        discard_buffered_press_and_suppress_release();
        if (right_button_held)
            suppress_next_mouse_context_menu();
    }
    return result.consumed && !result.command.has_value();
}

bool GestureInputFilter::handle_context_menu(QContextMenuEvent& event)
{
    if (event.reason() != QContextMenuEvent::Mouse)
        return false;
    if (has_capture_state())
        return true;
    if (m_ignore_mouse_context_menu && monotonic_time_ms() <= m_ignore_mouse_context_menu_before_ms) {
        m_ignore_mouse_context_menu = false;
        return true;
    }
    m_ignore_mouse_context_menu = false;
    return false;
}

bool GestureInputFilter::eventFilter(QObject* watched, QEvent* event)
{
    auto is_target = watched == m_target.data();
    auto is_window = watched == m_window.data();
    if (!is_target && !is_window)
        return false;

    if (event->type() == QEvent::ContextMenu)
        return handle_context_menu(static_cast<QContextMenuEvent&>(*event));
    if (m_replaying)
        return false;

    if (event->type() == QEvent::FocusOut || event->type() == QEvent::WindowDeactivate || event->type() == QEvent::Hide
        || event->type() == QEvent::Destroy || event->type() == QEvent::UngrabMouse) {
        if (has_capture_state())
            if (!cancel_active_gesture(GestureRecognizer::CancelReason::FocusLoss, true))
                return false;
        return false;
    }

    if (is_target && event->type() == QEvent::KeyPress && static_cast<QKeyEvent&>(*event).key() == Qt::Key_Escape) {
        if (has_capture_state()) {
            if (!cancel_active_gesture(GestureRecognizer::CancelReason::Explicit, true))
                return true;
            return true;
        }
        return false;
    }

    if (is_target && m_callbacks.can_handle && !m_callbacks.can_handle()) {
        auto was_capturing = has_capture_state();
        if (was_capturing)
            if (!cancel_active_gesture(GestureRecognizer::CancelReason::PointerLock, true))
                return true;
        if (was_capturing && event->type() == QEvent::MouseMove)
            return true;
        if (was_capturing && event->type() == QEvent::MouseButtonRelease)
            return handle_release(static_cast<QMouseEvent&>(*event));
        return false;
    }

    if (!is_target)
        return false;
    switch (event->type()) {
    case QEvent::MouseButtonPress:
    case QEvent::MouseButtonDblClick:
        return handle_press(static_cast<QMouseEvent&>(*event));
    case QEvent::MouseMove:
        return handle_move(static_cast<QMouseEvent&>(*event));
    case QEvent::MouseButtonRelease:
        return handle_release(static_cast<QMouseEvent&>(*event));
    case QEvent::Wheel:
        return handle_wheel(static_cast<QWheelEvent&>(*event));
    default:
        return false;
    }
}

}
