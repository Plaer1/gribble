/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/Vector.h>
#include <LibMain/Main.h>
#include <LibURL/Parser.h>
#include <UI/Qt/Application.h>
#include <UI/Qt/BrowserWindow.h>
#include <UI/Qt/ChromeStyle.h>
#include <UI/Qt/StringUtils.h>
#include <UI/Qt/SystemAppearance.h>
#include <UI/Qt/Tab.h>

#include <QAction>
#include <QApplication>
#include <QClipboard>
#include <QMenu>
#include <QMouseEvent>
#include <QPointer>
#include <QString>
#include <QTimer>

namespace Ladybird {

static void fail_test(StringView reason)
{
    warnln("Copy Page URL context-menu fixture failed: {}", reason);
    QCoreApplication::exit(1);
}

static void click_menu_action(QMenu& menu, QAction& action)
{
    auto rect = menu.actionGeometry(&action);
    if (!rect.isValid()) {
        fail_test("Copy Page URL action has no visible menu geometry"sv);
        return;
    }
    auto local_position = QPointF(rect.center());
    auto global_position = QPointF(menu.mapToGlobal(rect.center()));
    QMouseEvent press(QEvent::MouseButtonPress, local_position, global_position, Qt::LeftButton, Qt::LeftButton, Qt::NoModifier);
    QApplication::sendEvent(&menu, &press);
    QMouseEvent release(QEvent::MouseButtonRelease, local_position, global_position, Qt::LeftButton, Qt::NoButton, Qt::NoModifier);
    QApplication::sendEvent(&menu, &release);
}

static QAction* find_action(QMenu& menu, QString const& text)
{
    for (auto* action : menu.actions()) {
        if (action->text() == text)
            return action;
        if (auto* submenu = action->menu()) {
            if (auto* nested = find_action(*submenu, text))
                return nested;
        }
    }
    return nullptr;
}

static void report_menu_actions(QMenu const& menu)
{
    for (auto* action : menu.actions()) {
        if (action->isSeparator())
            continue;
        warnln("Context menu action: '{}'", ak_string_from_qstring(action->text()));
        if (auto* submenu = action->menu())
            report_menu_actions(*submenu);
    }
}

static QPointF context_click_position(WebContentView const& view, StringView context)
{
    if (context == "blank"sv)
        return { view.width() * 0.75, view.height() * 0.75 };
    if (context == "selection"sv)
        return { 80, 32 };
    return { 80, 60 };
}

}

ErrorOr<int> ladybird_main(Main::Arguments arguments)
{
    QCoreApplication::setAttribute(Qt::AA_DontCreateNativeWidgetSiblings);
    auto application = TRY(Ladybird::Application::create(arguments));
    if (application->should_exit_after_profile_coordination())
        return Error::from_string_literal("Browser profile unexpectedly coordinated to another process");

    auto expected_url_text = ak_string_from_qstring(qEnvironmentVariable("LADYBIRD_COPY_PAGE_URL"));
    auto parsed_url = URL::Parser::basic_parse(expected_url_text.bytes_as_string_view());
    if (!parsed_url.has_value() || parsed_url->scheme() != "http"sv)
        return Error::from_string_literal("LADYBIRD_COPY_PAGE_URL must be an HTTP URL");
    auto context = ak_string_from_qstring(qEnvironmentVariable("LADYBIRD_COPY_PAGE_URL_CONTEXT", QStringLiteral("link")));
    auto action = ak_string_from_qstring(qEnvironmentVariable("LADYBIRD_COPY_PAGE_URL_ACTION", QStringLiteral("page")));
    auto expected_clipboard_text = ak_string_from_qstring(qEnvironmentVariable("LADYBIRD_COPY_EXPECTED_CLIPBOARD"));
    if (context.is_empty())
        context = "link"_string;
    if (action.is_empty())
        action = "page"_string;
    if (expected_clipboard_text.is_empty())
        expected_clipboard_text = expected_url_text;
    if (context != "blank"sv && context != "selection"sv && context != "link"sv && context != "image"sv && context != "frame"sv)
        return Error::from_string_literal("Unknown LADYBIRD_COPY_PAGE_URL_CONTEXT");
    if (action != "page"sv && action != "link"sv)
        return Error::from_string_literal("Unknown LADYBIRD_COPY_PAGE_URL_ACTION");
    if (action == "link"sv && context != "link"sv)
        return Error::from_string_literal("Copy Link control requires link context");
    if (action == "link"sv && expected_clipboard_text == expected_url_text)
        return Error::from_string_literal("Copy Link fixture must provide a target URL distinct from the page URL");

    Ladybird::ChromeStyle::install_application_style();
    Ladybird::SystemAppearance::the().apply_interface_theme(Ladybird::Application::settings().appearance().interface_theme);

    Vector<URL::URL> initial_urls;
    initial_urls.append(parsed_url.release_value());
    auto& window = application->new_window(initial_urls, {}, Ladybird::BrowserWindow::IsPopupWindow::No, WebView::IsPrivate::No, nullptr, {}, Ladybird::ShowWindow::Yes);
    auto* timeout_timer = new QTimer(&window);
    timeout_timer->setSingleShot(true);
    bool context_click_sent = false;
    QObject::connect(timeout_timer, &QTimer::timeout, &window, [&window, &context_click_sent] {
        auto* tab = window.current_tab();
        if (!context_click_sent) {
            if (!tab) {
                Ladybird::fail_test("timed out before a current tab was created"sv);
                return;
            }
            if (tab->is_loaded()) {
                auto current_url = tab->url().serialize();
                warnln("Timed out waiting for page load: loaded={}, loading={}, current URL='{}'", tab->is_loaded(), tab->is_loading(), current_url);
            } else {
                warnln("Timed out waiting for page load: loaded={}, loading={}", tab->is_loaded(), tab->is_loading());
            }
            Ladybird::fail_test("timed out waiting for HTTP page load"sv);
            return;
        }
        auto* popup = QApplication::activePopupWidget();
        warnln("Timed out waiting for context menu: active popup={}, focused widget='{}'", popup ? popup->metaObject()->className() : "<none>", QApplication::focusWidget() ? QApplication::focusWidget()->metaObject()->className() : "<none>");
        Ladybird::fail_test("timed out waiting for native context menu"sv);
    });
    timeout_timer->start(45000);

    auto* poll_timer = new QTimer(&window);
    poll_timer->setInterval(20);
    QObject::connect(poll_timer, &QTimer::timeout, &window, [&window, expected_url_text, expected_clipboard_text, context, action, timeout_timer, poll_timer, &context_click_sent] {
        auto* tab = window.current_tab();
        // The navigation URL is published before its renderer load and hit
        // testing are ready. Wait for the same fully loaded state used by the
        // BrowserWindow gesture fixture before synthesizing the right click.
        if (!tab || !tab->is_loaded() || tab->is_loading() || tab->view().url().serialize() != expected_url_text)
            return;

        poll_timer->stop();
        timeout_timer->stop();
        auto& view = tab->view();
        view.setFocus();
        QPointF const position = Ladybird::context_click_position(view, context);
        auto global_position = QPointF(view.mapToGlobal(position.toPoint()));
        QMouseEvent move(QEvent::MouseMove, position, global_position, Qt::NoButton, Qt::NoButton, Qt::NoModifier);
        QApplication::sendEvent(&view, &move);
        QPointer<Ladybird::WebContentView> view_guard { &view };
        QTimer::singleShot(150, &window, [&window, view_guard, position, global_position, expected_clipboard_text, context, action, timeout_timer, &context_click_sent] {
            if (!view_guard) {
                Ladybird::fail_test("WebContentView was destroyed before the context click"sv);
                return;
            }
            QMouseEvent press(QEvent::MouseButtonPress, position, global_position, Qt::RightButton, Qt::RightButton, Qt::NoModifier);
            QApplication::sendEvent(view_guard, &press);
            QMouseEvent release(QEvent::MouseButtonRelease, position, global_position, Qt::RightButton, Qt::NoButton, Qt::NoModifier);
            QApplication::sendEvent(view_guard, &release);
            context_click_sent = true;

            timeout_timer->start(15000);
            auto* menu_timer = new QTimer(&window);
            menu_timer->setInterval(20);
            QObject::connect(menu_timer, &QTimer::timeout, &window, [menu_timer, timeout_timer, expected_clipboard_text, context, action, menu_contents_reported = false]() mutable {
                auto* menu = qobject_cast<QMenu*>(QApplication::activePopupWidget());
                if (!menu)
                    return;
                auto* copy_page_url = Ladybird::find_action(*menu, "Copy Page URL");
                auto* copy_link = Ladybird::find_action(*menu, "Copy Link");
                auto* copy_image_address = Ladybird::find_action(*menu, "Copy Image Address");
                auto* copy_selection = Ladybird::find_action(*menu, "Copy");
                auto* selected_action = action == "page"sv ? copy_page_url : copy_link;
                bool missing_context_action = (context == "selection"sv && (!copy_selection || !copy_selection->isVisible() || !copy_selection->isEnabled()))
                    || ((context == "link"sv || context == "frame"sv) && (!copy_link || !copy_link->isVisible() || !copy_link->isEnabled()))
                    || (context == "image"sv && (!copy_image_address || !copy_image_address->isVisible() || !copy_image_address->isEnabled()));
                if (!selected_action || !selected_action->isVisible() || !selected_action->isEnabled() || missing_context_action) {
                    if (!menu_contents_reported) {
                        menu_contents_reported = true;
                        Ladybird::report_menu_actions(*menu);
                    }
                    return;
                }

                menu_timer->stop();
                timeout_timer->stop();
                Ladybird::click_menu_action(*menu, *selected_action);
                auto copied_text = ak_string_from_qstring(QGuiApplication::clipboard()->text());
                if (copied_text != expected_clipboard_text) {
                    warnln("Context '{}' action '{}' expected clipboard '{}', contains '{}'", context, action, expected_clipboard_text, copied_text);
                    QCoreApplication::exit(1);
                    return;
                }

                outln("PASS: actual '{}' context menu '{}' copied: {}", context, action, copied_text);
                menu->close();
                QCoreApplication::exit(0);
            });
            menu_timer->start();
        });
    });
    poll_timer->start();
    return application->execute();
}
