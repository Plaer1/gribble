/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Vector.h>
#include <AK/Function.h>
#include <AK/NumericLimits.h>
#include <LibMain/Main.h>
#include <LibURL/Parser.h>
#include <LibWebCommon/Interaction/GestureConfiguration.h>
#include <UI/Qt/Application.h>
#include <UI/Qt/BrowserWindow.h>
#include <UI/Qt/ChromeStyle.h>
#include <UI/Qt/StringUtils.h>
#include <UI/Qt/SystemAppearance.h>
#include <UI/Qt/Tab.h>

#include <QApplication>
#include <QElapsedTimer>
#include <QGuiApplication>
#include <QKeyEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QPointer>
#include <QTimer>
#include <QWheelEvent>
#include <QWindow>

#include <array>
#include <cstdio>

namespace Ladybird {

static void fail_fixture(StringView reason)
{
    warnln("BrowserWindow gesture fixture failed: {}", reason);
    QCoreApplication::exit(1);
}

static bool tab_has_url(Tab const& tab, StringView url)
{
    return tab.is_loaded() && !tab.is_loading() && tab.url().serialize() == url;
}

static void send_mouse(QWidget& widget, QEvent::Type type, QPointF position, Qt::MouseButton button, Qt::MouseButtons buttons)
{
    auto global_position = QPointF(widget.mapToGlobal(position.toPoint()));
    QMouseEvent event(type, position, global_position, button, buttons, Qt::NoModifier);
    QApplication::sendEvent(&widget, &event);
}

static QMenu* page_context_menu()
{
    auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
    if (!menu)
        return nullptr;
    bool has_page_url_action = false;
    for (auto* action : menu->actions()) {
        if (action->text() == "Copy Page URL")
            has_page_url_action = true;
    }
    return has_page_url_action ? menu : nullptr;
}

static void send_plain_right_click(QWidget& view)
{
    QPointF const position { 180, 160 };
    send_mouse(view, QEvent::MouseButtonPress, position, Qt::RightButton, Qt::RightButton);
    send_mouse(view, QEvent::MouseButtonRelease, position, Qt::RightButton, Qt::NoButton);
}

static void send_right_stroke(QWidget& view, QPointF start, QPointF finish)
{
    send_mouse(view, QEvent::MouseButtonPress, start, Qt::RightButton, Qt::RightButton);
    send_mouse(view, QEvent::MouseMove, finish, Qt::NoButton, Qt::RightButton);
    send_mouse(view, QEvent::MouseButtonRelease, finish, Qt::RightButton, Qt::NoButton);
}

static void send_right_path(QWidget& view, Vector<QPointF> const& path)
{
    VERIFY(path.size() >= 2);
    auto const& start = path.first();
    send_mouse(view, QEvent::MouseButtonPress, start, Qt::RightButton, Qt::RightButton);
    for (size_t i = 1; i < path.size(); ++i)
        send_mouse(view, QEvent::MouseMove, path[i], Qt::NoButton, Qt::RightButton);
    send_mouse(view, QEvent::MouseButtonRelease, path.last(), Qt::RightButton, Qt::NoButton);
}

static void move_pointer(QWidget& view, QPointF position)
{
    send_mouse(view, QEvent::MouseMove, position, Qt::NoButton, Qt::NoButton);
}

static void request_native_pointer_action(StringView action, QWidget& view, QPoint start, Optional<QPoint> end = {})
{
    auto global_start = view.mapToGlobal(start);
    std::fprintf(stdout, "GESTURE_POINTER_REQUEST %.*s %d %d", static_cast<int>(action.length()), action.characters_without_null_termination(), global_start.x(), global_start.y());
    if (end.has_value()) {
        auto global_end = view.mapToGlobal(end.value());
        std::fprintf(stdout, " %d %d", global_end.x(), global_end.y());
    }
    std::fputc('\n', stdout);
    std::fflush(stdout);
}

class NativePointerEventRecorder final : public QObject {
public:
    void set_target(QWidget* target) { m_target = target; }
    void clear()
    {
        m_event_count = 0;
        m_overflow_count = 0;
        m_wheel_count = 0;
        m_wheel_next = 0;
        m_wheel_overflow_count = 0;
        m_key_count = 0;
        m_key_next = 0;
        m_key_overflow_count = 0;
        m_capture_all = true;
    }

    bool saw_target_mouse_move(QPoint global_position) const
    {
        for (size_t index = 0; index < m_event_count; ++index) {
            auto const& event = m_events[index];
            if (event.within_target && event.type == QEvent::MouseMove && event.global_x == global_position.x() && event.global_y == global_position.y())
                return true;
        }
        return false;
    }

    bool saw_target_button_release(QPoint global_position, Qt::MouseButton button, Qt::MouseButtons buttons) const
    {
        for (size_t index = 0; index < m_event_count; ++index) {
            auto const& event = m_events[index];
            if (event.within_target && event.type == QEvent::MouseButtonRelease && event.button == static_cast<int>(button)
                && event.buttons == static_cast<int>(buttons) && event.global_x == global_position.x() && event.global_y == global_position.y())
                return true;
        }
        return false;
    }

    void dump() const
    {
        std::fprintf(stderr, "gesture-fixture native mouse events=%zu overflow=%zu wheel_events=%zu wheel_overflow=%zu key_events=%zu key_overflow=%zu\n",
            m_event_count, m_overflow_count, m_wheel_count, m_wheel_overflow_count, m_key_count, m_key_overflow_count);
        for (size_t index = 0; index < m_event_count; ++index) {
            auto const& event = m_events[index];
            std::fprintf(stderr, "gesture-fixture native-mouse[%zu] receiver=%s object=%s within_view=%d type=%d button=%d buttons=%d pos=%d,%d global=%d,%d timestamp=%llu spontaneous=%d\n",
                index, event.receiver_class.constData(), event.object_name.constData(), event.within_target, event.type, event.button, event.buttons, event.x, event.y, event.global_x, event.global_y,
                static_cast<unsigned long long>(event.timestamp), event.spontaneous);
        }
        dump_input_ring("wheel"sv, m_wheel_events, m_wheel_count, m_wheel_next);
        dump_input_ring("key"sv, m_key_events, m_key_count, m_key_next);
        std::fflush(stderr);
    }

private:
    struct RecordedEvent {
        int type;
        int button;
        int buttons;
        int x;
        int y;
        int global_x;
        int global_y;
        unsigned long long timestamp;
        int key;
        int modifiers;
        int angle_x;
        int angle_y;
        int pixel_x;
        int pixel_y;
        int phase;
        int source;
        bool within_target;
        bool near_target;
        bool spontaneous;
        QByteArray receiver_class;
        QByteArray object_name;
    };

    template<size_t Capacity>
    static void dump_input_ring(StringView label, std::array<RecordedEvent, Capacity> const& events, size_t count, size_t next)
    {
        auto first = count == events.size() ? next : 0;
        for (size_t index = 0; index < count; ++index) {
            auto const& event = events[(first + index) % events.size()];
            std::fprintf(stderr, "gesture-fixture native-%.*s[%zu] receiver=%s object=%s within_view=%d near_view=%d type=%d key=%d modifiers=%d angle=%d,%d pixel=%d,%d phase=%d source=%d pos=%d,%d global=%d,%d timestamp=%llu spontaneous=%d\n",
                static_cast<int>(label.length()), label.characters_without_null_termination(), index, event.receiver_class.constData(), event.object_name.constData(), event.within_target,
                event.near_target, event.type, event.key, event.modifiers, event.angle_x, event.angle_y, event.pixel_x, event.pixel_y, event.phase, event.source, event.x, event.y,
                event.global_x, event.global_y, static_cast<unsigned long long>(event.timestamp), event.spontaneous);
        }
    }

    template<size_t Capacity>
    static void append_input_ring(RecordedEvent event, std::array<RecordedEvent, Capacity>& events, size_t& count, size_t& next, size_t& overflow)
    {
        events[next] = move(event);
        next = (next + 1) % events.size();
        if (count < events.size())
            ++count;
        else if (overflow < NumericLimits<size_t>::max())
            ++overflow;
    }

    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (!m_capture_all || !event)
            return false;

        auto type = event->type();
        bool is_mouse = type == QEvent::MouseButtonPress || type == QEvent::MouseButtonRelease
            || type == QEvent::MouseButtonDblClick || type == QEvent::MouseMove;
        bool is_wheel = type == QEvent::Wheel;
        bool is_key = type == QEvent::KeyPress || type == QEvent::KeyRelease;
        if (!is_mouse && !is_wheel && !is_key)
            return false;

        auto* widget = qobject_cast<QWidget*>(watched);
        RecordedEvent recorded {
            .type = static_cast<int>(type),
            .button = 0,
            .buttons = 0,
            .x = 0,
            .y = 0,
            .global_x = 0,
            .global_y = 0,
            .timestamp = 0,
            .key = 0,
            .modifiers = 0,
            .angle_x = 0,
            .angle_y = 0,
            .pixel_x = 0,
            .pixel_y = 0,
            .phase = 0,
            .source = 0,
            .within_target = widget && m_target && (widget == m_target || m_target->isAncestorOf(widget)),
            .near_target = false,
            .spontaneous = event->spontaneous(),
            .receiver_class = watched->metaObject()->className(),
            .object_name = watched->objectName().toUtf8().left(96),
        };

        if (is_mouse) {
            auto const& mouse_event = static_cast<QMouseEvent const&>(*event);
            recorded.button = static_cast<int>(mouse_event.button());
            recorded.buttons = static_cast<int>(mouse_event.buttons());
            recorded.x = static_cast<int>(mouse_event.position().x());
            recorded.y = static_cast<int>(mouse_event.position().y());
            recorded.global_x = static_cast<int>(mouse_event.globalPosition().x());
            recorded.global_y = static_cast<int>(mouse_event.globalPosition().y());
            recorded.timestamp = static_cast<unsigned long long>(mouse_event.timestamp());
        } else if (is_wheel) {
            auto const& wheel_event = static_cast<QWheelEvent const&>(*event);
            recorded.modifiers = static_cast<int>(wheel_event.modifiers());
            recorded.angle_x = wheel_event.angleDelta().x();
            recorded.angle_y = wheel_event.angleDelta().y();
            recorded.pixel_x = wheel_event.pixelDelta().x();
            recorded.pixel_y = wheel_event.pixelDelta().y();
            recorded.phase = static_cast<int>(wheel_event.phase());
            recorded.source = static_cast<int>(wheel_event.source());
            recorded.x = static_cast<int>(wheel_event.position().x());
            recorded.y = static_cast<int>(wheel_event.position().y());
            recorded.global_x = static_cast<int>(wheel_event.globalPosition().x());
            recorded.global_y = static_cast<int>(wheel_event.globalPosition().y());
            recorded.timestamp = static_cast<unsigned long long>(wheel_event.timestamp());
        } else {
            auto const& key_event = static_cast<QKeyEvent const&>(*event);
            recorded.key = key_event.key();
            recorded.modifiers = static_cast<int>(key_event.modifiers());
            recorded.timestamp = static_cast<unsigned long long>(key_event.timestamp());
        }

        if (m_target && (is_mouse || is_wheel))
            recorded.near_target = m_target->rect().contains(m_target->mapFromGlobal(QPoint { recorded.global_x, recorded.global_y }));

        if (is_mouse) {
            if (m_event_count == m_events.size()) {
                if (m_overflow_count < NumericLimits<size_t>::max())
                    ++m_overflow_count;
            } else {
                m_events[m_event_count++] = move(recorded);
            }
        } else if (is_wheel) {
            append_input_ring(move(recorded), m_wheel_events, m_wheel_count, m_wheel_next, m_wheel_overflow_count);
        } else {
            append_input_ring(move(recorded), m_key_events, m_key_count, m_key_next, m_key_overflow_count);
        }
        return false;
    }

    QPointer<QWidget> m_target;
    std::array<RecordedEvent, 32> m_events {};
    std::array<RecordedEvent, 8> m_wheel_events {};
    std::array<RecordedEvent, 8> m_key_events {};
    size_t m_event_count { 0 };
    size_t m_overflow_count { 0 };
    size_t m_wheel_count { 0 };
    size_t m_wheel_next { 0 };
    size_t m_wheel_overflow_count { 0 };
    size_t m_key_count { 0 };
    size_t m_key_next { 0 };
    size_t m_key_overflow_count { 0 };
    bool m_capture_all { false };
};

static void dump_native_input_state(StringView label, QWidget& view)
{
    auto* popup = QApplication::activePopupWidget();
    auto* grabber = QWidget::mouseGrabber();
    auto* active_window = QApplication::activeWindow();
    auto* focus_window = QGuiApplication::focusWindow();
    auto view_origin = view.mapToGlobal(QPoint { 0, 0 });
    auto focus_window_origin = focus_window ? focus_window->mapToGlobal(QPoint { 0, 0 }) : QPoint {};
    std::fprintf(stderr, "gesture-fixture native-state %.*s popup=%p popup_class=%s popup_visible=%d mouse_grabber=%p grabber_class=%s active_window=%p active_class=%s focus_window=%p focus_class=%s focus_exposed=%d focus_window_origin=%d,%d focus_window_size=%d,%d view=%p view_origin=%d,%d view_size=%d,%d view_visible=%d view_focus=%d\n",
        static_cast<int>(label.length()), label.characters_without_null_termination(), static_cast<void*>(popup),
        popup ? popup->metaObject()->className() : "none", popup && popup->isVisible(), static_cast<void*>(grabber),
        grabber ? grabber->metaObject()->className() : "none", static_cast<void*>(active_window),
        active_window ? active_window->metaObject()->className() : "none", static_cast<void*>(focus_window),
        focus_window ? focus_window->metaObject()->className() : "none", focus_window && focus_window->isExposed(),
        focus_window_origin.x(), focus_window_origin.y(), focus_window ? focus_window->width() : 0, focus_window ? focus_window->height() : 0,
        static_cast<void*>(&view), view_origin.x(), view_origin.y(), view.width(), view.height(), view.isVisible(), view.hasFocus());
    std::fflush(stderr);
}

static void send_left_then_right_rocker(QWidget& view)
{
    QPointF const position { 120, 120 };
    send_mouse(view, QEvent::MouseButtonPress, position, Qt::LeftButton, Qt::LeftButton);
    send_mouse(view, QEvent::MouseButtonPress, position, Qt::RightButton, Qt::LeftButton | Qt::RightButton);
    send_mouse(view, QEvent::MouseButtonRelease, position, Qt::LeftButton, Qt::RightButton);
    send_mouse(view, QEvent::MouseButtonRelease, position, Qt::RightButton, Qt::NoButton);
}

static void send_right_then_left_rocker(QWidget& view)
{
    QPointF const position { 120, 120 };
    send_mouse(view, QEvent::MouseButtonPress, position, Qt::RightButton, Qt::RightButton);
    send_mouse(view, QEvent::MouseButtonPress, position, Qt::LeftButton, Qt::LeftButton | Qt::RightButton);
    send_mouse(view, QEvent::MouseButtonRelease, position, Qt::RightButton, Qt::LeftButton);
    send_mouse(view, QEvent::MouseButtonRelease, position, Qt::LeftButton, Qt::NoButton);
}

}

ErrorOr<int> ladybird_main(Main::Arguments arguments)
{
    QCoreApplication::setAttribute(Qt::AA_DontCreateNativeWidgetSiblings);
    auto application = TRY(Ladybird::Application::create(arguments));
    std::fprintf(stderr, "gesture-fixture stage application-ready\n");
    std::fflush(stderr);

    auto first_url_text = ak_string_from_qstring(qEnvironmentVariable("LADYBIRD_GESTURE_FIRST_URL"));
    auto second_url_text = ak_string_from_qstring(qEnvironmentVariable("LADYBIRD_GESTURE_SECOND_URL"));
    auto background_link_url_text = ak_string_from_qstring(qEnvironmentVariable("LADYBIRD_GESTURE_BACKGROUND_LINK_URL"));
    auto foreground_link_url_text = ak_string_from_qstring(qEnvironmentVariable("LADYBIRD_GESTURE_FOREGROUND_LINK_URL"));
    auto first_url = URL::Parser::basic_parse(first_url_text.bytes_as_string_view());
    auto second_url = URL::Parser::basic_parse(second_url_text.bytes_as_string_view());
    auto background_link_url = URL::Parser::basic_parse(background_link_url_text.bytes_as_string_view());
    auto foreground_link_url = URL::Parser::basic_parse(foreground_link_url_text.bytes_as_string_view());
    if (!first_url.has_value() || !second_url.has_value() || !background_link_url.has_value() || !foreground_link_url.has_value()
        || first_url->scheme() != "http"sv || second_url->scheme() != "http"sv
        || background_link_url->scheme() != "http"sv || foreground_link_url->scheme() != "http"sv)
        return Error::from_string_literal("Gesture fixture requires local HTTP history and link URLs");

    auto gesture_configuration = Web::Interaction::GestureConfiguration {};
    gesture_configuration.bindings.clear();
    gesture_configuration.bindings.append({ Web::Interaction::GestureTrigger::Stroke, "L"_string, false, "COMMAND_PAGE_BACK"_string });
    gesture_configuration.bindings.append({ Web::Interaction::GestureTrigger::Stroke, "D"_string, false, "COMMAND_NEW_TAB"_string });
    gesture_configuration.bindings.append({ Web::Interaction::GestureTrigger::Stroke, "D"_string, true, "COMMAND_NEW_TAB_LINK"_string });
    gesture_configuration.bindings.append({ Web::Interaction::GestureTrigger::Stroke, "DU"_string, true, "COMMAND_NEW_BACKGROUND_TAB_LINK"_string });
    gesture_configuration.bindings.append({ Web::Interaction::GestureTrigger::Rocker, "RL"_string, false, "COMMAND_PAGE_BACK"_string });
    gesture_configuration.bindings.append({ Web::Interaction::GestureTrigger::Rocker, "LR"_string, false, "COMMAND_PAGE_FORWARD"_string });
    std::fprintf(stderr, "gesture-fixture stage settings-write-before\n");
    std::fflush(stderr);
    TRY(Ladybird::Application::settings().set_gesture_settings(move(gesture_configuration)));
    std::fprintf(stderr, "gesture-fixture stage settings-write-after\n");
    std::fflush(stderr);

    Ladybird::ChromeStyle::install_application_style();
    Ladybird::SystemAppearance::the().apply_interface_theme(Ladybird::Application::settings().appearance().interface_theme);

    Vector<URL::URL> initial_urls;
    initial_urls.append(first_url.release_value());
    std::fprintf(stderr, "gesture-fixture stage new-window-before\n");
    std::fflush(stderr);
    auto& window = application->new_window(initial_urls, {}, Ladybird::BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::No, {}, Ladybird::ShowWindow::Yes);
    std::fprintf(stderr, "gesture-fixture stage new-window-after\n");
    std::fflush(stderr);
    bool const use_native_pointer = qEnvironmentVariable("LADYBIRD_GESTURE_NATIVE_POINTER") == QStringLiteral("1");
    if (use_native_pointer) {
        window.resize(1100, 760);
        window.move(40, 40);
        window.show();
        window.raise();
        window.activateWindow();
    }

    auto* operation_timer = new QTimer(&window);
    operation_timer->setInterval(20);
    auto* timeout_timer = new QTimer(&window);
    timeout_timer->setSingleShot(true);
    timeout_timer->start(60000);

    enum class Phase {
        LoadFirst,
        LoadSecond,
        ContextMenu,
        BackStroke,
        ReverseRocker,
        RestoreForwardRocker,
        NativeWaitContextMenu,
        NativeWaitBackHover,
        NativeWaitBack,
        NativeWaitCtrlWheelZoom,
        NativeWaitCtrlWheelReset,
        NativeWaitCancelledRelease,
        ForwardRocker,
        HoverBackgroundLink,
        WaitBackgroundLink,
        HoverForegroundLink,
        WaitForegroundLink,
        NativeWaitNewTabHover,
        NewTabStroke,
        Done,
    };
    auto phase = Phase::LoadFirst;
    QElapsedTimer hover_timer;
    QPointer<Ladybird::Tab> original_tab;
    QPointer<Ladybird::Tab> foreground_link_tab;
    Ladybird::NativePointerEventRecorder native_pointer_event_recorder;
    QApplication::instance()->installEventFilter(&native_pointer_event_recorder);
    Optional<URL::URL> fixture_hovered_link;
    Function<void(URL::URL const&)> previous_link_hover;
    bool link_hover_wrapped = false;
    bool native_new_tab_hover_requested = false;
    auto phase_name = [](Phase value) {
        switch (value) {
        case Phase::LoadFirst:
            return "LoadFirst";
        case Phase::LoadSecond:
            return "LoadSecond";
        case Phase::ContextMenu:
            return "ContextMenu";
        case Phase::BackStroke:
            return "BackStroke";
        case Phase::ReverseRocker:
            return "ReverseRocker";
        case Phase::RestoreForwardRocker:
            return "RestoreForwardRocker";
        case Phase::NativeWaitContextMenu:
            return "NativeWaitContextMenu";
        case Phase::NativeWaitBackHover:
            return "NativeWaitBackHover";
        case Phase::NativeWaitBack:
            return "NativeWaitBack";
        case Phase::NativeWaitCtrlWheelZoom:
            return "NativeWaitCtrlWheelZoom";
        case Phase::NativeWaitCtrlWheelReset:
            return "NativeWaitCtrlWheelReset";
        case Phase::NativeWaitCancelledRelease:
            return "NativeWaitCancelledRelease";
        case Phase::ForwardRocker:
            return "ForwardRocker";
        case Phase::HoverBackgroundLink:
            return "HoverBackgroundLink";
        case Phase::WaitBackgroundLink:
            return "WaitBackgroundLink";
        case Phase::HoverForegroundLink:
            return "HoverForegroundLink";
        case Phase::WaitForegroundLink:
            return "WaitForegroundLink";
        case Phase::NativeWaitNewTabHover:
            return "NativeWaitNewTabHover";
        case Phase::NewTabStroke:
            return "NewTabStroke";
        case Phase::Done:
            return "Done";
        }
        return "Unknown";
    };
    auto set_phase = [&](Phase next) {
        std::fprintf(stderr, "gesture-fixture phase %s -> %s\n", phase_name(phase), phase_name(next));
        std::fflush(stderr);
        phase = next;
    };
    auto has_expected_live_hosts = [&](int expected_count) {
        if (window.tab_count() != expected_count)
            return false;
        for (int index = 0; index < expected_count; ++index) {
            if (!window.tab_at(index))
                return false;
        }
        return true;
    };
    auto first_url_view = first_url_text.bytes_as_string_view();
    auto second_url_view = second_url_text.bytes_as_string_view();
    std::fprintf(stderr, "gesture-fixture starting timer first=%.*s second=%.*s\n",
        static_cast<int>(first_url_view.length()), first_url_view.characters_without_null_termination(),
        static_cast<int>(second_url_view.length()), second_url_view.characters_without_null_termination());
    std::fflush(stderr);
    QObject::connect(timeout_timer, &QTimer::timeout, &window, [&] {
        auto* current = window.current_tab();
        auto current_url = current ? current->url().serialize() : "<none>"_string;
        auto current_url_view = current_url.bytes_as_string_view();
        auto ctrl_wheel_zoom = phase == Phase::NativeWaitCtrlWheelZoom && current ? current->view().zoom_level() : -1.0;
        std::fprintf(stderr, "gesture-fixture timeout phase=%s tabs=%d current=%p original=%p active_window=%d current_visible=%d url=%.*s loaded=%d loading=%d view_focus=%d app_active=%d ctrl_wheel_zoom=%.3f\n",
            phase_name(phase), window.tab_count(), static_cast<void*>(current), static_cast<void*>(original_tab),
            window.isActiveWindow(), current && current->isVisible(), static_cast<int>(current_url_view.length()), current_url_view.characters_without_null_termination(),
            current && current->is_loaded(), current && current->is_loading(), current && current->view().hasFocus(),
            current && Ladybird::Application::the().active_tab() == current, ctrl_wheel_zoom);
        std::fflush(stderr);
        if (use_native_pointer)
            native_pointer_event_recorder.dump();
        if (use_native_pointer && current)
            Ladybird::dump_native_input_state("timeout"sv, current->view());
        Ladybird::fail_fixture("timed out waiting for navigation, page context menu, or gesture result"sv);
    });
    QObject::connect(operation_timer, &QTimer::timeout, &window, [&] {
        auto* current = window.current_tab();
        if (!current)
            return;

        switch (phase) {
        case Phase::LoadFirst:
            if (!Ladybird::tab_has_url(*current, first_url_text))
                return;
            std::fprintf(stderr, "gesture-fixture first page ready\n");
            std::fflush(stderr);
            original_tab = current;
            previous_link_hover = move(current->view().on_link_hover);
            link_hover_wrapped = true;
            current->view().on_link_hover = [&](URL::URL const& url) {
                if (previous_link_hover)
                    previous_link_hover(url);
                fixture_hovered_link = url;
            };
            current->navigate(second_url.value());
            set_phase(Phase::LoadSecond);
            return;

        case Phase::LoadSecond:
            if (current != original_tab || !Ladybird::tab_has_url(*current, second_url_text))
                return;
            if (use_native_pointer) {
                current->view().setFocus(Qt::OtherFocusReason);
                native_pointer_event_recorder.set_target(&current->view());
                native_pointer_event_recorder.clear();
                Ladybird::dump_native_input_state("plain-right-click-start"sv, current->view());
                Ladybird::request_native_pointer_action("right-click"sv, current->view(), { 180, 160 });
                set_phase(Phase::NativeWaitContextMenu);
                return;
            }
            std::fprintf(stderr, "gesture-fixture second page ready; sending plain right click\n");
            std::fflush(stderr);
            current->view().setFocus(Qt::OtherFocusReason);
            Ladybird::send_plain_right_click(current->view());
            set_phase(Phase::ContextMenu);
            return;

        case Phase::ContextMenu: {
            auto* menu = Ladybird::page_context_menu();
            if (!menu)
                return;
            std::fprintf(stderr, "gesture-fixture page context menu found\n");
            std::fflush(stderr);
            if (window.current_tab() != original_tab || !Ladybird::tab_has_url(*original_tab, second_url_text)) {
                Ladybird::fail_fixture("plain right-click changed the current page before showing its context menu"sv);
                return;
            }
            menu->close();
            QApplication::processEvents();
            if (use_native_pointer) {
                Ladybird::request_native_pointer_action("back-stroke"sv, original_tab->view(), { 120, 120 }, QPoint { 88, 120 });
                set_phase(Phase::NativeWaitBack);
                return;
            }
            std::fprintf(stderr, "gesture-fixture sending Back stroke\n");
            std::fflush(stderr);
            Ladybird::send_right_stroke(original_tab->view(), { 120, 120 }, { 88, 120 });
            set_phase(Phase::BackStroke);
            return;
        }

        case Phase::BackStroke:
            if (window.current_tab() != original_tab || !Ladybird::tab_has_url(*original_tab, first_url_text))
                return;
            std::fprintf(stderr, "gesture-fixture Back observed; sending Forward rocker\n");
            std::fflush(stderr);
            Ladybird::send_left_then_right_rocker(original_tab->view());
            set_phase(Phase::ForwardRocker);
            return;

        case Phase::ReverseRocker:
            if (window.current_tab() != original_tab || !Ladybird::tab_has_url(*original_tab, first_url_text))
                return;
            if (window.tab_count() != 1 || Ladybird::page_context_menu()) {
                Ladybird::fail_fixture("right-then-left rocker changed tab count or opened a context menu"sv);
                return;
            }
            for (int index = 0; index < window.tab_count(); ++index) {
                if (!window.tab_at(index)) {
                    Ladybird::fail_fixture("right-then-left rocker changed the live host count"sv);
                    return;
                }
            }
            std::fprintf(stderr, "gesture-fixture Back rocker observed; restoring second page with Forward rocker\n");
            std::fflush(stderr);
            if (use_native_pointer)
                Ladybird::request_native_pointer_action("rocker-lr"sv, original_tab->view(), { 120, 120 });
            else
                Ladybird::send_left_then_right_rocker(original_tab->view());
            set_phase(Phase::RestoreForwardRocker);
            return;

        case Phase::RestoreForwardRocker:
            if (window.current_tab() != original_tab || !Ladybird::tab_has_url(*original_tab, second_url_text))
                return;
            if (window.tab_count() != 1 || Ladybird::page_context_menu() || !window.tab_at(0)) {
                Ladybird::fail_fixture("restoring Forward rocker changed tab/host count or opened a context menu"sv);
                return;
            }
            std::fprintf(stderr, "gesture-fixture both rocker directions verified; hovering background link\n");
            std::fflush(stderr);
            fixture_hovered_link.clear();
            if (use_native_pointer)
                Ladybird::request_native_pointer_action("hover"sv, original_tab->view(), { 120, 210 });
            else
                Ladybird::move_pointer(original_tab->view(), { 120, 210 });
            hover_timer.start();
            set_phase(Phase::HoverBackgroundLink);
            return;

        case Phase::NativeWaitContextMenu: {
            auto* menu = Ladybird::page_context_menu();
            if (!menu)
                return;
            if (window.current_tab() != original_tab || !Ladybird::tab_has_url(*original_tab, second_url_text)) {
                Ladybird::fail_fixture("native plain right-click changed the current page before showing its context menu"sv);
                return;
            }
            menu->close();
            QApplication::processEvents();
            native_pointer_event_recorder.clear();
            Ladybird::dump_native_input_state("after-context-menu-close"sv, original_tab->view());
            Ladybird::request_native_pointer_action("hover"sv, original_tab->view(), { 120, 120 });
            set_phase(Phase::NativeWaitBackHover);
            return;
        }

        case Phase::NativeWaitBackHover: {
            auto expected_global = original_tab->view().mapToGlobal(QPoint { 120, 120 });
            if (!native_pointer_event_recorder.saw_target_mouse_move(expected_global))
                return;
            Ladybird::dump_native_input_state("back-hover-ready"sv, original_tab->view());
            native_pointer_event_recorder.clear();
            Ladybird::dump_native_input_state("back-input-start"sv, original_tab->view());
            Ladybird::request_native_pointer_action("back-stroke"sv, original_tab->view(), { 120, 120 }, QPoint { 88, 120 });
            set_phase(Phase::NativeWaitBack);
            return;
        }

        case Phase::NativeWaitBack:
            if (window.current_tab() != original_tab || !Ladybird::tab_has_url(*original_tab, first_url_text))
                return;
            if (window.tab_count() != 1 || Ladybird::page_context_menu()) {
                Ladybird::fail_fixture("native Back stroke changed tab count or left a context menu open"sv);
                return;
            }
            Ladybird::request_native_pointer_action("rocker-lr"sv, original_tab->view(), { 120, 120 });
            set_phase(Phase::ForwardRocker);
            return;

        case Phase::ForwardRocker:
            if (window.current_tab() != original_tab || !Ladybird::tab_has_url(*original_tab, second_url_text))
                return;
            if (window.tab_count() != 1 || Ladybird::page_context_menu() || !window.tab_at(0)) {
                Ladybird::fail_fixture("left-then-right rocker changed tab/host count or opened a context menu"sv);
                return;
            }
            std::fprintf(stderr, "gesture-fixture Forward observed; sending Back rocker\n");
            std::fflush(stderr);
            if (use_native_pointer)
                Ladybird::request_native_pointer_action("rocker-rl"sv, original_tab->view(), { 120, 120 });
            else
                Ladybird::send_right_then_left_rocker(original_tab->view());
            set_phase(Phase::ReverseRocker);
            return;

        case Phase::HoverBackgroundLink: {
            if (use_native_pointer) {
                if (!fixture_hovered_link.has_value() || fixture_hovered_link->serialize() != background_link_url_text)
                    return;
                Ladybird::request_native_pointer_action("right-du"sv, original_tab->view(), { 120, 210 });
            } else {
                if (hover_timer.elapsed() < 200)
                    return;
                Vector<QPointF> path;
                path.append({ 120, 210 });
                path.append({ 120, 242 });
                path.append({ 120, 210 });
                Ladybird::send_right_path(original_tab->view(), path);
            }
            set_phase(Phase::WaitBackgroundLink);
            return;
        }

        case Phase::WaitBackgroundLink: {
            if (Ladybird::page_context_menu()) {
                Ladybird::fail_fixture("background-link gesture opened a page context menu"sv);
                return;
            }
            if (window.current_tab() != original_tab || !Ladybird::tab_has_url(*original_tab, second_url_text) || window.tab_count() != 2)
                return;
            bool found_background_target = false;
            size_t loaded_hosts = 0;
            for (int index = 0; index < window.tab_count(); ++index) {
                auto* tab = window.tab_at(index);
                if (!tab)
                    continue;
                ++loaded_hosts;
                if (tab != original_tab && Ladybird::tab_has_url(*tab, background_link_url_text))
                    found_background_target = true;
            }
            if (!found_background_target)
                return;
            if (loaded_hosts != 2) {
                Ladybird::fail_fixture("background link gesture created an unexpected number of live tab hosts"sv);
                return;
            }
            std::fprintf(stderr, "gesture-fixture background link target loaded without changing the active source tab\n");
            std::fflush(stderr);
            fixture_hovered_link.clear();
            if (use_native_pointer)
                Ladybird::request_native_pointer_action("hover"sv, original_tab->view(), { 120, 120 });
            else
                Ladybird::move_pointer(original_tab->view(), { 120, 120 });
            hover_timer.start();
            set_phase(Phase::HoverForegroundLink);
            return;
        }

        case Phase::HoverForegroundLink:
            if (use_native_pointer) {
                if (!fixture_hovered_link.has_value() || fixture_hovered_link->serialize() != foreground_link_url_text)
                    return;
            } else if (hover_timer.elapsed() < 200) {
                return;
            }
            // The link-specific foreground binding is D (the background-link
            // binding above is DU); keep the press on the foreground anchor.
            if (use_native_pointer)
                Ladybird::request_native_pointer_action("right-stroke"sv, original_tab->view(), { 120, 120 }, QPoint { 120, 152 });
            else
                Ladybird::send_right_stroke(original_tab->view(), { 120, 120 }, { 120, 152 });
            set_phase(Phase::WaitForegroundLink);
            return;

        case Phase::WaitForegroundLink: {
            if (Ladybird::page_context_menu()) {
                Ladybird::fail_fixture("foreground-link gesture opened a page context menu"sv);
                return;
            }
            if (window.tab_count() != 3 || current == original_tab || !Ladybird::tab_has_url(*current, foreground_link_url_text))
                return;
            size_t loaded_hosts = 0;
            for (int index = 0; index < window.tab_count(); ++index) {
                if (window.tab_at(index))
                    ++loaded_hosts;
            }
            if (loaded_hosts != 3) {
                Ladybird::fail_fixture("foreground link gesture created an unexpected number of live tab hosts"sv);
                return;
            }
            foreground_link_tab = current;
            std::fprintf(stderr, "gesture-fixture foreground link target loaded; sending non-link fallback stroke\n");
            std::fflush(stderr);
            if (use_native_pointer) {
                native_pointer_event_recorder.set_target(&current->view());
                native_pointer_event_recorder.clear();
                native_new_tab_hover_requested = false;
                current->view().reset_zoom();
                Ladybird::request_native_pointer_action("ctrl-wheel-up"sv, current->view(), { 400, 400 });
                set_phase(Phase::NativeWaitCtrlWheelZoom);
                return;
            }
            Ladybird::send_right_stroke(current->view(), { 400, 400 }, { 400, 432 });
            set_phase(Phase::NewTabStroke);
            return;
        }

        case Phase::NativeWaitCtrlWheelZoom:
            if (!foreground_link_tab || window.current_tab() != foreground_link_tab || foreground_link_tab == original_tab
                || !Ladybird::tab_has_url(*foreground_link_tab, foreground_link_url_text)) {
                native_pointer_event_recorder.dump();
                if (foreground_link_tab)
                    Ladybird::dump_native_input_state("ctrl-wheel-target-changed"sv, foreground_link_tab->view());
                Ladybird::fail_fixture("native Ctrl+wheel changed the foreground link tab or URL"sv);
                return;
            }
            if (!has_expected_live_hosts(3) || !foreground_link_tab->isVisible() || !foreground_link_tab->view().isVisible()
                || !window.isActiveWindow() || !foreground_link_tab->view().hasFocus())
                return;
            if (foreground_link_tab->view().zoom_level() == 1.0)
                return;
            if (foreground_link_tab->view().zoom_level() != 1.1 || window.current_tab() != foreground_link_tab || !has_expected_live_hosts(3)
                || Ladybird::page_context_menu()) {
                native_pointer_event_recorder.dump();
                Ladybird::dump_native_input_state("ctrl-wheel-zoom-mismatch"sv, foreground_link_tab->view());
                Ladybird::fail_fixture("native Ctrl+wheel did not apply exactly one zoom step without changing tab state"sv);
                return;
            }
            foreground_link_tab->view().reset_zoom();
            set_phase(Phase::NativeWaitCtrlWheelReset);
            return;

        case Phase::NativeWaitCtrlWheelReset:
            if (!foreground_link_tab || window.current_tab() != foreground_link_tab || foreground_link_tab == original_tab
                || !Ladybird::tab_has_url(*foreground_link_tab, foreground_link_url_text) || !has_expected_live_hosts(3)) {
                Ladybird::fail_fixture("native Ctrl+wheel reset changed the foreground tab, URL, or live host count"sv);
                return;
            }
            if (foreground_link_tab->view().zoom_level() == 1.1)
                return;
            if (foreground_link_tab->view().zoom_level() != 1.0 || Ladybird::page_context_menu()) {
                Ladybird::dump_native_input_state("ctrl-wheel-reset-mismatch"sv, foreground_link_tab->view());
                Ladybird::fail_fixture("native Ctrl+wheel zoom reset did not restore the 1.0 baseline"sv);
                return;
            }
            native_pointer_event_recorder.clear();
            Ladybird::request_native_pointer_action("cancel-stroke"sv, foreground_link_tab->view(), { 400, 400 }, QPoint { 400, 432 });
            set_phase(Phase::NativeWaitCancelledRelease);
            return;

        case Phase::NativeWaitCancelledRelease: {
            if (!foreground_link_tab || window.current_tab() != foreground_link_tab || foreground_link_tab == original_tab
                || !Ladybird::tab_has_url(*foreground_link_tab, foreground_link_url_text) || !has_expected_live_hosts(3)) {
                Ladybird::fail_fixture("Escape-cancelled native stroke changed the current tab, URL, or tab count"sv);
                return;
            }
            auto release_global = foreground_link_tab->view().mapToGlobal(QPoint { 400, 432 });
            if (!native_pointer_event_recorder.saw_target_button_release(release_global, Qt::RightButton, Qt::NoButton))
                return;
            if (window.current_tab() != foreground_link_tab || !has_expected_live_hosts(3) || Ladybird::page_context_menu()
                || foreground_link_tab->view().zoom_level() != 1.0) {
                Ladybird::fail_fixture("Escape-cancelled native stroke changed URL, zoom, tab count, or opened a menu"sv);
                return;
            }
            native_pointer_event_recorder.clear();
            native_new_tab_hover_requested = false;
            set_phase(Phase::NativeWaitNewTabHover);
            return;
        }

        case Phase::NativeWaitNewTabHover: {
            if (window.current_tab() != current || current == original_tab || !Ladybird::tab_has_url(*current, foreground_link_url_text)
                || window.tab_count() != 3 || !current->isVisible() || !current->view().isVisible()
                || !window.isActiveWindow() || !current->view().hasFocus())
                return;
            auto* focus_window = QGuiApplication::focusWindow();
            if (!focus_window || !focus_window->isExposed())
                return;
            if (!native_new_tab_hover_requested) {
                native_pointer_event_recorder.clear();
                Ladybird::dump_native_input_state("non-link-target-probe"sv, current->view());
                Ladybird::request_native_pointer_action("hover"sv, current->view(), { 400, 400 });
                native_new_tab_hover_requested = true;
                return;
            }
            auto expected_global = current->view().mapToGlobal(QPoint { 400, 400 });
            if (!native_pointer_event_recorder.saw_target_mouse_move(expected_global))
                return;
            Ladybird::dump_native_input_state("non-link-target-ready"sv, current->view());
            native_pointer_event_recorder.clear();
            Ladybird::dump_native_input_state("non-link-stroke-start"sv, current->view());
            Ladybird::request_native_pointer_action("right-stroke"sv, current->view(), { 400, 400 }, QPoint { 400, 432 });
            set_phase(Phase::NewTabStroke);
            return;
        }

        case Phase::NewTabStroke:
            if (Ladybird::page_context_menu()) {
                Ladybird::fail_fixture("non-link New Tab gesture opened a page context menu"sv);
                return;
            }
            if (window.tab_count() != 4 || current == original_tab || !current->is_loaded()
                || Ladybird::tab_has_url(*current, foreground_link_url_text) || Ladybird::tab_has_url(*current, background_link_url_text))
                return;
            // The new tab is created synchronously, but its URL is published through the Hub's asynchronous view-state
            // update. Keep polling the same tab until that authoritative snapshot reports the requested destination.
            if (current->url() != Ladybird::Application::settings().new_tab_page_url())
                return;
            {
                size_t loaded_hosts = 0;
                for (int index = 0; index < window.tab_count(); ++index) {
                    if (window.tab_at(index))
                        ++loaded_hosts;
                }
                if (loaded_hosts != 4) {
                    Ladybird::fail_fixture("non-link fallback opened a tab without materializing exactly one host"sv);
                    return;
                }
            }
            set_phase(Phase::Done);
            operation_timer->stop();
            timeout_timer->stop();
            if (use_native_pointer)
                outln("PASS: isolated X11/XTest input preserved the page context menu, dispatched Back/Forward and both rocker directions, opened exact foreground/background link targets with one host each, applied one Ctrl+wheel zoom step, canceled Escape gesture input, and opened the configured New Tab URL for a non-link stroke.");
            else
                outln("PASS: real WebContentView mouse events preserved the page context menu, dispatched Back/Forward and both rocker directions, opened exact foreground/background link targets with one host each, and retained non-link New Tab fallback.");
            QCoreApplication::exit(0);
            return;

        case Phase::Done:
            return;
        }
    });
    operation_timer->start();
    auto result = application->execute();
    QApplication::instance()->removeEventFilter(&native_pointer_event_recorder);
    if (original_tab && link_hover_wrapped)
        original_tab->view().on_link_hover = move(previous_link_hover);
    return result;
}
