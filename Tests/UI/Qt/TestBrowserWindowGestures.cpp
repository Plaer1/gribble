/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Vector.h>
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
#include <QMenu>
#include <QMouseEvent>
#include <QTimer>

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

static void send_left_then_right_rocker(QWidget& view)
{
    QPointF const position { 120, 120 };
    send_mouse(view, QEvent::MouseButtonPress, position, Qt::LeftButton, Qt::LeftButton);
    send_mouse(view, QEvent::MouseButtonPress, position, Qt::RightButton, Qt::LeftButton | Qt::RightButton);
    send_mouse(view, QEvent::MouseButtonRelease, position, Qt::LeftButton, Qt::RightButton);
    send_mouse(view, QEvent::MouseButtonRelease, position, Qt::RightButton, Qt::NoButton);
}

}

ErrorOr<int> ladybird_main(Main::Arguments arguments)
{
    QCoreApplication::setAttribute(Qt::AA_DontCreateNativeWidgetSiblings);
    auto application = TRY(Ladybird::Application::create(arguments));
    if (application->should_exit_after_profile_coordination())
        return Error::from_string_literal("Browser profile unexpectedly coordinated to another process");

    auto first_url_text = ak_string_from_qstring(qEnvironmentVariable("LADYBIRD_GESTURE_FIRST_URL"));
    auto second_url_text = ak_string_from_qstring(qEnvironmentVariable("LADYBIRD_GESTURE_SECOND_URL"));
    auto first_url = URL::Parser::basic_parse(first_url_text.bytes_as_string_view());
    auto second_url = URL::Parser::basic_parse(second_url_text.bytes_as_string_view());
    if (!first_url.has_value() || !second_url.has_value() || first_url->scheme() != "http"sv || second_url->scheme() != "http"sv)
        return Error::from_string_literal("Gesture fixture requires local HTTP first and second URLs");

    auto gesture_configuration = Web::Interaction::GestureConfiguration {};
    gesture_configuration.bindings.clear();
    gesture_configuration.bindings.append({ Web::Interaction::GestureTrigger::Stroke, "L"_string, false, "COMMAND_PAGE_BACK"_string });
    gesture_configuration.bindings.append({ Web::Interaction::GestureTrigger::Stroke, "D"_string, false, "COMMAND_NEW_TAB"_string });
    gesture_configuration.bindings.append({ Web::Interaction::GestureTrigger::Rocker, "LR"_string, false, "COMMAND_PAGE_FORWARD"_string });
    TRY(WebView::Application::settings().set_gesture_settings(move(gesture_configuration)));

    Ladybird::ChromeStyle::install_application_style();
    Ladybird::SystemAppearance::the().apply_interface_theme(Ladybird::Application::settings().appearance().interface_theme);

    Vector<URL::URL> initial_urls;
    initial_urls.append(first_url.release_value());
    auto& window = application->new_window(initial_urls, {}, Ladybird::BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::No, nullptr, {}, Ladybird::ShowWindow::Yes);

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
        ForwardRocker,
        NewTabStroke,
        Done,
    };
    auto phase = Phase::LoadFirst;
    Ladybird::Tab* original_tab = nullptr;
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
        case Phase::ForwardRocker:
            return "ForwardRocker";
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
        std::fprintf(stderr, "gesture-fixture timeout phase=%s tabs=%d current=%p original=%p active_window=%d current_visible=%d url=%.*s loaded=%d loading=%d view_focus=%d app_active=%d\n",
            phase_name(phase), window.tab_count(), static_cast<void*>(current), static_cast<void*>(original_tab),
            window.isActiveWindow(), current && current->isVisible(), static_cast<int>(current_url_view.length()), current_url_view.characters_without_null_termination(),
            current && current->is_loaded(), current && current->is_loading(), current && current->view().hasFocus(),
            current && Ladybird::Application::the().active_tab() == current);
        std::fflush(stderr);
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
            current->navigate(second_url.value());
            set_phase(Phase::LoadSecond);
            return;

        case Phase::LoadSecond:
            if (current != original_tab || !Ladybird::tab_has_url(*current, second_url_text))
                return;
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

        case Phase::ForwardRocker:
            if (window.current_tab() != original_tab || !Ladybird::tab_has_url(*original_tab, second_url_text))
                return;
            std::fprintf(stderr, "gesture-fixture Forward observed; sending new-tab stroke\n");
            std::fflush(stderr);
            Ladybird::send_right_stroke(original_tab->view(), { 120, 120 }, { 120, 152 });
            set_phase(Phase::NewTabStroke);
            return;

        case Phase::NewTabStroke:
            if (window.tab_count() != 2 || current == original_tab || !current->is_loaded())
                return;
            set_phase(Phase::Done);
            operation_timer->stop();
            timeout_timer->stop();
            outln("PASS: real WebContentView mouse events opened a page context menu, right-stroke navigated Back, rocker navigated Forward, and down-stroke created one tab.");
            QCoreApplication::exit(0);
            return;

        case Phase::Done:
            return;
        }
    });
    operation_timer->start();
    return application->execute();
}
