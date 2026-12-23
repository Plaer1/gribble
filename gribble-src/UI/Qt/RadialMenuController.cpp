/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <UI/Qt/RadialMenuController.h>

#include <AK/Assertions.h>
#include <UI/Qt/HubConnection.h>
#include <UI/Qt/Application.h>
#include <UI/Qt/Menu.h>
#include <UI/Qt/RadialHoldTimer.h>
#include <UI/Qt/RadialMenuWidget.h>
#include <UI/Qt/WebContentView.h>

#include <QApplication>
#include <QEvent>
#include <QMenu>
#include <QMouseEvent>
#include <QKeyEvent>
#include <QPointer>
#include <QTimer>
#include <algorithm>

namespace Ladybird {

class RadialMenuController::Impl final : public QObject {
    AK_ALLOC_WITH_KMALLOC;

public:
    Impl(WebContentView& view, Function<void(QMouseEvent const&)> send_page_press)
        : m_view(&view)
        , m_send_page_press(move(send_page_press))
    {
        m_discard_late_request_timer.setSingleShot(true);
        m_discard_late_request_timer.setInterval(1000);
        m_quick_context_timer.setSingleShot(true);
        m_quick_context_timer.setInterval(1000);
        QObject::connect(&m_quick_context_timer, &QTimer::timeout, this, [this] {
            if (!m_press_active || !m_press_released || m_context_ready)
                return;
            if (m_configuration.radial.show_custom_when_page_suppresses_menu)
                open_shortcuts_only_menu();
            else
                cancel(true);
        });
        QObject::connect(&m_discard_late_request_timer, &QTimer::timeout, this, [this] {
            m_discard_late_request = false;
            remove_event_filter_if_idle();
        });
        QObject::connect(&m_hold_timer, &QTimer::timeout, this, [this] {
            m_hold_elapsed = true;
            if (m_configuration.mode == Web::Interaction::MouseInteractionMode::Combined && m_view && m_view->on_radial_hold_claim)
                m_view->on_radial_hold_claim();
            commit_pending_press();
            if (m_context_ready)
                open_radial_menu();
            else if (m_configuration.radial.show_custom_when_page_suppresses_menu)
                open_shortcuts_only_menu();
        });
    }

    ~Impl() override
    {
        cancel();
        if (m_navigation_listener && m_view)
            m_view->remove_navigation_listener(m_navigation_listener);
        if (qApp)
            qApp->removeEventFilter(this);
    }

    void reconfigure(Web::Interaction::MouseConfiguration const& configuration)
    {
        cancel(true);
        m_configuration = configuration;
    }

    bool handle_native_mouse_press(QMouseEvent const& event)
    {
        if (event.button() != Qt::MouseButton::RightButton
            || event.modifiers().testFlag(Qt::ShiftModifier)
            || (m_configuration.mode != Web::Interaction::MouseInteractionMode::Radial
                && m_configuration.mode != Web::Interaction::MouseInteractionMode::Combined)) {
            if (m_press_active)
                cancel(true);
            if (event.button() == Qt::MouseButton::RightButton)
                clear_discard_late_request();
            return false;
        }

        cancel(true);
        clear_discard_late_request();
        ++m_press_generation;
        m_press_active = true;
        m_press_released = false;
        m_hold_elapsed = false;
        m_context_ready = false;
        m_shortcuts_only = false;
        m_press_global = event.globalPosition().toPoint();
        m_press_local = event.position();
        m_press_modifiers = event.modifiers();
        m_view_id = m_view ? m_view->view_id() : 0;
        m_logical_identity = m_view ? m_view->logical_tab_identity() : Optional<WebView::LogicalTabIdentity> {};
        if (!m_view)
            return false;

        if (!m_navigation_listener) {
            WebContentView::NavigationListener listener;
            QPointer<Impl> guard(this);
            listener.on_load_start = [guard](auto const&) {
                if (guard)
                    guard->cancel(true);
            };
            m_navigation_listener = m_view->add_navigation_listener(AK::move(listener));
        }
        if (m_configuration.mode == Web::Interaction::MouseInteractionMode::Combined)
            m_pending_press.reset(event.clone());
        qApp->installEventFilter(this);
        m_hold_timer.start_at(*m_view, m_press_global, static_cast<int>(m_configuration.radial.hold_delay_ms));
        return !!m_pending_press;
    }

    bool handle_native_mouse_move(QMouseEvent const& event)
    {
        if (!m_press_active || m_radial_widget)
            return false;
        auto position = event.globalPosition().toPoint();
        m_hold_timer.follow(position);
        if (m_configuration.mode != Web::Interaction::MouseInteractionMode::Combined
            && (position - m_press_global).manhattanLength() > QApplication::startDragDistance())
            cancel(true);
        return !!m_pending_press;
    }

    void commit_pending_press()
    {
        if (auto press = std::move(m_pending_press))
            m_send_page_press(*press);
    }

    void handle_native_mouse_release(QMouseEvent const& event)
    {
        if (!m_press_active || event.button() != Qt::MouseButton::RightButton)
            return;
        m_press_released = true;
        m_hold_timer.stop();
        if (m_radial_widget && m_radial_widget->is_open())
            return;
        if (m_context_ready) {
            if (m_configuration.mode == Web::Interaction::MouseInteractionMode::Combined && m_hold_elapsed) {
                open_radial_menu(true);
                return;
            }
            if (m_configuration.mode != Web::Interaction::MouseInteractionMode::Combined
                && m_configuration.radial.quick_click == Web::Interaction::RadialQuickClick::Radial) {
                open_radial_menu(true);
                return; // Keep the captured transaction alive for the popup callbacks.
            }
            show_native_fallback();
            return;
        }
        if (m_configuration.mode != Web::Interaction::MouseInteractionMode::Combined
            && m_configuration.radial.quick_click == Web::Interaction::RadialQuickClick::Radial) {
            m_quick_context_timer.start();
            return; // The original context request is asynchronous; keep this press bound until it arrives or times out.
        }
        if (m_configuration.mode == Web::Interaction::MouseInteractionMode::Combined && m_hold_elapsed) {
            m_quick_context_timer.start();
            return; // A held press waits briefly for the original native context capture before falling back.
        }
        // Native quick-click mode deliberately leaves a late request on the conventional native path.
        clear_pending_press();
    }

    bool take_context_menu(QMenu& menu, WebView::ContextMenuRequest const& request)
    {
        if (!m_press_active) {
            if (matches_discarded_request(request)) {
                clear_discard_late_request();
                menu.deleteLater();
                return true;
            }
            return false;
        }
        if (m_configuration.mode != Web::Interaction::MouseInteractionMode::Radial
            && m_configuration.mode != Web::Interaction::MouseInteractionMode::Combined)
            return false;
        if (m_press_modifiers.testFlag(Qt::ShiftModifier))
            return false;
        if (!m_view || m_view->view_id() != m_view_id || m_view_id == 0)
            return false;
        auto combined_tap = m_configuration.mode == Web::Interaction::MouseInteractionMode::Combined
            && m_press_released && !m_hold_elapsed;
        if (combined_tap || (m_press_released && m_configuration.radial.quick_click != Web::Interaction::RadialQuickClick::Radial
                                && m_configuration.mode != Web::Interaction::MouseInteractionMode::Combined)) {
            clear_pending_press();
            return false;
        }
        auto dpr = std::max(0.1, m_view->device_pixel_ratio());
        auto request_position = QPointF(request.widget_position.x() / dpr, request.widget_position.y() / dpr);
        if ((request_position - m_press_local).manhattanLength() > QApplication::startDragDistance())
            return false;

        m_quick_context_timer.stop();
        m_context_ready = true;
        m_shortcuts_only = false;
        if (m_native_menu)
            m_native_menu->deleteLater();
        m_native_menu = &menu;
        m_request = request;
        if (m_radial_widget && m_radial_widget->is_open()) {
            m_radial_widget->replace_native_menu(menu);
        } else if (m_press_released && ((m_configuration.mode == Web::Interaction::MouseInteractionMode::Combined && m_hold_elapsed)
                                           || (m_configuration.mode != Web::Interaction::MouseInteractionMode::Combined
                                               && m_configuration.radial.quick_click == Web::Interaction::RadialQuickClick::Radial))) {
            open_radial_menu(true);
        } else if (m_hold_elapsed) {
            open_radial_menu();
        }
        return true;
    }

    void cancel(bool discard_late_request = false)
    {
        if (discard_late_request && m_press_active && !m_pending_press && !m_context_ready && m_view) {
            m_discard_late_request = true;
            m_discarded_view_id = m_view_id;
            m_discarded_identity = m_logical_identity;
            m_discarded_local = m_press_local;
            m_discard_late_request_timer.start();
            if (qApp)
                qApp->installEventFilter(this);
        }
        ++m_press_generation;
        m_hold_timer.stop();
        m_quick_context_timer.stop();
        cancel_popup_only();
        clear_pending_press();
        remove_event_filter_if_idle();
    }

    bool eventFilter(QObject* watched, QEvent* event) override
    {
        if (!m_press_active && !m_radial_widget && !m_discard_late_request)
            return false;
        if (event->type() == QEvent::KeyPress) {
            auto* key_event = static_cast<QKeyEvent*>(event);
            if (key_event->key() == Qt::Key_Menu || (key_event->key() == Qt::Key_F10 && key_event->modifiers().testFlag(Qt::ShiftModifier)))
                clear_discard_late_request();
        }
        if (m_view && watched == m_view) {
            switch (event->type()) {
            case QEvent::Hide:
            case QEvent::Resize:
            case QEvent::Move:
                cancel(true);
                return false;
            case QEvent::UngrabMouse:
                if (!m_radial_widget || !m_radial_widget->is_open())
                    cancel(true);
                return false;
            default:
                break;
            }
        }
        if (m_view && watched == m_view->window()) {
            if (event->type() == QEvent::WindowDeactivate) {
                if (!m_radial_widget || !m_radial_widget->is_open())
                    cancel(true);
            } else if (event->type() == QEvent::Resize || event->type() == QEvent::Move) {
                cancel(true);
            }
        }
        if (event->type() == QEvent::ApplicationDeactivate) {
            cancel(true);
            return false;
        }
        if (m_radial_widget && m_radial_widget->is_open() && event->type() == QEvent::MouseButtonPress && watched != m_radial_widget) {
            auto* mouse_event = static_cast<QMouseEvent*>(event);
            if (!m_radial_widget->geometry().contains(mouse_event->globalPosition().toPoint())) {
                cancel(!m_context_ready);
                return true; // Do not let the outside click activate the page/chrome underneath.
            }
        }
        return false;
    }

private:
    bool matches_discarded_request(WebView::ContextMenuRequest const& request) const
    {
        if (!m_discard_late_request || !m_view || m_view->view_id() != m_discarded_view_id
            || m_view->logical_tab_identity() != m_discarded_identity)
            return false;
        auto dpr = std::max(0.1, m_view->device_pixel_ratio());
        auto request_position = QPointF(request.widget_position.x() / dpr, request.widget_position.y() / dpr);
        return (request_position - m_discarded_local).manhattanLength() <= std::max(2, QApplication::startDragDistance() / 2);
    }

    void clear_discard_late_request()
    {
        m_discard_late_request_timer.stop();
        m_discard_late_request = false;
        m_discarded_view_id = 0;
        m_discarded_identity.clear();
        remove_event_filter_if_idle();
    }

    void remove_event_filter_if_idle()
    {
        if (!m_press_active && !m_radial_widget && !m_discard_late_request && qApp)
            qApp->removeEventFilter(this);
    }

    bool can_dispatch() const
    {
        return m_view && m_view->view_id() == m_view_id && m_view_id != 0
            && m_view->logical_tab_identity() == m_logical_identity
            && m_view->on_can_open_radial_menu && m_view->on_can_open_radial_menu();
    }

    void open_radial_menu(bool allow_released = false)
    {
        if (!m_press_active || (m_press_released && !allow_released) || !m_context_ready || !m_view || !can_dispatch()) {
            if (m_context_ready)
                show_native_fallback();
            return;
        }
        show_widget(*m_native_menu);
    }

    void open_shortcuts_only_menu()
    {
        if (!m_press_active || !m_view || !can_dispatch())
            return;
        m_native_menu = new QMenu(QObject::tr("Shortcuts"), m_view);
        m_request = {};
        m_request.kind = WebView::ContextMenuKind::Page;
        m_shortcuts_only = true;
        show_widget(*m_native_menu);
    }

    void show_widget(QMenu& native_menu)
    {
        if (!m_view)
            return;
        auto generation = m_press_generation;
        QPointer<Impl> guard(this);
        auto on_native_action = [guard, generation](QAction* action) {
            if (!guard || generation != guard->m_press_generation || !action || !action->isEnabled())
                return;
            if (!guard->can_dispatch()) {
                guard->cancel();
                return;
            }
            action->trigger();
            if (guard && generation == guard->m_press_generation)
                guard->cancel();
        };
        auto on_shortcut = [guard, generation](Web::Interaction::RadialMenuEntry const& entry) {
            if (!guard || generation != guard->m_press_generation || !guard->can_dispatch())
                return;
            auto captured_link = guard->m_request.link_url;
            auto view = guard->m_view;
            if (captured_link.has_value() && entry.kind == Web::Interaction::RadialEntryKind::Command
                && (entry.command == "COMMAND_DOWNLOAD_HOVERED_LINK"sv || entry.command == "COMMAND_SAVE_HOVERED_LINK_AS"sv)) {
                // Use the Hub's original navigation, including its referrer policy and suggested filename.
                auto action = entry.command == "COMMAND_SAVE_HOVERED_LINK_AS"sv ? WebView::ContextMenuNavigationAction::SaveAs : WebView::ContextMenuNavigationAction::Download;
                HubConnection::the().async_view_do_context_menu_navigation_action(guard->m_view_id, guard->m_request.id, WebView::ContextMenuNavigationTarget::Link, action);
            } else if (view->on_radial_shortcut) {
                // A shortcut may close its own tab or let a modal dialog run tab teardown.
                auto dispatch = move(view->on_radial_shortcut);
                dispatch(entry, move(captured_link));
                if (view && !view->on_radial_shortcut)
                    view->on_radial_shortcut = move(dispatch);
            }
            if (guard && generation == guard->m_press_generation)
                guard->cancel(guard->m_shortcuts_only);
        };
        auto on_cancel = [guard, generation] {
            if (guard && generation == guard->m_press_generation)
                guard->cancel(guard->m_shortcuts_only);
        };
        m_radial_widget = new RadialMenuWidget(*m_view, native_menu, m_configuration.radial,
            m_configuration.radial.entries, m_request, can_dispatch(), move(on_native_action), move(on_shortcut), move(on_cancel));
        m_view->cancel_mouse_press();
        m_radial_widget->open_at(m_press_global);
        m_hold_timer.stop();
    }

    void show_native_fallback()
    {
        if (!m_view || !m_native_menu || !m_context_ready)
            return;
        auto* view = m_view.data();
        auto* source_menu = m_native_menu.data();
        m_native_menu = nullptr;
        auto widget_position = m_request.widget_position;
        cancel_popup_only();
        clear_pending_press();
        if (view)
            view->show_conventional_context_menu(*source_menu, widget_position);
    }

    void cancel_popup_only()
    {
        if (m_radial_widget) {
            auto* widget = m_radial_widget.data();
            m_radial_widget = nullptr;
            widget->hide();
            widget->deleteLater();
        }
        if (m_native_menu) {
            auto* menu = m_native_menu.data();
            m_native_menu = nullptr;
            menu->deleteLater();
        }
    }

    void clear_pending_press()
    {
        m_pending_press.reset();
        m_hold_timer.stop();
        m_quick_context_timer.stop();
        ++m_press_generation;
        m_press_active = false;
        m_press_released = false;
        m_hold_elapsed = false;
        m_context_ready = false;
        m_shortcuts_only = false;
        m_logical_identity.clear();
        remove_event_filter_if_idle();
    }

    QPointer<WebContentView> m_view;
    Function<void(QMouseEvent const&)> m_send_page_press;
    std::unique_ptr<QMouseEvent> m_pending_press;
    Web::Interaction::MouseConfiguration m_configuration;
    WebView::ContextMenuRequest m_request;
    QPointer<QMenu> m_native_menu;
    QPointer<RadialMenuWidget> m_radial_widget;
    RadialHoldTimer m_hold_timer;
    QTimer m_quick_context_timer;
    QTimer m_discard_late_request_timer;
    bool m_discard_late_request { false };
    u64 m_discarded_view_id { 0 };
    Optional<WebView::LogicalTabIdentity> m_discarded_identity;
    QPointF m_discarded_local;
    u64 m_navigation_listener { 0 };
    u64 m_press_generation { 0 };
    u64 m_view_id { 0 };
    Optional<WebView::LogicalTabIdentity> m_logical_identity;
    QPoint m_press_global;
    QPointF m_press_local;
    Qt::KeyboardModifiers m_press_modifiers;
    bool m_press_active { false };
    bool m_press_released { false };
    bool m_hold_elapsed { false };
    bool m_context_ready { false };
    bool m_shortcuts_only { false };
};

RadialMenuController::RadialMenuController(WebContentView& view, Function<void(QMouseEvent const&)> send_page_press)
    : m_impl(make<Impl>(view, move(send_page_press)))
{
}

RadialMenuController::~RadialMenuController() = default;

void RadialMenuController::reconfigure(Web::Interaction::MouseConfiguration const& configuration)
{
    m_impl->reconfigure(configuration);
}

bool RadialMenuController::handle_native_mouse_press(QMouseEvent const& event)
{
    return m_impl->handle_native_mouse_press(event);
}

bool RadialMenuController::handle_native_mouse_move(QMouseEvent const& event)
{
    return m_impl->handle_native_mouse_move(event);
}

void RadialMenuController::commit_pending_press()
{
    m_impl->commit_pending_press();
}

void RadialMenuController::handle_native_mouse_release(QMouseEvent const& event)
{
    m_impl->handle_native_mouse_release(event);
}

bool RadialMenuController::take_context_menu(QMenu& menu, WebView::ContextMenuRequest const& request)
{
    return m_impl->take_context_menu(menu, request);
}

void RadialMenuController::cancel(bool discard_late_request)
{
    m_impl->cancel(discard_late_request);
}

}
