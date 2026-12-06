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
#include <LibURL/InternalURLs.h>
#include <UI/Qt/Application.h>
#include <UI/Qt/HubConnection.h>
#include <UI/Qt/ApplicationActions.h>
#include <UI/Qt/Bookmarks.h>
#include <UI/Qt/Menu.h>
#include <UI/Qt/BrowserWindow.h>
#include <AK/StringBuilder.h>
#include <UI/Qt/DownloadPickerDialog.h>
#include <UI/Qt/RemoteDownloadCenter.h>
#include <UI/Qt/Tab.h>
#include <UI/Qt/StringUtils.h>

#include <QAction>
#include <QClipboard>
#include <QGuiApplication>
#include <QPoint>
#include <QMenu>
#include <QPointer>
#include <QStatusBar>

namespace Ladybird {

bool BrowserCommandDispatcher::dispatch(Tab& tab, StringView command_id, BrowserCommandInvocationContext const& context)
{
    return dispatch_impl(tab, command_id, context, false);
}

bool BrowserCommandDispatcher::dispatch_from_active_modal_owner(Tab& tab, StringView command_id)
{
    auto* window = tab.m_window;
    if (!window || Application::the().active_window_if_any() != window)
        return false;
    return dispatch_impl(tab, command_id, {}, true);
}

bool BrowserCommandDispatcher::dispatch_impl(Tab& tab, StringView command_id, BrowserCommandInvocationContext const& context, bool allow_active_modal_owner)
{
    auto* window = tab.m_window;
    auto window_is_dispatch_owner = [&](BrowserWindow const& candidate) {
        return candidate.isActiveWindow() || (allow_active_modal_owner && Application::the().active_window_if_any() == &candidate);
    };
    if (!Web::Interaction::browser_command_by_id(command_id).has_value() || !window || !tab.m_view || !tab.isVisible()
        || window->current_tab() != &tab || !window_is_dispatch_owner(*window) || Application::the().active_tab() != &tab)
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
    auto activate_existing_menu_action = [&](Menu& menu, ActionID id) {
        Action* matching_action = nullptr;
        menu.for_each_action([&](Action& action) {
            if (!matching_action && action.id() == id)
                matching_action = &action;
        });
        return matching_action && activate_if_enabled(*matching_action);
    };
    auto choose_native_menu_action = [&](Menu& menu, bool require_debug_menu = false) {
        if ((require_debug_menu && !actions.debug_menu().visible()) || !menu.visible())
            return false;

        struct Choice {
            QAction* native_action { nullptr };
            WeakPtr<Action> source_action;
        };
        Vector<Choice> choices;
        QMenu native_menu;
        native_menu.setTitle(qstring_from_ak_string(menu.title()));
        bool has_unsupported_submenu = false;
        for (auto& item : menu.items()) {
            item.visit(
                [&](NonnullRefPtr<Action>& action) {
                    if (!action->visible())
                        return;
                    auto* native_action = native_menu.addAction(qstring_from_ak_string(action->text()));
                    native_action->setEnabled(action->enabled());
                    native_action->setCheckable(action->is_checkable());
                    if (action->is_checkable())
                        native_action->setChecked(action->checked());
                    choices.append({ native_action, action->make_weak_ptr() });
                },
                [&](NonnullRefPtr<Menu>&) { has_unsupported_submenu = true; },
                [&](Separator) { native_menu.addSeparator(); });
        }
        if (has_unsupported_submenu || choices.is_empty())
            return false;

        QPointer<BrowserWindow> origin_window(window);
        QPointer<Tab> origin_tab(&tab);
        auto origin_tab_id = tab.logical_tab_id();
        auto origin_identity = tab.view().logical_tab_identity();
        auto origin_view_id = tab.view().view_id();
        auto origin_url = tab.view().url();
        auto origin_was_loading = tab.view().is_loading();
        auto* selected_native_action = native_menu.exec(window->mapToGlobal(QPoint(window->width() / 2, window->height() / 2)));
        if (!selected_native_action || !origin_window || !origin_tab)
            return false;
        if (origin_tab->m_window != origin_window.data() || !origin_tab->isVisible() || origin_window->current_tab() != origin_tab.data()
            || !window_is_dispatch_owner(*origin_window) || Application::the().active_tab() != origin_tab.data()
            || origin_tab->logical_tab_id() != origin_tab_id || !origin_tab->is_loaded())
            return false;
        auto current_identity = origin_tab->view().logical_tab_identity();
        if (current_identity.has_value() != origin_identity.has_value()
            || (current_identity.has_value() && *current_identity != *origin_identity)
            || origin_tab->view().view_id() != origin_view_id || origin_tab->view().url() != origin_url
            || origin_tab->view().is_loading() != origin_was_loading)
            return false;

        auto selected = choices.find_if([&](auto const& choice) { return choice.native_action == selected_native_action; });
        if (selected == choices.end())
            return false;
        auto source_action = selected->source_action.strong_ref();
        if (!source_action || !source_action->visible() || !source_action->enabled() || !menu.visible()
            || (require_debug_menu && !actions.debug_menu().visible()))
            return false;
        source_action->activate();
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
    if (command_id == "COMMAND_PAGE_BLOCK_ELEMENT"sv) {
        tab.view().start_content_blocker_element_picker(0);
        return true;
    }
    if (command_id == "COMMAND_PAGE_ZAP_ELEMENT"sv) {
        tab.view().start_content_blocker_element_picker(1);
        return true;
    }
    if (command_id == "COMMAND_PAGE_TRANSLATE"sv) {
        tab.show_translation_menu();
        return true;
    }
    if (command_id == "COMMAND_PAGE_SHOW_ORIGINAL"sv) {
        if (!tab.view().is_translated())
            return false;
        HubConnection::the().async_view_show_original(tab.view().view_id());
        return true;
    }
    if (command_id == "COMMAND_PAGE_SITE_SETTINGS"sv) {
        tab.show_site_settings_popover();
        return true;
    }
    if (command_id == "COMMAND_OPEN_IDENTITY_SETTINGS"sv) {
        auto identity_url = MUST(String::formatted("about:identity?tab={}"sv, tab.view().view_id()));
        auto parsed = URL::Parser::basic_parse(identity_url.bytes_as_string_view());
        if (!parsed.has_value())
            return false;
        return window->try_new_tab_from_url(parsed.release_value(), Web::HTML::ActivateTab::Yes, BrowserWindow::TabLocation::after_current_tab()) != nullptr;
    }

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
    if (command_id == "COMMAND_PAGE_COPY_LINK_TO_HIGHLIGHT"sv)
        return activate_if_enabled(tab.view().copy_link_to_highlight_action());
    if (command_id == "COMMAND_PAGE_COPY_URL"sv) {
        QGuiApplication::clipboard()->setText(qstring_from_ak_string(tab.url().serialize()));
        return true;
    }
    if (command_id == "COMMAND_PAGE_TAKE_SCREENSHOT"sv) {
        if (!tab.view().on_request_screenshot)
            return false;
        tab.view().on_request_screenshot();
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
    if (command_id == "COMMAND_OPEN_MAGIC_BOX"sv) {
        window->show_magic_box();
        return true;
    }
    if (command_id == "COMMAND_OPEN_COLOR_SCHEME_CHOOSER"sv)
        return choose_native_menu_action(actions.color_scheme_menu());
    if (command_id == "COMMAND_OPEN_CONTRAST_CHOOSER"sv)
        return choose_native_menu_action(actions.contrast_menu());
    if (command_id == "COMMAND_OPEN_MOTION_CHOOSER"sv)
        return choose_native_menu_action(actions.motion_menu());
    if (command_id == "COMMAND_OPEN_USER_AGENT_CHOOSER"sv || command_id == "COMMAND_OPEN_NAVIGATOR_MODE_CHOOSER"sv) {
        if (!actions.debug_menu().visible())
            return false;
        auto& menu = command_id == "COMMAND_OPEN_USER_AGENT_CHOOSER"sv ? actions.user_agent_menu() : actions.navigator_compatibility_mode_menu();
        return choose_native_menu_action(menu, true);
    }
    if (command_id == "COMMAND_OPEN_CUSTOMIZATIONS"sv) {
        window->open_customizations();
        return true;
    }
    if (command_id == "COMMAND_OPEN_FILE"sv) {
        window->open_file();
        return true;
    }
    if (command_id == "COMMAND_OPEN_TASK_MANAGER"sv) {
        Application::the().show_process_manager();
        return true;
    }
    if (command_id == "COMMAND_TOGGLE_DEVTOOLS"sv)
        return activate_if_enabled(actions.toggle_devtools_action());
    if (command_id == "COMMAND_TOGGLE_SCRIPTING"sv)
        return actions.debug_menu().visible() && activate_if_enabled(actions.enable_scripting_action());
    if (command_id == "COMMAND_TOGGLE_POPUP_BLOCKING"sv)
        return actions.debug_menu().visible() && activate_if_enabled(actions.block_pop_ups_action());
    if (command_id == "COMMAND_TOGGLE_LINE_BOX_BORDERS"sv)
        return actions.debug_menu().visible() && activate_if_enabled(actions.show_line_box_borders_action());
    if (command_id == "COMMAND_TOGGLE_CARET_HIT_TEST_OVERLAY"sv)
        return actions.debug_menu().visible() && activate_if_enabled(actions.show_caret_hit_test_debug_overlay_action());
    if (command_id == "COMMAND_TOGGLE_TAB_PERFORMANCE_MONITOR"sv)
        return actions.debug_menu().visible() && activate_if_enabled(actions.show_tab_performance_monitor_action());
    if (command_id == "COMMAND_OPEN_NEW_WINDOW"sv) {
        Application::the().open_new_window(WebView::IsPrivate::No);
        return true;
    }
    if (command_id == "COMMAND_OPEN_NEW_PRIVATE_WINDOW"sv) {
        Application::the().open_new_window(WebView::IsPrivate::Yes);
        return true;
    }
    if (command_id == "COMMAND_CLOSE_WINDOW"sv) {
        window->close();
        return true;
    }
    if (command_id == "COMMAND_OPEN_CLEAR_BROWSING_DATA"sv)
        return activate_existing_menu_action(actions.history_menu(), ActionID::ClearBrowsingData);
    if (command_id == "COMMAND_OPEN_BLOCKING_SETTINGS"sv || command_id == "COMMAND_OPEN_PERMISSIONS_SETTINGS"sv || command_id == "COMMAND_OPEN_LANGUAGE_SETTINGS"sv) {
        auto url = URL::about_settings();
        if (command_id == "COMMAND_OPEN_BLOCKING_SETTINGS"sv)
            url.set_fragment("blocking"sv);
        else if (command_id == "COMMAND_OPEN_PERMISSIONS_SETTINGS"sv)
            url.set_fragment("permissions"sv);
        else if (command_id == "COMMAND_OPEN_LANGUAGE_SETTINGS"sv)
            url.set_fragment("editLanguages"sv);
        return window->try_new_tab_from_url(url, Web::HTML::ActivateTab::Yes, BrowserWindow::TabLocation::after_current_tab()) != nullptr;
    }
    if (command_id == "COMMAND_OPEN_BOOKMARKS"sv) {
        auto url = URL::Parser::basic_parse("about:bookmarks"sv);
        if (!url.has_value())
            return false;
        return window->try_new_tab_from_url(url.release_value(), Web::HTML::ActivateTab::Yes, BrowserWindow::TabLocation::after_current_tab()) != nullptr;
    }
    if (command_id == "COMMAND_ADD_BOOKMARK"sv) {
        tab.show_bookmark_popover();
        return true;
    }
    if (command_id == "COMMAND_ADD_BOOKMARK_ALL_TABS"sv)
        return activate_existing_menu_action(Application::bookmarks().menu(), ActionID::AddBookmarkAllTabs);
    if (command_id == "COMMAND_QUICK_DOWNLOAD"sv) {
        if (!tab.is_loaded())
            return false;
        DownloadPickerDialog::open_quick_for(*window, tab.view().view_id(), tab.view().is_private());
        return true;
    }
    if (command_id == "COMMAND_COLLECT_LINKS_FROM_SELECTION"sv
        || command_id == "COMMAND_DOWNLOAD_ALL_FILES_FROM_SELECTION"sv
        || command_id == "COMMAND_DOWNLOAD_ALL_MEDIA_FROM_SELECTION"sv) {
        if (!tab.is_loaded())
            return false;
        auto kind = DownloadPickerDialog::SelectionKind::All;
        if (command_id == "COMMAND_DOWNLOAD_ALL_FILES_FROM_SELECTION"sv)
            kind = DownloadPickerDialog::SelectionKind::Files;
        else if (command_id == "COMMAND_DOWNLOAD_ALL_MEDIA_FROM_SELECTION"sv)
            kind = DownloadPickerDialog::SelectionKind::Media;
        DownloadPickerDialog::open_selection_for(*window, tab.view().view_id(), tab.view().is_private(), kind);
        return true;
    }
    if (command_id == "COMMAND_COPY_ALL_LINKS_FROM_SELECTION"sv
        || command_id == "COMMAND_COPY_ALL_MEDIA_URLS_FROM_SELECTION"sv
        || command_id == "COMMAND_OPEN_ALL_LINKS_FROM_SELECTION"sv) {
        if (!tab.is_loaded())
            return false;
        auto view_id = tab.view().view_id();
        bool want_media = command_id == "COMMAND_COPY_ALL_MEDIA_URLS_FROM_SELECTION"sv;
        bool open_tabs = command_id == "COMMAND_OPEN_ALL_LINKS_FROM_SELECTION"sv;
        RemoteDownloadCenter::the().collect(view_id, true, true, [view_id, want_media, open_tabs](JsonValue result) mutable {
            if (!result.is_object())
                return;
            auto const& object = result.as_object();
            if (!object.get_bool("ok"sv).value_or(false))
                return;
            auto candidates = object.get_array("candidates"sv);
            if (!candidates.has_value())
                return;
            auto wanted_kind = want_media ? "media"sv : "link"sv;
            Vector<String> urls;
            HashTable<String> seen;
            for (auto const& entry : candidates->values()) {
                if (!entry.is_object())
                    continue;
                auto const& item = entry.as_object();
                if (item.get_string("kind"sv).value_or(String {}) != wanted_kind)
                    continue;
                auto url = item.get_string("url"sv).value_or(String {});
                if (url.is_empty() || seen.contains(url))
                    continue;
                seen.set(url);
                urls.append(move(url));
            }
            if (open_tabs) {
                constexpr size_t max_tabs = 32;
                for (size_t i = 0; i < urls.size() && i < max_tabs; ++i) {
                    auto* live = RemoteView::find(view_id);
                    if (!live)
                        break;
                    auto parsed = URL::Parser::basic_parse(urls[i]);
                    if (parsed.has_value())
                        live->open_url_in_new_tab(*parsed, Web::HTML::ActivateTab::No);
                }
                return;
            }
            if (urls.is_empty())
                return;
            StringBuilder builder;
            for (size_t i = 0; i < urls.size(); ++i) {
                if (i)
                    builder.append('\n');
                builder.append(urls[i]);
            }
            Application::the().set_clipboard_text(MUST(builder.to_string()));
        });
        return true;
    }
    if (command_id == "COMMAND_OPEN_DOWNLOADS"sv)
        return activate_if_enabled(actions.open_downloads_page_action());
    if (command_id == "COMMAND_OPEN_ABOUT"sv)
        return activate_if_enabled(actions.open_about_page_action());
    if (command_id == "COMMAND_TOGGLE_MENU_BAR"sv)
        return activate_if_enabled(actions.toggle_menu_bar_action());
    if (command_id == "COMMAND_OPEN_HISTORY"sv)
        return activate_existing_menu_action(actions.history_menu(), ActionID::ViewHistory);
    if (command_id == "COMMAND_TOGGLE_BOOKMARKS_BAR"sv)
        return activate_if_enabled(Application::bookmarks().toggle_bookmark_bar_action());
    if (command_id == "COMMAND_TOGGLE_SIDEBAR"sv) {
        auto* action = Application::the().toggle_sidebar_action();
        if (!action || !action->isEnabled())
            return false;
        action->trigger();
        return true;
    }
    if (command_id == "COMMAND_TOGGLE_VERTICAL_TABS_EXPANDED"sv) {
        auto settings = Application::settings().tab_settings();
        settings.vertical_tabs_expanded = !settings.vertical_tabs_expanded;
        Application::settings().set_tab_settings(settings);
        return true;
    }
    if (command_id == "COMMAND_SHOW_BOOKMARKS_BAR"sv) {
        auto appearance = Application::settings().appearance();
        appearance.show_bookmarks_bar = WebView::ShowBookmarksBar::Always;
        Application::settings().set_appearance(appearance);
        return true;
    }
    if (command_id == "COMMAND_TOGGLE_FULLSCREEN"sv) {
        if (window->isFullScreen()) {
            // An explicit browser command must leave native fullscreen even if a page entered fullscreen
            // while the window was already fullscreen. Page-driven exits still use the saved prior state.
            window->setWindowState(window->windowState() & ~Qt::WindowFullScreen);
            window->exit_fullscreen();
        } else {
            window->enter_fullscreen();
        }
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
                ? (currently_enabled ? "Userscripts disabled for this site; reload to clear prior script changes" : "Userscripts enabled for this site; reload to run them")
                : (currently_enabled ? "User styles disabled for this site" : "User styles enabled for this site"),
            5000);
        return true;
    }

    if (command_id == "COMMAND_TAB_CLOSE_OTHER_TABS"sv || command_id == "COMMAND_TAB_CLOSE_TABS_LEFT"sv || command_id == "COMMAND_TAB_CLOSE_TABS_RIGHT"sv) {
        auto current_index = window->tab_index(&tab);
        if (current_index < 0)
            return false;
        Vector<WebView::SessionTabId> to_close;
        for (int index = 0; index < window->tab_count(); ++index) {
            if (index == current_index)
                continue;
            bool include = command_id == "COMMAND_TAB_CLOSE_OTHER_TABS"sv
                || (command_id == "COMMAND_TAB_CLOSE_TABS_LEFT"sv && index < current_index)
                || (command_id == "COMMAND_TAB_CLOSE_TABS_RIGHT"sv && index > current_index);
            if (!include)
                continue;
            auto id = window->tab_id_at_index(index);
            if (id.has_value())
                to_close.append(id.value());
        }
        if (to_close.is_empty())
            return false;
        window->request_close_tabs(move(to_close), tab.logical_tab_id());
        return true;
    }
    if (command_id == "COMMAND_TAB_MOVE_TO_NEW_WINDOW"sv) {
        auto index = window->tab_index(&tab);
        if (index < 0)
            return false;
        window->detach_tab_to_new_window(index, window->mapToGlobal(QPoint(window->width() / 4, window->height() / 4)));
        return true;
    }
    if (command_id == "COMMAND_TAB_TILE_SIDE_BY_SIDE"sv || command_id == "COMMAND_TAB_TILE_ABOVE_BELOW"sv) {
        if (window->hibernation_tab_is_blocked(tab.logical_tab_id()))
            return false;
        auto orientation = command_id == "COMMAND_TAB_TILE_SIDE_BY_SIDE"sv ? Qt::Horizontal : Qt::Vertical;
        return window->tab_widget().add_tab_to_tile_group(tab, orientation);
    }
    if (command_id == "COMMAND_TAB_REMOVE_FROM_SPLIT"sv) {
        if (window->hibernation_tab_is_blocked(tab.logical_tab_id()))
            return false;
        return window->tab_widget().untile_tab(tab);
    }
    if (command_id == "COMMAND_WINDOW_TOGGLE_ALWAYS_ON_TOP"sv) {
        window->set_always_on_top(!window->windowFlags().testFlag(Qt::WindowStaysOnTopHint));
        return true;
    }
    if (command_id == "COMMAND_TAB_TOGGLE_KEEP_AWAKE"sv) {
        auto* record = window->session().tab_model().tab(tab.logical_tab_id());
        auto window_id = window->session_window_id();
        if (!record || !window_id.has_value() || record->window_id != *window_id || window->hibernation_tab_is_blocked(record->id))
            return false;
        auto result = window->session().tab_model().set_keep_awake(WebView::ModelItemId::tab(record->id), !record->keep_awake);
        if (result.is_error())
            return false;
        window->persist_tab_model_snapshot();
        return true;
    }
    if (command_id == "COMMAND_TAB_TOGGLE_KEEP_SITE_AWAKE"sv) {
        if (tab.view().is_private() == WebView::IsPrivate::Yes)
            return false;
        auto excluded = Application::settings().is_hibernation_site_excluded(tab.url());
        return !Application::settings().set_hibernation_site_excluded(tab.url(), !excluded).is_error();
    }
    if (command_id == "COMMAND_TAB_MOVE_TO_PARENT_LEVEL"sv || command_id == "COMMAND_TAB_MOVE_TO_TOP_LEVEL"sv) {
        auto& model = window->session().tab_model();
        auto* record = model.tab(tab.logical_tab_id());
        auto window_id = window->session_window_id();
        if (!record || !window_id.has_value() || record->window_id != *window_id || record->pinned || window->hibernation_tab_is_blocked(record->id))
            return false;
        Optional<WebView::StackId> destination;
        if (command_id == "COMMAND_TAB_MOVE_TO_PARENT_LEVEL"sv) {
            if (!record->parent_stack.has_value())
                return false;
            auto const* parent = model.stack(record->parent_stack.value());
            if (!parent || parent->window_id != *window_id)
                return false;
            destination = parent->parent_stack;
        }
        if (record->parent_stack == destination)
            return false;
        auto siblings = model.children(*window_id, destination);
        auto moved = model.move_items({ WebView::ModelItemId::tab(record->id) }, *window_id, destination, siblings.size());
        if (moved.is_error())
            return false;
        window->persist_stack_mutation();
        return true;
    }
    bool is_stack_command = command_id == "COMMAND_STACK_RENAME"sv || command_id == "COMMAND_STACK_CLOSE"sv
        || command_id == "COMMAND_STACK_OPEN_FOREGROUND_TAB"sv || command_id == "COMMAND_STACK_OPEN_BACKGROUND_TAB"sv
        || command_id == "COMMAND_STACK_COPY_URLS"sv || command_id == "COMMAND_STACK_UNGROUP"sv
        || command_id == "COMMAND_STACK_HIBERNATE_BACKGROUND"sv || command_id == "COMMAND_STACK_TOGGLE_KEEP_AWAKE"sv
        || command_id == "COMMAND_STACK_CREATE_NESTED"sv || command_id == "COMMAND_STACK_WRAP_IN_STACK"sv
        || command_id == "COMMAND_STACK_MOVE_TO_PARENT_LEVEL"sv || command_id == "COMMAND_STACK_MOVE_TO_TOP_LEVEL"sv
        || command_id == "COMMAND_STACK_MOVE_TO_NEW_WINDOW"sv;
    if (is_stack_command) {
        auto const* active_record = window->session().tab_model().tab(tab.logical_tab_id());
        auto window_id = window->session_window_id();
        if (!active_record || !window_id.has_value() || active_record->window_id != *window_id || !active_record->parent_stack.has_value())
            return false;
        auto stack_id = active_record->parent_stack.value();
        auto const* stack = window->session().tab_model().stack(stack_id);
        if (!stack || stack->window_id != *window_id)
            return false;

        if (command_id == "COMMAND_STACK_TOGGLE_KEEP_AWAKE"sv) {
            auto result = window->session().tab_model().set_keep_awake(WebView::ModelItemId::stack(stack_id), !stack->keep_awake);
            if (result.is_error())
                return false;
            window->persist_stack_mutation();
            return true;
        }
        if (command_id == "COMMAND_STACK_CREATE_NESTED"sv || command_id == "COMMAND_STACK_WRAP_IN_STACK"sv) {
            auto name = stack->name;
            if (name.is_empty())
                name = "Stack"_string;
            auto created = command_id == "COMMAND_STACK_CREATE_NESTED"sv
                ? window->create_nested_stack(stack_id, move(name))
                : window->wrap_stack_in_stack(stack_id, move(name));
            if (created.is_error())
                return false;
            window->maybe_open_stack_name_editor(created.value(), true);
            return true;
        }
        if (command_id == "COMMAND_STACK_MOVE_TO_NEW_WINDOW"sv) {
            if (window->stack_has_protected_tabs(stack_id))
                return false;
            auto& target_window = Application::the().new_window({}, Application::the().configuration_for_new_window(), BrowserWindow::IsPopupWindow::No, window->is_private(), {}, ShowWindow::No);
            QPointer<BrowserWindow> target_guard(&target_window);
            if (!window->move_stack_to_window_from_context(stack_id, target_window)) {
                if (target_guard && target_guard->tab_count() == 0)
                    target_guard->close();
                return false;
            }
            return true;
        }
        if (command_id == "COMMAND_STACK_MOVE_TO_PARENT_LEVEL"sv || command_id == "COMMAND_STACK_MOVE_TO_TOP_LEVEL"sv) {
            if (window->stack_has_protected_tabs(stack_id))
                return false;
            Optional<WebView::StackId> destination;
            if (command_id == "COMMAND_STACK_MOVE_TO_PARENT_LEVEL"sv) {
                if (!stack->parent_stack.has_value())
                    return false;
                auto const* parent = window->session().tab_model().stack(stack->parent_stack.value());
                if (!parent || parent->window_id != *window_id)
                    return false;
                destination = parent->parent_stack;
            }
            if (stack->parent_stack == destination)
                return false;
            auto siblings = window->session().tab_model().children(*window_id, destination);
            auto moved = window->session().tab_model().move_items({ WebView::ModelItemId::stack(stack_id) }, *window_id, destination, siblings.size());
            if (moved.is_error())
                return false;
            window->persist_stack_mutation();
            return true;
        }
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
            if (window->stack_has_protected_tabs(stack_id))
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

    auto activate_debug_action = [&](ActionID id) {
        return actions.debug_menu().visible() && activate_existing_menu_action(actions.debug_menu(), id);
    };
    if (command_id == "COMMAND_DEBUG_DUMP_SESSION_HISTORY"sv) return activate_debug_action(ActionID::DumpSessionHistoryTree);
    if (command_id == "COMMAND_DEBUG_DUMP_DOM"sv) return activate_debug_action(ActionID::DumpDOMTree);
    if (command_id == "COMMAND_DEBUG_DUMP_LAYOUT"sv) return activate_debug_action(ActionID::DumpLayoutTree);
    if (command_id == "COMMAND_DEBUG_DUMP_STACKING_CONTEXT"sv) return activate_debug_action(ActionID::DumpStackingContextTree);
    if (command_id == "COMMAND_DEBUG_DUMP_SITE_ISOLATION"sv) return activate_debug_action(ActionID::DumpSiteIsolationProcessTree);
    if (command_id == "COMMAND_DEBUG_DUMP_DISPLAY_LIST"sv) return activate_debug_action(ActionID::DumpDisplayList);
    if (command_id == "COMMAND_DEBUG_DUMP_STYLESHEETS"sv) return activate_debug_action(ActionID::DumpStyleSheets);
    if (command_id == "COMMAND_DEBUG_DUMP_STYLES"sv) return activate_debug_action(ActionID::DumpStyles);
    if (command_id == "COMMAND_DEBUG_DUMP_CSS_ERRORS"sv) return activate_debug_action(ActionID::DumpCSSErrors);
    if (command_id == "COMMAND_DEBUG_DUMP_COOKIES"sv) return activate_debug_action(ActionID::DumpCookies);
    if (command_id == "COMMAND_DEBUG_DUMP_LOCAL_STORAGE"sv) return activate_debug_action(ActionID::DumpLocalStorage);
    if (command_id == "COMMAND_DEBUG_DUMP_SESSION_STORAGE"sv) return activate_debug_action(ActionID::DumpSessionStorage);
    if (command_id == "COMMAND_DEBUG_DUMP_GC_GRAPH"sv) return activate_debug_action(ActionID::DumpGCGraph);
    if (command_id == "COMMAND_DEBUG_REPORT_LEAKED_DOCUMENTS"sv) return activate_debug_action(ActionID::ReportLeakedDocuments);
    if (command_id == "COMMAND_DEBUG_COLLECT_GARBAGE"sv) return activate_debug_action(ActionID::CollectGarbage);

    bool is_link_command = command_id == "COMMAND_NEW_TAB_LINK"sv || command_id == "COMMAND_NEW_BACKGROUND_TAB_LINK"sv;
    bool is_hovered_link_command = is_link_command || command_id == "COMMAND_COPY_HOVERED_LINK_URL"sv
        || command_id == "COMMAND_DOWNLOAD_HOVERED_LINK"sv || command_id == "COMMAND_SAVE_HOVERED_LINK_AS"sv
        || command_id == "COMMAND_OPEN_HOVERED_LINK_IN_NEW_WINDOW"sv || command_id == "COMMAND_OPEN_HOVERED_LINK_IN_PRIVATE_WINDOW"sv;
    bool is_known_open_command = command_id == "COMMAND_NEW_TAB"sv || command_id == "COMMAND_NEW_BACKGROUND_TAB"sv || is_hovered_link_command;
    if (!is_known_open_command)
        return false;

    URL::URL url;
    if (is_link_command || command_id == "COMMAND_COPY_HOVERED_LINK_URL"sv || command_id == "COMMAND_DOWNLOAD_HOVERED_LINK"sv || command_id == "COMMAND_SAVE_HOVERED_LINK_AS"sv || command_id == "COMMAND_OPEN_HOVERED_LINK_IN_NEW_WINDOW"sv || command_id == "COMMAND_OPEN_HOVERED_LINK_IN_PRIVATE_WINDOW"sv) {
        if (!context.hovered_link.has_value())
            return false;
        url = *context.hovered_link;
        if (command_id == "COMMAND_COPY_HOVERED_LINK_URL"sv) {
            QGuiApplication::clipboard()->setText(qstring_from_ak_string(MUST(String::from_byte_string(WebView::url_text_to_copy(url)))));
            return true;
        }
        if (!url.scheme().is_one_of("http"sv, "https"sv, "file"sv, "ftp"sv))
            return false;
        if (command_id == "COMMAND_DOWNLOAD_HOVERED_LINK"sv || command_id == "COMMAND_SAVE_HOVERED_LINK_AS"sv) {
            tab.view().download_url(url, command_id == "COMMAND_SAVE_HOVERED_LINK_AS"sv ? RemoteView::PromptForPath::Yes : RemoteView::PromptForPath::No);
            return true;
        }
        if (command_id == "COMMAND_OPEN_HOVERED_LINK_IN_NEW_WINDOW"sv) {
            tab.view().open_url_in_new_window(url, WebView::IsPrivate::No);
            return true;
        }
        if (command_id == "COMMAND_OPEN_HOVERED_LINK_IN_PRIVATE_WINDOW"sv) {
            if (!Application::the().supports_private_browsing_windows())
                return false;
            tab.view().open_url_in_new_window(url, WebView::IsPrivate::Yes);
            return true;
        }
    } else {
        url = Application::settings().new_tab_page_url();
    }

    auto activate_tab = command_id == "COMMAND_NEW_TAB"sv || command_id == "COMMAND_NEW_TAB_LINK"sv
        ? Web::HTML::ActivateTab::Yes
        : Web::HTML::ActivateTab::No;
    return window->try_new_tab_from_url(url, activate_tab, BrowserWindow::TabLocation::related_to(tab.logical_tab_id())) != nullptr;
}

}
