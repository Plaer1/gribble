/*
 * Copyright (c) 2026-present, the Ladybird developers.
 *
 * SPDX-License-Identifier: BSD-2-Clause
 */

#include <AK/StdLibExtras.h>
#include <UI/Qt/BrowserCommandDispatcher.h>

#include <LibWebCommon/Interaction/BrowserCommandCatalog.h>
#include <LibWebCommon/HTML/ActivateTab.h>
#include <LibWebCommon/Loader/ContentBlocking.h>
#include <LibWebView/Application.h>
#include <LibWebView/TabModel.h>
#include <LibWebView/URL.h>
#include <LibURL/Parser.h>
#include <UI/Qt/Application.h>
#include <UI/Qt/ApplicationActions.h>
#include <UI/Qt/Bookmarks.h>
#include <UI/Qt/BrowserWindow.h>
#include <UI/Qt/Tab.h>
#include <UI/Qt/StringUtils.h>

#include <QAction>
#include <QClipboard>
#include <QGuiApplication>
#include <QStatusBar>

namespace Ladybird {

bool BrowserCommandDispatcher::dispatch(Tab& tab, StringView command_id, BrowserCommandInvocationContext const& context)
{
    auto* window = tab.m_window;
    if (!Web::Interaction::browser_command_by_id(command_id).has_value() || !window || !tab.m_view || !tab.isVisible()
        || window->current_tab() != &tab || !window->isActiveWindow() || Application::the().active_tab() != &tab)
        return false;

    if (command_id == "COMMAND_PAGE_BACK"sv) {
        tab.m_navigate_back_action->trigger();
        return true;
    }
    if (command_id == "COMMAND_PAGE_FORWARD"sv) {
        tab.m_navigate_forward_action->trigger();
        return true;
    }
    if (command_id == "COMMAND_PAGE_REFRESH"sv) {
        tab.m_reload_action->trigger();
        return true;
    }
    if (command_id == "COMMAND_STOP_PAGE"sv) {
        tab.m_stop_action->trigger();
        return true;
    }
    if (command_id == "COMMAND_CLOSE_TAB"sv) {
        tab.request_close();
        return true;
    }
    if (command_id == "COMMAND_TAB_REOPEN_RECENTLY_CLOSED"sv) {
        Application::the().reopen_recently_closed_tab(window);
        return true;
    }
    if (command_id == "COMMAND_PAGE_REWIND"sv) {
        tab.rewind_to_first_page_of_site();
        return true;
    }
    if (command_id == "COMMAND_PAGE_FAST_FORWARD"sv) {
        tab.fast_forward_to_next_page();
        return true;
    }
    if (command_id == "COMMAND_TAB_NEXT"sv) {
        window->open_next_tab();
        return true;
    }
    if (command_id == "COMMAND_TAB_PREVIOUS"sv) {
        window->open_previous_tab();
        return true;
    }
    if (command_id == "COMMAND_HIBERNATE_BACKGROUND_TABS"sv) {
        window->hibernate_background_tabs();
        return true;
    }

    auto& actions = ApplicationActions::the();
    auto activate_if_enabled = [](Action& action) {
        if (!action.enabled() || !action.visible())
            return false;
        action.activate();
        return true;
    };

    if (command_id == "COMMAND_PAGE_VIEW_SOURCE"sv)
        return activate_if_enabled(actions.view_source_action());
    if (command_id == "COMMAND_PAGE_FIND"sv) {
        window->show_find_in_page();
        return true;
    }
    if (command_id == "COMMAND_PAGE_RELOAD_BYPASS_CACHE"sv) {
        tab.m_reload_bypassing_cache_action->trigger();
        return true;
    }
    if (command_id == "COMMAND_PAGE_REPORT_ISSUE"sv)
        return activate_if_enabled(actions.report_website_issue_action());
    if (command_id == "COMMAND_PAGE_FIND_NEXT"sv) {
        tab.find_next();
        return true;
    }
    if (command_id == "COMMAND_PAGE_FIND_PREVIOUS"sv) {
        tab.find_previous();
        return true;
    }
    if (command_id == "COMMAND_EDIT_UNDO"sv)
        return activate_if_enabled(actions.undo_action());
    if (command_id == "COMMAND_EDIT_REDO"sv)
        return activate_if_enabled(actions.redo_action());
    if (command_id == "COMMAND_EDIT_CUT"sv)
        return activate_if_enabled(actions.cut_selection_action());
    if (command_id == "COMMAND_EDIT_COPY"sv)
        return activate_if_enabled(actions.copy_selection_action());
    if (command_id == "COMMAND_EDIT_PASTE"sv)
        return activate_if_enabled(actions.paste_action());
    if (command_id == "COMMAND_EDIT_PASTE_PLAIN_TEXT"sv)
        return activate_if_enabled(actions.paste_and_match_style_action());
    if (command_id == "COMMAND_EDIT_SELECT_ALL"sv)
        return activate_if_enabled(actions.select_all_action());
    if (command_id == "COMMAND_PAGE_ZOOM_IN"sv)
        return activate_if_enabled(actions.zoom_in_action());
    if (command_id == "COMMAND_PAGE_ZOOM_OUT"sv)
        return activate_if_enabled(actions.zoom_out_action());
    if (command_id == "COMMAND_PAGE_ZOOM_RESET"sv)
        return activate_if_enabled(actions.reset_zoom_action());
    if (command_id == "COMMAND_PAGE_TOGGLE_FORCE_DARK"sv)
        return activate_if_enabled(actions.force_dark_action());
    if (command_id == "COMMAND_PAGE_TOGGLE_BOOKMARK"sv)
        return activate_if_enabled(tab.view().toggle_bookmark_action());
    if (command_id == "COMMAND_PAGE_COPY_URL"sv) {
        QGuiApplication::clipboard()->setText(qstring_from_ak_string(tab.url().serialize()));
        return true;
    }
    if (command_id == "COMMAND_TAB_FOCUS_ADDRESS"sv) {
        tab.focus_location_editor();
        return true;
    }
    if (command_id == "COMMAND_TAB_EDIT_ADDRESS"sv) {
        window->edit_tab_address(tab.logical_tab_id());
        return true;
    }
    if (command_id == "COMMAND_TAB_RENAME"sv) {
        window->rename_tab(tab.logical_tab_id());
        return true;
    }
    if (command_id == "COMMAND_TAB_DUPLICATE"sv) {
        window->duplicate_tab(tab);
        return true;
    }
    if (command_id == "COMMAND_TAB_TOGGLE_PIN"sv) {
        if (tab.is_pinned())
            window->unpin_tab(tab);
        else
            window->pin_tab(tab);
        return true;
    }
    if (command_id == "COMMAND_TAB_TOGGLE_MUTE"sv) {
        if (!tab.is_loaded())
            return false;
        tab.view().toggle_page_mute_state();
        return true;
    }
    if (command_id == "COMMAND_TAB_CREATE_STACK"sv) {
        auto const* record = window->session().tab_model().tab(tab.logical_tab_id());
        auto window_id = window->session_window_id();
        if (!record || !window_id.has_value() || record->window_id != *window_id)
            return false;
        auto name = record->display_title_override.has_value() ? record->display_title_override.value() : record->title;
        if (name.is_empty())
            name = "Stack"_string;
        auto created = window->create_stack_for_tab(tab.logical_tab_id(), move(name));
        if (created.is_error()) {
            window->statusBar()->showMessage("Could not create a stack for this tab", 5000);
            return false;
        }
        window->maybe_open_stack_name_editor(created.value(), true);
        return true;
    }
    if (command_id == "COMMAND_OPEN_SETTINGS"sv)
        return activate_if_enabled(actions.open_settings_page_action());
    if (command_id == "COMMAND_OPEN_CUSTOMIZATIONS"sv) {
        window->open_customizations();
        return true;
    }
    if (command_id == "COMMAND_OPEN_DOWNLOADS"sv)
        return activate_if_enabled(actions.open_downloads_page_action());
    if (command_id == "COMMAND_OPEN_ABOUT"sv)
        return activate_if_enabled(actions.open_about_page_action());
    if (command_id == "COMMAND_TOGGLE_MENU_BAR"sv)
        return activate_if_enabled(actions.toggle_menu_bar_action());
    if (command_id == "COMMAND_OPEN_HISTORY"sv) {
        Action* history_action = nullptr;
        actions.history_menu().for_each_action([&](Action& action) {
            if (!history_action && action.id() == ActionID::ViewHistory)
                history_action = &action;
        });
        return history_action && activate_if_enabled(*history_action);
    }
    if (command_id == "COMMAND_TOGGLE_BOOKMARKS_BAR"sv)
        return activate_if_enabled(Application::bookmarks().toggle_bookmark_bar_action());
    if (command_id == "COMMAND_TOGGLE_SIDEBAR"sv) {
        auto* action = Application::the().toggle_sidebar_action();
        if (!action || !action->isEnabled())
            return false;
        action->trigger();
        return true;
    }
    if (command_id == "COMMAND_TOGGLE_FULLSCREEN"sv) {
        if (window->isFullScreen())
            window->exit_fullscreen();
        else
            window->enter_fullscreen();
        return true;
    }

    if (command_id == "COMMAND_SITE_TOGGLE_CONTENT_BLOCKER"sv) {
        auto snapshot = tab.view().content_blocking_snapshot();
        if (!snapshot.site.has_value() || !snapshot.can_toggle())
            return false;
        auto currently_enabled = Application::settings().content_blocker_enabled_for_site(*snapshot.site);
        if (Application::settings().set_content_blocker_enabled_for_site(*snapshot.site, !currently_enabled).is_error())
            return false;
        tab.view().reload();
        return true;
    }

    Optional<WebView::CustomizationSiteKind> site_gate_kind;
    if (command_id == "COMMAND_SITE_TOGGLE_USERSCRIPTS"sv)
        site_gate_kind = WebView::CustomizationSiteKind::Userscripts;
    else if (command_id == "COMMAND_SITE_TOGGLE_USER_STYLES"sv)
        site_gate_kind = WebView::CustomizationSiteKind::UserStyles;
    if (site_gate_kind.has_value()) {
        auto url = tab.url();
        if (tab.view().is_private() == WebView::IsPrivate::Yes) {
            window->statusBar()->showMessage("Site customization gates cannot be changed from a private window", 5000);
            return false;
        }
        auto site = Web::content_blocking_site(url);
        if (!site.has_value()) {
            window->statusBar()->showMessage("Site controls are unavailable for this page", 5000);
            return false;
        }
        auto& settings = Application::settings();
        auto currently_enabled = settings.customization_site_enabled_for_host(*site_gate_kind, *site);
        auto result = settings.set_customization_site_enabled_for_site(tab.view().is_private(), *site_gate_kind, url, !currently_enabled);
        if (result.is_error()) {
            window->statusBar()->showMessage("Could not save this site customization preference", 5000);
            return false;
        }
        window->statusBar()->showMessage(*site_gate_kind == WebView::CustomizationSiteKind::Userscripts
                ? (currently_enabled ? "Userscripts disabled for this site; existing scripts may continue until navigation" : "Userscripts enabled for this site")
                : (currently_enabled ? "User styles disabled for this site" : "User styles enabled for this site"),
            5000);
        return true;
    }

    bool is_stack_command = command_id == "COMMAND_STACK_RENAME"sv || command_id == "COMMAND_STACK_CLOSE"sv
        || command_id == "COMMAND_STACK_OPEN_FOREGROUND_TAB"sv || command_id == "COMMAND_STACK_OPEN_BACKGROUND_TAB"sv
        || command_id == "COMMAND_STACK_COPY_URLS"sv || command_id == "COMMAND_STACK_UNGROUP"sv
        || command_id == "COMMAND_STACK_HIBERNATE_BACKGROUND"sv;
    if (is_stack_command) {
        auto const* active_record = window->session().tab_model().tab(tab.logical_tab_id());
        auto window_id = window->session_window_id();
        if (!active_record || !window_id.has_value() || active_record->window_id != *window_id || !active_record->parent_stack.has_value())
            return false;
        auto stack_id = active_record->parent_stack.value();
        auto const* stack = window->session().tab_model().stack(stack_id);
        if (!stack || stack->window_id != *window_id)
            return false;

        if (command_id == "COMMAND_STACK_RENAME"sv) {
            window->maybe_open_stack_name_editor(stack_id, true);
            return true;
        }
        if (command_id == "COMMAND_STACK_CLOSE"sv) {
            window->request_close_stack(stack_id);
            return true;
        }
        if (command_id == "COMMAND_STACK_OPEN_FOREGROUND_TAB"sv || command_id == "COMMAND_STACK_OPEN_BACKGROUND_TAB"sv) {
            auto created = window->create_tab_in_stack(stack_id, command_id == "COMMAND_STACK_OPEN_FOREGROUND_TAB"sv);
            if (created.is_error()) {
                window->statusBar()->showMessage("Could not create a tab in this stack", 5000);
                return false;
            }
            return true;
        }
        if (command_id == "COMMAND_STACK_COPY_URLS"sv) {
            auto urls = window->stack_urls_for_copy(stack_id);
            if (urls.is_error()) {
                window->statusBar()->showMessage("Could not copy URLs from this stack", 5000);
                return false;
            }
            QGuiApplication::clipboard()->setText(qstring_from_ak_string(urls.release_value()));
            return true;
        }
        if (command_id == "COMMAND_STACK_UNGROUP"sv) {
            auto live_tabs = window->live_tab_ids_in(stack_id);
            if (any_of(live_tabs, [&](auto id) { return window->hibernation_tab_is_blocked(id); }))
                return false;
            auto ungrouped = window->session().tab_model().ungroup_stack(stack_id);
            if (ungrouped.is_error()) {
                window->statusBar()->showMessage("Could not ungroup this stack", 5000);
                return false;
            }
            window->persist_stack_mutation();
            return true;
        }
        if (command_id == "COMMAND_STACK_HIBERNATE_BACKGROUND"sv) {
            auto live_tabs = window->live_tab_ids_in(stack_id);
            live_tabs.remove_all_matching([&](auto id) { return id == tab.logical_tab_id(); });
            if (live_tabs.is_empty())
                return false;
            window->hibernate_tabs(live_tabs, BrowserWindow::HibernationRequest::Manual);
            return true;
        }
        return false;
    }

    bool is_link_command = command_id == "COMMAND_NEW_TAB_LINK"sv || command_id == "COMMAND_NEW_BACKGROUND_TAB_LINK"sv;
    bool is_known_open_command = command_id == "COMMAND_NEW_TAB"sv || command_id == "COMMAND_NEW_BACKGROUND_TAB"sv || is_link_command;
    if (!is_known_open_command)
        return false;

    URL::URL url;
    if (is_link_command) {
        if (!context.hovered_link.has_value() || !context.hovered_link->scheme().is_one_of("http"sv, "https"sv, "file"sv, "ftp"sv))
            return false;
        url = *context.hovered_link;
    } else {
        url = Application::settings().new_tab_page_url();
    }

    auto activate_tab = command_id == "COMMAND_NEW_TAB"sv || command_id == "COMMAND_NEW_TAB_LINK"sv
        ? Web::HTML::ActivateTab::Yes
        : Web::HTML::ActivateTab::No;
    return window->try_new_tab_from_url(url, activate_tab, BrowserWindow::TabLocation::related_to(tab.logical_tab_id())) != nullptr;
}

}
