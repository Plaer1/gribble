/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <UI/Qt/GestureInputFilter.h>
#include <UI/Qt/OpenClankAccents.h>

#include <QContextMenuEvent>
#include <QCoreApplication>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>
#include <QPaintEvent>
#include <QRandomGenerator>
#include <QRasterWindow>
#include <QWheelEvent>
#include <QWidget>

#include <AK/StdLibExtras.h>

#include <cmath>

namespace Ladybird {

namespace {

constexpr int maximum_trail_points = 2048;
constexpr int segments_per_chunk = 64;

static bool is_new_point(QPointF point, QPointF previous)
{
    return point != previous && std::isfinite(point.x()) && std::isfinite(point.y());
}

static void append_pending_point(QPainterPath& path, QPointF point)
{
    if (!is_new_point(point, path.currentPosition()))
        return;
    if (path.elementCount() >= maximum_trail_points) {
        QPainterPath retained(path.elementAt(maximum_trail_points / 2));
        for (int i = maximum_trail_points / 2 + 1; i < path.elementCount(); ++i)
            retained.lineTo(path.elementAt(i));
        path.swap(retained);
    }
    path.lineTo(point);
}

static QRect ink_bounds(QRectF bounds)
{
    return bounds.normalized().adjusted(-3, -3, 3, 3).toAlignedRect();
}

class GestureTrailOverlay final : public QWidget {
public:
    GestureTrailOverlay(QWidget& target, QPainterPath const& initial, QColor ink)
        : QWidget(&target)
        , m_ink(ink)
    {
        setObjectName("GestureTrailOverlay");
        setAttribute(Qt::WA_TransparentForMouseEvents);
        setAttribute(Qt::WA_NoSystemBackground);
        setAttribute(Qt::WA_TranslucentBackground);
        setFocusPolicy(Qt::NoFocus);
        setGeometry(target.rect());

        // Wayland presents accelerated pages as subsurfaces of the browser window.
        // On Cocoa the page is a layer of the view's NSView. A raster child of the
        // corresponding native parent can composite ink without reading back the page.
        auto platform = QGuiApplication::platformName();
        auto* native_parent = platform == "wayland" ? target.window()->windowHandle()
            : platform == "cocoa"                   ? target.windowHandle()
                                                    : nullptr;
        if (native_parent)
            m_surface = new InkWindow(*this, *native_parent);
        m_chunks.append(QPainterPath(initial.elementAt(0)));
        QRect initial_damage;
        for (int i = 1; i < initial.elementCount(); ++i)
            initial_damage |= add_segment(initial.elementAt(i));
        if (m_surface)
            update_surface(initial_damage);
    }

    ~GestureTrailOverlay() override { delete m_surface.data(); }
    bool uses_native_surface() const { return m_surface; }
    size_t point_count() const { return m_count; }

    void append(QPointF point)
    {
        auto damage = add_segment(point);
        if (damage.isEmpty())
            return;
        if (m_surface)
            update_surface(damage);
        else
            update(damage);
    }

    void dismiss()
    {
        if (m_surface)
            m_surface->hide();
        hide();
    }

private:
    class InkWindow final : public QRasterWindow {
    public:
        InkWindow(GestureTrailOverlay& owner, QWindow& parent)
            : QRasterWindow(&parent)
            , m_owner(owner)
        {
            setObjectName("GribbleGestureTrailSurface");
            setFlags(Qt::SubWindow | Qt::WindowTransparentForInput | Qt::WindowDoesNotAcceptFocus);
            auto format = requestedFormat();
            format.setAlphaBufferSize(8);
            setFormat(format);
        }

    private:
        void paintEvent(QPaintEvent* event) override
        {
            QPainter painter(this);
            painter.setCompositionMode(QPainter::CompositionMode_Source);
            painter.fillRect(event->rect(), Qt::transparent);
            painter.setCompositionMode(QPainter::CompositionMode_SourceOver);
            painter.translate(-m_owner.m_surface_bounds.topLeft());
            m_owner.draw(painter, event->rect().translated(m_owner.m_surface_bounds.topLeft()));
        }

        GestureTrailOverlay& m_owner;
    };

    QRect add_segment(QPointF point)
    {
        auto previous = m_chunks.last().currentPosition();
        if (!is_new_point(point, previous))
            return {};
        auto damage = ink_bounds(QRectF(previous, point));
        if (m_count == maximum_trail_points) {
            constexpr int discard = maximum_trail_points / 2 / segments_per_chunk;
            for (int i = 0; i < discard; ++i)
                damage |= ink_bounds(m_chunks[i].controlPointRect());
            m_chunks.remove(0, discard);
            m_count -= discard * segments_per_chunk;
        }
        if (m_chunks.last().elementCount() == segments_per_chunk + 1)
            m_chunks.append(QPainterPath(previous));
        m_chunks.last().lineTo(point);
        ++m_count;
        return damage.intersected(rect());
    }

    void update_surface(QRect damage)
    {
        if (damage.isEmpty())
            return;
        if (!m_surface_bounds.contains(damage)) {
            // Grow in tiles so a short stroke takes a small backing store and the
            // native window does not resize for each pointer sample.
            constexpr int tile = 128;
            auto bounds = m_surface_bounds.united(damage);
            int x = bounds.x() / tile * tile;
            int y = bounds.y() / tile * tile;
            int right = (bounds.right() / tile + 1) * tile;
            int bottom = (bounds.bottom() / tile + 1) * tile;
            m_surface_bounds = QRect(x, y, right - x, bottom - y).intersected(rect());
            auto origin = m_surface->parent()->mapFromGlobal(parentWidget()->mapToGlobal(m_surface_bounds.topLeft()));
            m_surface->setGeometry(QRect(origin, m_surface_bounds.size()));
            m_surface->show();
            m_surface->update();
        } else {
            m_surface->update(damage.translated(-m_surface_bounds.topLeft()));
        }
    }

    void draw(QPainter& painter, QRect damage)
    {
        painter.setRenderHint(QPainter::Antialiasing);
        QPainterPath visible;
        bool adjacent = false;
        for (auto const& chunk : m_chunks) {
            if (!damage.intersects(ink_bounds(chunk.controlPointRect()))) {
                adjacent = false;
                continue;
            }
            if (visible.isEmpty())
                visible = chunk;
            else if (adjacent)
                visible.connectPath(chunk);
            else
                visible.addPath(chunk);
            adjacent = true;
        }
        painter.strokePath(visible, QPen(QColor(20, 22, 26, 175), 5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
        painter.strokePath(visible, QPen(m_ink, 3.5, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
    }

    void paintEvent(QPaintEvent* event) override
    {
        QPainter painter(this);
        draw(painter, event->rect());
    }

    QColor const m_ink;
    QVector<QPainterPath> m_chunks;
    int m_count { 1 };
    QPointer<InkWindow> m_surface;
    QRect m_surface_bounds;
};

}

void GestureInputFilter::start_trail(QPointF point)
{
    m_pending_trail = QPainterPath(point);
    m_trail_tracking = true;
}

void GestureInputFilter::extend_trail(QPointF point, bool gesture_recognized)
{
    if (!m_trail_tracking || !m_target)
        return;
    if (auto* overlay = static_cast<GestureTrailOverlay*>(m_trail_overlay.data())) {
        overlay->append(point);
        return;
    }
    append_pending_point(m_pending_trail, point);
    if (gesture_recognized) {
        constexpr int accent_count = static_cast<int>(open_clank_accents.size());
        auto& random = *QRandomGenerator::global();
        m_trail_accent_index = m_trail_accent_index < 0 ? random.bounded(accent_count)
                                                       : (m_trail_accent_index + 1 + random.bounded(accent_count - 1)) % accent_count;
        auto* overlay = new GestureTrailOverlay(*m_target, m_pending_trail, QColor::fromRgb(open_clank_accents[m_trail_accent_index]));
        m_trail_overlay = overlay;
        m_pending_trail = {};
        if (!overlay->uses_native_surface()) {
            if (m_callbacks.on_widget_trail)
                m_callbacks.on_widget_trail(*overlay, true);
            overlay->show();
            overlay->raise();
        }
    }
}

size_t GestureInputFilter::trail_point_count_for_testing() const
{
    if (auto* overlay = static_cast<GestureTrailOverlay*>(m_trail_overlay.data()))
        return overlay->point_count();
    return m_trail_tracking ? m_pending_trail.elementCount() : 0;
}

void GestureInputFilter::clear_trail()
{
    m_trail_tracking = false;
    m_pending_trail = {};
    if (auto* overlay = static_cast<GestureTrailOverlay*>(m_trail_overlay.data())) {
        m_trail_overlay.clear();
        if (!overlay->uses_native_surface() && m_callbacks.on_widget_trail)
            m_callbacks.on_widget_trail(*overlay, false);
        overlay->dismiss();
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
    m_hover_idle_timer.setSingleShot(true);
    m_hover_idle_timer.setInterval(700);
    QObject::connect(&m_hover_idle_timer, &QTimer::timeout, this, [this] { finish_hover_stroke(); });
    target.installEventFilter(this);
    if (auto* window = target.window(); window != &target) {
        m_window = window;
        window->installEventFilter(this);
    }
}

GestureInputFilter::~GestureInputFilter()
{
    delete m_trail_overlay.data();
}

void GestureInputFilter::cancel()
{
    if (has_capture_state())
        cancel_active_gesture(GestureRecognizer::CancelReason::Explicit, true);
}

void GestureInputFilter::pointer_locked()
{
    // The press that requested lock belongs to the page. Neither cancel
    // that press nor swallow the release or the first relative movement.
    if (has_capture_state())
        cancel_active_gesture(GestureRecognizer::CancelReason::PointerLock, false);
    m_swallow_left_release = false;
    m_swallow_right_release = false;
    m_ignore_mouse_context_menu = false;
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
    if (m_box_select_active) {
        m_box_select_active = false;
        if (m_callbacks.on_box_select_end)
            m_callbacks.on_box_select_end();
    }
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
    return m_hover_last_point.has_value() || m_box_select_active || m_buffered_press || m_swallow_left_release || m_swallow_right_release || m_forwarded_left_press || m_combined_right_tracking;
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
    discard_hover_stroke();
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
    if (m_box_select_active) {
        m_box_select_active = false;
        if (m_callbacks.on_box_select_end)
            m_callbacks.on_box_select_end();
    }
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
    discard_hover_stroke();
    auto button = button_for(event.button());
    auto point = event.position();
    auto configuration = m_recognizer.configuration();
    if (button == GestureRecognizer::Button::Left)
        m_swallow_left_release = false;
    if (button == GestureRecognizer::Button::Right) {
        m_swallow_right_release = false;
        m_ignore_mouse_context_menu = false;
    }
    // Left+right chord is box select the moment the second button goes down. No
    // rocker command, gesture travel, or buffered-press delay.
    if (m_callbacks.on_box_select_start && !m_box_select_active
        && (button == GestureRecognizer::Button::Left || button == GestureRecognizer::Button::Right)
        && event.buttons().testFlags(Qt::LeftButton | Qt::RightButton)) {
        m_box_select_active = true;
        m_forwarded_left_press = false;
        m_swallow_left_release = true;
        m_swallow_right_release = true;
        m_buffered_press.reset();
        m_buffered_button.clear();
        m_buffered_link.clear();
        m_timeout_timer.stop();
        m_combined_right_tracking = false;
        m_combined_right_claimed = false;
        m_combined_right_link.clear();
        clear_trail();
        m_recognizer.cancel(GestureRecognizer::CancelReason::Explicit, monotonic_time_ms());
        suppress_next_mouse_context_menu();
        if (!invoke_cancel_page_press())
            return true;
        m_callbacks.on_box_select_start(event.position());
        return true;
    }
    auto alt_held = option_held(event.modifiers());
    auto is_alt_left_gesture = button == GestureRecognizer::Button::Left
        && configuration.enabled && configuration.alt_left_enabled && alt_held;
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
        result = m_recognizer.press(button, point, monotonic_time_ms(), alt_held, link.has_value());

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
        if (combined_right_rocker && self->m_callbacks.on_box_select_start) {
            // Left+right hold is box select, not the rocker Back/Forward command.
            if (self->m_callbacks.on_combined_right_gesture_claim) {
                auto callback = move(self->m_callbacks.on_combined_right_gesture_claim);
                callback();
                if (!self)
                    return true;
                self->m_callbacks.on_combined_right_gesture_claim = move(callback);
            }
            if (!self->invoke_cancel_page_press())
                return true;
            self->m_box_select_active = true;
            suppress_next_mouse_context_menu();
            self->m_callbacks.on_box_select_start(event.position());
            return true;
        }
        if (combined_right_rocker) {
            if (self->m_callbacks.on_combined_right_gesture_claim) {
                auto callback = move(self->m_callbacks.on_combined_right_gesture_claim);
                callback();
                if (!self)
                    return true;
                self->m_callbacks.on_combined_right_gesture_claim = move(callback);
            }
            if (!self->invoke_cancel_page_press())
                return true;
        }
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
        // Let the radial controller time the hold. It defers page delivery until a tap or hold wins.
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

bool GestureInputFilter::option_held(Qt::KeyboardModifiers modifiers) const
{
    if (modifiers.testFlag(Qt::AltModifier))
        return true;
    // Cocoa can omit Option from mouse events. Qt's current flags and HID state
    // allow those events through without changing modifier handling on other platforms.
    return m_callbacks.native_option_held
        && (QGuiApplication::queryKeyboardModifiers().testFlag(Qt::AltModifier) || m_callbacks.native_option_held());
}

void GestureInputFilter::finish_hover_stroke()
{
    auto point = AK::exchange(m_hover_last_point, {});
    if (!point.has_value())
        return;
    m_hover_idle_timer.stop();
    auto link = AK::exchange(m_hover_link, {});
    auto result = m_recognizer.release(GestureRecognizer::Button::Left, *point, monotonic_time_ms());
    clear_trail();
    if (result.command.has_value())
        dispatch_command(result.command.release_value(), move(link));
}

void GestureInputFilter::discard_hover_stroke()
{
    if (!m_hover_last_point.has_value())
        return;
    m_hover_idle_timer.stop();
    m_hover_last_point.clear();
    m_hover_link.clear();
    m_recognizer.cancel(GestureRecognizer::CancelReason::Explicit, monotonic_time_ms());
    clear_trail();
}

bool GestureInputFilter::handle_move(QMouseEvent& event)
{
    if (m_callbacks.native_option_held && event.buttons() == Qt::NoButton) {
        auto const& configuration = m_recognizer.configuration();
        if (!configuration.enabled || !configuration.alt_left_enabled || !option_held(event.modifiers())) {
            if (m_hover_last_point.has_value()) {
                finish_hover_stroke();
                return false;
            }
        } else if (m_hover_last_point.has_value() || !has_capture_state()) {
            auto point = event.position();
            if (!m_hover_last_point.has_value()) {
                m_hover_link = hovered_link();
                start_trail(point);
                m_recognizer.press(GestureRecognizer::Button::Left, point, monotonic_time_ms(), true, m_hover_link.has_value());
            } else {
                auto result = m_recognizer.move(point, monotonic_time_ms());
                extend_trail(point, m_recognizer.has_traveled() || result.consumed);
            }
            m_hover_last_point = point;
            m_hover_idle_timer.start();
            return false;
        }
    } else {
        discard_hover_stroke();
    }

    if (m_box_select_active) {
        if (m_callbacks.on_box_select_move)
            m_callbacks.on_box_select_move(event.position());
        return true;
    }
    auto previous_directions = m_recognizer.direction_count();
    if (m_combined_right_tracking && !m_combined_right_claimed) {
        m_recognizer.move(event.position(), monotonic_time_ms());
        auto gesture_claimed = m_recognizer.has_traveled();
        extend_trail(event.position(), gesture_claimed);
        if (gesture_claimed) {
            auto sequence = m_callbacks.on_progress ? m_recognizer.current_sequence() : String {};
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
                self->invoke_progress(sequence);
            return true;
        }
        return false;
    }
    if (m_combined_right_tracking && m_combined_right_claimed) {
        m_recognizer.move(event.position(), monotonic_time_ms());
        extend_trail(event.position(), true);
        if (m_callbacks.on_progress && m_recognizer.direction_count() > previous_directions)
            invoke_progress(m_recognizer.current_sequence());
        return true;
    }
    if (!has_capture_state())
        return false;

    auto result = m_recognizer.move(event.position(), monotonic_time_ms());
    extend_trail(event.position(), m_recognizer.has_traveled() || result.consumed || !result.recorded_sequence.is_empty() || (m_trail_tracking && !m_buffered_press));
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

    if (m_swallow_left_release || m_swallow_right_release)
        return true;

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
    if (m_box_select_active) {
        if (button != GestureRecognizer::Button::Left && button != GestureRecognizer::Button::Right)
            return true;
        // Ending the chord must leave the page with no held button, or the next
        // left-drag looks like a stuck text selection.
        m_box_select_active = false;
        m_forwarded_left_press = false;
        m_swallow_left_release = event.buttons().testFlag(Qt::LeftButton);
        m_swallow_right_release = event.buttons().testFlag(Qt::RightButton);
        m_buffered_press.reset();
        m_timeout_timer.stop();
        if (m_callbacks.on_box_select_end)
            m_callbacks.on_box_select_end();
        m_recognizer.cancel(GestureRecognizer::CancelReason::Explicit, monotonic_time_ms());
        (void)invoke_cancel_page_press();
        return true;
    }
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

    if (event->type() == QEvent::KeyRelease && m_hover_last_point.has_value()
        && static_cast<QKeyEvent&>(*event).key() == Qt::Key_Alt && !m_callbacks.native_option_held()) {
        finish_hover_stroke();
        return false;
    }
    if (is_target && event->type() == QEvent::MouseMove && !has_capture_state()
        && (!m_callbacks.native_option_held || static_cast<QMouseEvent&>(*event).buttons() != Qt::NoButton
            || !m_recognizer.configuration().enabled || !m_recognizer.configuration().alt_left_enabled
            || !option_held(static_cast<QMouseEvent&>(*event).modifiers())))
        return false;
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
        discard_hover_stroke();
        return handle_wheel(static_cast<QWheelEvent&>(*event));
    default:
        return false;
    }
}

}
